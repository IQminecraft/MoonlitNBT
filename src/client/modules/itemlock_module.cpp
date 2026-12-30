//
// Moonlit Client - ItemLockBypass module (World)
//
#include "itemlock_module.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../core/funchook.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../game_profile.hpp"

namespace mc::modules {
    namespace {

        // The two generic CompoundTag lookup primitives (1.26.71.01
        // disassembly; body byte-identical on Education 1.26.34.0 except the
        // internal call rel32s; Preview 1.27.0.22 pinned with the same
        // codegen). Both take RCX = CompoundTag*, RDX = const KeyView* and
        // return a Tag* (or nullptr):
        //
        //   Tag* keyExists(CompoundTag* self, const KeyView* key)
        //     -> node+0x40, or nullptr when missing / child type 0xff
        //   Tag* getByte  (CompoundTag* self, const KeyView* key)
        //     -> node+0x40 only when the child type byte is 1 (ByteTag)
        //
        // KeyView is the 16-byte { const char* data; std::size_t len; } the
        // callers build on the stack (`mov rdi,[rsi]; mov r12,[rsi+8]`).
        // self+0x08 is the std::map header; a found node's child Tag is
        // inline at node+0x40 with its type byte at node+0x68.
        //
        // Returning nullptr for the key "minecraft:item_lock" (len 0x13)
        // makes every inline check in the process see "key absent" (mode 0).
        // putByte / save are different functions, so stored NBT is untouched.
        struct KeyView {
            const char* data;
            std::size_t len;
        };

        constexpr char        kItemLockKey[]  = "minecraft:item_lock";
        constexpr std::size_t kItemLockKeyLen = sizeof(kItemLockKey) - 1;
        static_assert(kItemLockKeyLen == 0x13);

        // Entry bytes, identical on 1.26.71.01 (0x3c9f310 / 0x3c9f410) and
        // Education 1.26.34.0 (0xb8d3d0 / 0xb8d4d0):
        //   push r15; push r14; push r13; push r12; push rsi; push rdi;
        //   push rbx; sub rsp, 0x20
        //   mov rsi, rdx          ; KeyView*
        //   mov r14, [rcx+8]      ; map header
        //   mov r15, [r14+8]      ; root node
        // The first instructions are plain pushes + sub rsp, so MinHook can
        // relocate a whole number of them for its trampoline.
        constexpr std::uint8_t kLookupEntry[] = {
            0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54, 0x56, 0x57,
            0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0xD6, 0x4C, 0x8B,
            0x71, 0x08, 0x4D, 0x8B, 0x7E, 0x08,
        };

        // Semantic tails (byte-identical on 71 and Education), searched
        // within the first 0x100 bytes of the function so a same-prologue
        // lookalike can never be hooked:
        //   keyExists: cmp byte [rbx+0x68],0xff / je fail /
        //              add rbx,0x40; mov rax,rbx; epilogue; ret
        //   getByte  : lea rcx,[rbx+0x40]; xor eax,eax;
        //              cmp byte [rbx+0x68],1; cmove rax,rcx; epilogue; ret
        constexpr std::uint8_t kKeyExistsTail[] = {
            0x80, 0x7B, 0x68, 0xFF, 0x74, 0x17, 0x48, 0x83, 0xC3, 0x40,
            0x48, 0x89, 0xD8, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0x5F, 0x5E,
            0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F, 0xC3,
        };
        constexpr std::uint8_t kGetByteTail[] = {
            0x48, 0x8D, 0x4B, 0x40, 0x31, 0xC0, 0x80, 0x7B, 0x68, 0x01,
            0x48, 0x0F, 0x44, 0xC1, 0x48, 0x83, 0xC4, 0x20, 0x5B, 0x5F,
            0x5E, 0x41, 0x5C, 0x41, 0x5D, 0x41, 0x5E, 0x41, 0x5F, 0xC3,
        };
        constexpr std::size_t kTailSearchLen = 0x100;

        bool containsBytes(const std::uint8_t* hay, std::size_t hayLen,
                           const std::uint8_t* needle, std::size_t needleLen) {
            if (!hay || !needle || needleLen == 0 || hayLen < needleLen)
                return false;
            for (std::size_t i = 0; i + needleLen <= hayLen; ++i) {
                if (hay[i] == needle[0] &&
                    std::memcmp(hay + i, needle, needleLen) == 0)
                    return true;
            }
            return false;
        }

        using LookupFn = void* (*)(void*, const KeyView*);

        hook::FuncHook g_keyExistsHook;
        hook::FuncHook g_getByteHook;

        // Hot path: only the length compare runs for every other key (the
        // top bit of a 64-bit length is not set, so the compare rejects in
        // one instruction); the byte compare runs only for length 0x13.
        bool isItemLockKey(const KeyView* key) {
            return key && key->len == kItemLockKeyLen && key->data &&
                   std::memcmp(key->data, kItemLockKey, kItemLockKeyLen) == 0;
        }

        // Plain free functions (MinHook convention; MinGW x64 uses the MS
        // ABI, so RCX / RDX / RAX line up with the original functions).
        void* detourKeyExists(void* self, const KeyView* key) {
            if (isItemLockKey(key)) return nullptr;
            return g_keyExistsHook.callOriginal<void*>(self, key);
        }

        void* detourGetByte(void* self, const KeyView* key) {
            if (isItemLockKey(key)) return nullptr;
            return g_getByteHook.callOriginal<void*>(self, key);
        }

        bool verifyLookup(const char* label, void* target,
                          const std::uint8_t* tail, std::size_t tailLen) {
            if (!target || !mem::inMainModule(target) ||
                !mem::isReadable(target, sizeof(kLookupEntry)) ||
                std::memcmp(target, kLookupEntry, sizeof(kLookupEntry)) != 0) {
                log::error("ItemLockBypass: {} ({:p}) の入口バイト列が"
                           "一致しないためフックしません",
                           label, target);
                return false;
            }
            const auto* base = static_cast<const std::uint8_t*>(target);
            if (!mem::isReadable(base, kTailSearchLen) ||
                !containsBytes(base, kTailSearchLen, tail, tailLen)) {
                log::error("ItemLockBypass: {} ({:p}) の本体に item_lock "
                           "判定の型チェック末尾が見つからないため"
                           "フックしません",
                           label, target);
                return false;
            }
            return true;
        }

        // Installs the two hooks (created but NOT enabled; onEnable turns
        // them on). Once installed they stay for the life of the process so
        // the MinHook trampolines are never freed under a running thread.
        bool ensureHooks() {
            if (g_keyExistsHook.installed() && g_getByteHook.installed())
                return true;
            const auto& profile = game::profile();
            if (!profile.itemLockKeyExists || !profile.itemLockGetByte) {
                log::warn("ItemLockBypass: このビルド ({}) では item_lock "
                          "キー参照関数が未特定のため無効です "
                          "(1.26.71.01 / Preview 1.27.0.22 / Education "
                          "1.26.34.0 のみ対応)",
                          profile.id);
                return false;
            }
            void* exists = game::va(profile.itemLockKeyExists);
            void* getByte = game::va(profile.itemLockGetByte);
            if (!verifyLookup("keyExists", exists, kKeyExistsTail,
                              sizeof(kKeyExistsTail)) ||
                !verifyLookup("getByte", getByte, kGetByteTail,
                              sizeof(kGetByteTail)))
                return false;
            if (!hook::initialize()) {
                log::error("ItemLockBypass: MinHook を初期化できません");
                return false;
            }
            if (!g_keyExistsHook.install(
                    "itemLockKeyExists", exists,
                    reinterpret_cast<void*>(&detourKeyExists))) {
                log::error("ItemLockBypass: keyExists フックを設置できません "
                           "({})", g_keyExistsHook.lastError());
                return false;
            }
            if (!g_getByteHook.install(
                    "itemLockGetByte", getByte,
                    reinterpret_cast<void*>(&detourGetByte))) {
                log::error("ItemLockBypass: getByte フックを設置できません "
                           "({})", g_getByteHook.lastError());
                g_keyExistsHook.remove();
                return false;
            }
            log::info("ItemLockBypass: item_lock キー参照フックを設置しました "
                      "(keyExists={:p}, getByte={:p})", exists, getByte);
            return true;
        }

        // One MinHook thread freeze for both hooks (setEnabledBatch).
        bool setHooksEnabled(bool on) {
            std::array<hook::FuncHook*, 2> hooks{
                &g_keyExistsHook, &g_getByteHook};
            return hook::FuncHook::setEnabledBatch(hooks, on);
        }

    } // namespace

    ItemLockBypass::ItemLockBypass()
        : IModule("ItemLockBypass", Category::World,
                  "アイテムの minecraft:item_lock（スロット固定/インベントリ"
                  "固定）を無視し、ドロップ(Q)とインベントリ・コンテナ内の"
                  "移動をできるようにします。全判定が通る CompoundTag の"
                  "キー参照関数2本をフックし、item_lock キーの参照だけを"
                  "「不在」として返します。ロック値の書き込み・保存"
                  "(putByte) はそのままなので保存データは壊れず、OFFに"
                  "戻せば元のロックがそのまま効きます。同じプロセスの"
                  "統合サーバー検証も外れるためローカルワールドで有効"
                  "です。リモートではクライアント側の判定は外れますが、"
                  "サーバー側が item_lock を検証する場合 (BDS/Realms等) "
                  "はサーバーに拒否される可能性があります。対応: "
                  "1.26.71.01 / Preview 1.27.0.22 / Education 1.26.34.0 "
                  "(他版では自動OFF)。") {}

    ItemLockBypass::~ItemLockBypass() {
        // remove() disables first (restores the original prologue) and then
        // drops the MinHook entry. Shutdown order in client.cpp: modules are
        // destroyed before hook::shutdown(), so this is the normal path.
        g_keyExistsHook.remove();
        g_getByteHook.remove();
    }

    void ItemLockBypass::onEnable() {
        if (!ensureHooks() || !setHooksEnabled(true)) {
            log::warn("ItemLockBypass: 使えないため自動でOFFにします");
            setEnabled(false);
            return;
        }
        log::info("ItemLockBypass: ON (minecraft:item_lock を全判定で"
                  "不在扱いにしました)");
    }

    void ItemLockBypass::onDisable() {
        if (!g_keyExistsHook.installed() && !g_getByteHook.installed())
            return;
        if (!setHooksEnabled(false)) {
            log::warn("ItemLockBypass: フックの無効化に失敗しました");
            return;
        }
        log::info("ItemLockBypass: OFF (item_lock 判定を元に戻しました)");
    }

} // namespace mc::modules
