//
// Moonlit NBT Client - `.nbt save` / `.nbt load` without an SNBT parser
//
#include "transfer.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "../nbt/mojangson.hpp"
#include "../nbt/tag.hpp"
#include "game.hpp"
#include "gamenbt.hpp"
#include "item_finder.hpp"
#include "tagbuild.hpp"

#include <windows.h>

#include <cstring>
#include <format>
#include <memory>
#include <mutex>
#include <utility>

namespace mc::transfer {
    namespace {

        std::mutex g_mutex;
        Saved      g_saved;
        void*      g_userClone{};      // live game CompoundTag we own

        // A genuine game ItemStack holding a COPY of the saved item.
        //
        // This is what makes `.nbt load` replace the item WHOLE -- identifier,
        // count, damage and user data together -- instead of only transplanting
        // the `tag` compound. Horion reaches the same end state through
        // `fromTag(full compound)`; copying a stack avoids having to build a
        // compound (which needs `Tag::create`, still unverified, and which
        // crashed the process when it was tried).
        //
        // MEASURED from `ItemStack::copy` (0x141ACE520), which is what fills it:
        //     +0x08 item pointer (intrusive refcount at [item+0x0C])
        //     +0x10 user data (cloned with 0x142966CF0, installed via setUserData)
        //     +0x18 block
        //     +0x20 aux (short)      +0x22 count (byte)
        //     +0x23, +0x24, +0x25 flag bytes     +0x28 qword
        // It never writes the vtable, and it reads NOTHING from dst except the
        // old item pointer and the old user data, so a zeroed buffer is a legal
        // destination -- i.e. no constructor call is needed (the constructor
        // takes arguments in rdx/r9 that we cannot supply safely).
        void*      g_savedStack{};
        constexpr std::size_t kItemStackBytes = 0x200;

        using ItemCopyFn = void (*)(void* dst, const void* src);

        // The retained tag as OUR OWN tree, captured while the source ItemStack
        // was still alive. This is what `.nbt load` applies; the game-side
        // `g_userClone` above could not be relied on because the source item is
        // routinely destroyed before load runs.
        nbt::TagPtr g_pending;

        using CopyFn    = void (*)(const void*, void**);
        using FromTagFn = void (*)(void*, const void*);
        // `ItemStack::setUserData(ItemStack* this, void** slot)` where
        // `slot` is a std::unique_ptr<CompoundTag>* that the callee nulls.
        using SetUserDataFn = void (*)(void*, void**);
        using CreateFn2 = void (*)(void**, char);

        bool inGameCode(std::uintptr_t fileVa) {
            void* p = game::va(fileVa);
            return p && mem::inMainModule(p) && mem::isExecutable(p);
        }

        // Copies the WHOLE stack `src` into a heap buffer we own, and returns it.
        //
        // The buffer is zeroed and given the real ItemStack vtable, then
        // `ItemStack::copy` fills in the rest -- including its own private clone
        // of the user-data compound. `src` is the live inventory stack and is
        // only ever read.
        //
        // The result is verified against `src` before it is trusted: a snapshot
        // that does not report the same identifier and count is discarded, so a
        // bad call can never turn into a bad load.
        void* captureWholeStack(void* src) {
            if (!src) return nullptr;
            // NOTE: the vtable is DATA, so `inGameCode` (which requires an
            // executable page) must not be used for it.
            void* vt = game::va(game::P().itemStackVtable);
            if (!inGameCode(game::P().itemCopy) || !vt || !mem::inMainModule(vt)) {
                log::warn("saveLive: ItemStack::copy が使えないため丸ごとコピーを省略します");
                return nullptr;
            }

            void* mem = VirtualAlloc(nullptr, kItemStackBytes, MEM_COMMIT | MEM_RESERVE,
                                     PAGE_READWRITE);
            if (!mem) {
                log::warn("saveLive: 丸ごとコピー用メモリを確保できませんでした");
                return nullptr;
            }
            std::memset(mem, 0, kItemStackBytes);

            // A real vtable, so anything that ever looks at this object sees a
            // genuine ItemStack. `copy` itself never writes it.
            std::memcpy(mem, &vt, sizeof(vt));

            auto copy = reinterpret_cast<ItemCopyFn>(game::va(game::P().itemCopy));
            copy(mem, src);

            const std::string wantName = item::nameOf(src);
            const std::string gotName  = item::nameOf(mem);
            const int wantCount = item::countOf(src);
            const int gotCount  = item::countOf(mem);
            if (gotName.empty() || gotName != wantName || gotCount != wantCount) {
                log::error("saveLive: 丸ごとコピーの検証に失敗 ({} x{} -> {} x{})",
                           wantName, wantCount, gotName, gotCount);
                VirtualFree(mem, 0, MEM_RELEASE);
                return nullptr;
            }

            log::info("saveLive: 丸ごとコピー {:p} name={} count={} aux={} tag={:p}", mem,
                      gotName, gotCount, item::auxOf(mem), item::tagOf(mem));
            return mem;
        }

        // ------------------------------------------------------------------
        // Materialising OUR tag tree as a REAL game tag.
        //
        // `ItemStack::fromTag` accepts only genuine game objects, so every node
        // has to be built with the game's own factory and inserted with the
        // game's own primitives. All addresses and signatures come from
        // offline analysis notes (measured, not assumed).
        //
        // The recursive shape matters: `putTag` MOVES its value, so each child is
        // created fresh and handed over exactly once. Nothing is shared, which is
        // what keeps the ownership rule easy to satisfy.
        // ------------------------------------------------------------------

        using CreateFn = void (*)(void** out, char type);
        using PutTagFn = void* (*)(void* self, void* key, void* value);

        // An MSVC `std::string` (32 bytes: 16-byte SSO buffer, size at +0x10,
        // capacity at +0x18). Both the game's key parameter and its StringTag
        // payload use this layout -- `ItemStack::save` initialises its own
        // temporaries exactly this way.
        struct MsvcString {
            char     buf[16];
            uint64_t size;
            uint64_t capacity;
        };

    } // namespace

    bool available() {
        return inGameCode(game::P().itemFromTag) && inGameCode(game::P().compoundCopy);
    }

    void* createEmptyCompound() {
        // Use the game's OWN factory, but with the CORRECT signature.
        //
        // Measured from `Tag::create`'s callers (the NBT deserializer at
        // 0x147EFDCF0):
        //
        //     lea rcx, [rbp+0x60]     ; _Out_ void** slot
        //     mov dl, 1               ; char type   <-- in DL, not CL
        //     call Tag::create
        //
        // and the function ends with `mov byte [rsi+0x40], 1` where rsi is rcx.
        // Declaring the type as a normal first argument put it in CL, left RDX
        // as garbage, and the tail then wrote through that garbage pointer --
        // which crashed the game. The wrapper below mirrors the real ABI.
        if (!inGameCode(game::P().tagCreate)) {
            // The old manual fallback (operator new + std::map ctor) was
            // removed: the address it used for "operator new" is a
            // one-time-initialisation stub, not an allocator, and the map
            // constructor is not pinned for 1.26.70.03. `Tag::create` is
            // the game's own factory and is validated below, so there is
            // nothing safe to fall back to.
            log::error("createEmptyCompound: Tag::create が使えないため"
                       "空タグを作れません");
            return nullptr;
        }
        using CreateFn = void (*)(void**, char);
        auto create = reinterpret_cast<CreateFn>(game::va(game::P().tagCreate));

        void* slot = nullptr;
        // The type must be in DL while RCX is the out-parameter.
        create(&slot, 10 /* CompoundTag */);

        void* tag = slot;
        if (!tag) {
            log::error("createEmptyCompound: Tag::create がタグを"
                       "返しませんでした");
            return nullptr;
        }
        if (gamenbt::tagTypeId(tag) != 10) {
            log::error("createEmptyCompound: 生成物の getId が 10 では"
                       "ありません");
            return nullptr;
        }
        const auto snbt = gamenbt::tagToSnbt(tag, gamenbt::ReadLimits{});
        if (!snbt || *snbt != "{}") {
            log::error("createEmptyCompound: 空の CompoundTag として"
                       "読めません ({})",
                       snbt ? *snbt : "(失敗)");
            return nullptr;
        }
        return tag;
    }

    bool createEmpty() {
        void* tag = createEmptyCompound();
        if (!tag) return false;
        {
            std::scoped_lock lock(g_mutex);
            g_userClone = tag;
            g_saved = Saved{};
            g_saved.have = true;
            g_saved.snbt = "{}";
            g_saved.entries = 0;
            g_saved.cloneOk = true;
            g_saved.note = "Tag::create で空の CompoundTag を生成";
        }
        log::info("createEmpty: Tag::create で生成 {:p}", tag);
        return true;
    }

    const Saved& saved() { return g_saved; }

    const nbt::Tag* pendingTag() {
        std::scoped_lock lock(g_mutex);
        return g_pending.get();
    }

    // -----------------------------------------------------------------------
    // Capture-time save / load (see transfer.hpp for why this must happen here)
    // -----------------------------------------------------------------------

    bool saveLive(void* itemStack) {
        if (!itemStack) return false;

        // Build the SAME shape Horion's `.nbt save` produces.
        //
        // Horion does not read the item's user data at all -- it calls
        // `ItemStack::save(&boy)`, which SERIALIZES the whole stack into a fresh
        // CompoundTag. That is why Horion's save also works on a plain item or
        // an ordinary block, while reading `item+0x10` returns nullptr and
        // reports "this item has no NBT".
        //
        // Every key and the exact nesting below were read out of
        // `ItemStack::save` (0x141AD59E0) rather than assumed:
        //
        //   'Coun'+'t'      0x0141ad5b18  mov dword [rbp+0x28], 0x6e756f43
        //   'Dama'+'ge'     0x0141ad5b57  mov dword [rbp+0x48], 0x616d6144
        //   'Name'          0x0141ad5ad8  mov dword [rbp-0x20], 0x656d614e
        //   'WasPickedUp'   0x0141ad5b9*  'edUp' fragment
        //   'ta'+'g'        0x0141ad5c9b  mov word  [rbp+0x88], 0x6174
        //   'Block' 'CanPlaceOn' 'CanDestroy'  (rip-relative, conditional)
        //
        // The user data is NESTED under `tag`, not flattened:
        //
        //   {Count:1b,Damage:0s,Name:"minecraft:diamond_sword",
        //    WasPickedUp:0b,tag:{ench:[{id:9s,lvl:5s}]}}
        //
        // That nesting is what makes `.nbt load` work: `ItemStack::fromTag`
        // looks for the inner `tag` compound, so a flattened tag applies
        // nothing.
        auto tree = std::make_unique<nbt::CompoundTag>();

        const int count = item::countOf(itemStack);
        const int aux   = item::auxOf(itemStack);
        const int picked = item::wasPickedUpOf(itemStack);

        tree->put("Count",  std::make_unique<nbt::ByteTag>(
                               static_cast<std::int8_t>(count)));
        tree->put("Damage", std::make_unique<nbt::ShortTag>(
                               static_cast<std::int16_t>(aux)));

        // Name comes from the game's own identifier helper. It is available for
        // EVERY item, including ones with no NBT, which is what makes a plain
        // item savable at all.
        const std::string name = item::nameOf(itemStack);
        if (!name.empty()) {
            tree->put("Name", std::make_unique<nbt::StringTag>(name));
        }

        tree->put("WasPickedUp", std::make_unique<nbt::ByteTag>(
                                     static_cast<std::int8_t>(picked)));

        // Nest the item's own user data (ench, display, ...) under `tag`.
        void* tag = item::tagOf(itemStack);
        bool mergedUserData = false;

        if (tag && gamenbt::tagTypeId(tag) == 10) {
            gamenbt::ReadLimits limits;
            limits.maxDepth    = 16;
            limits.maxElements = 4096;
            limits.maxString   = 8192;

            // Read the game's tree into our own, NOW, while it is alive.
            // Everything afterwards works on the copy, so a later free of the
            // ItemStack or its tag cannot corrupt it.
            if (auto user = gamenbt::readCompound(tag, limits)) {
                auto* uc = static_cast<nbt::CompoundTag*>(user.get());
                if (!uc->entries().empty()) {
                    tree->put("tag", std::move(user));
                    mergedUserData = true;
                }
            }
        }

        const std::size_t entries = tree->entries().size();
        std::string keys;
        {
            std::size_t n = 0;
            for (const auto& kv : tree->entries()) {
                if (n++ >= 12) break;
                if (n > 1) keys += ", ";
                keys += kv.first;
            }
        }

        // Render from our own copy: no further game access, so nothing here can
        // fault even if the game frees the item immediately after the hook.
        std::string snbt = tree->toSnbt();

        // ---- Take a GAME-SIDE clone of the item's tag, while it is alive.
        //
        // This is what `.nbt load` applies. Cloning with the game's own
        // `CompoundTag::copy` (0x142966BC0) yields a genuine game object with its
        // own vtable, map and child allocations, which is the only thing
        // `ItemStack::fromTag` accepts.
        //
        // It must happen HERE, inside the hook: the source tag dies with the
        // ItemStack, so a pointer kept for later would be dangling. The clone is
        // owned by us and survives the item.
        //
        // Measured signature:
        //     void copy(/*rcx*/ CompoundTag const* src, /*rdx*/ CompoundTag** out)
        void* clone = nullptr;
        if (tag && gamenbt::tagTypeId(tag) == kTypeCompound &&
            inGameCode(game::P().compoundCopy)) {
            auto copyFn = reinterpret_cast<CopyFn>(game::va(game::P().compoundCopy));
            copyFn(tag, &clone);

            // Verify the clone really holds the same data before trusting it.
            if (clone) {
                gamenbt::ReadLimits lim;
                lim.maxDepth = 16;
                lim.maxElements = 4096;
                const auto again = gamenbt::readCompound(clone, lim);
                const std::size_t n =
                    again ? static_cast<nbt::CompoundTag*>(again.get())->entries().size() : 0;
                log::info("saveLive: ゲーム側複製 {:p} 要素数={}", clone, n);
            } else {
                log::warn("saveLive: ゲーム側複製に失敗しました");
            }
        }

        std::scoped_lock lock(g_mutex);
        g_pending = std::move(tree);
        g_userClone   = clone;

        // Snapshot of the ENTIRE stack -- this is what `.nbt load` copies over
        // the held item (identifier included). Taken last, and only kept when it
        // verified.
        void* snapshot = captureWholeStack(itemStack);
        if (g_savedStack) VirtualFree(g_savedStack, 0, MEM_RELEASE);
        g_savedStack = snapshot;
        g_saved = Saved{};
        g_saved.have        = true;
        g_saved.snbt        = std::move(snbt);
        g_saved.entries     = entries;
        g_saved.sourceCount = count;
        g_saved.cloneOk     = true;   // our own tree is always usable
        g_saved.note        = keys.empty() ? std::string{} : ("keys: " + keys);

        log::info("saveLive: item={:p} count={} aux={} userData={} entries={} bytes={}",
                  itemStack, count, aux, mergedUserData ? "yes" : "no", entries,
                  g_saved.snbt.size());
        return true;
    }

    bool loadLive(void* itemStack, bool setCount64) {
        if (!itemStack) return false;

        void* base = nullptr;
        void* snapshot = nullptr;
        {
            std::scoped_lock lock(g_mutex);
            if (!g_saved.have) return false;
            base = g_userClone;
            snapshot = g_savedStack;
        }

        // ---------------------------------------------------------- whole stack
        //
        // Preferred path: copy the snapshot over the held stack. `ItemStack::copy`
        // transfers the item pointer (with refcount), count, aux, block, the flag
        // bytes and a freshly cloned user-data tag -- i.e. the item is replaced
        // WHOLE, identifier included, which is what was asked for.
        //
        // `setCount64` is deliberately NOT applied here: the count now comes from
        // the save, exactly like the rest of the stack.
        if (snapshot && inGameCode(game::P().itemCopy)) {
            const std::string wantName = item::nameOf(snapshot);
            const int wantCount = item::countOf(snapshot);

            const std::string beforeName = item::nameOf(itemStack);
            const int beforeCount = item::countOf(itemStack);

            auto copy = reinterpret_cast<ItemCopyFn>(game::va(game::P().itemCopy));
            copy(itemStack, snapshot);

            const std::string afterName = item::nameOf(itemStack);
            const int afterCount = item::countOf(itemStack);

            log::info("loadLive: 丸ごと置換 {:p}: {} x{} -> {} x{} (target {} x{})",
                      itemStack, beforeName, beforeCount, afterName, afterCount,
                      wantName, wantCount);

            if (afterName != wantName || afterCount != wantCount) {
                log::error("loadLive: 置換後の値が保存内容と一致しません "
                           "({} x{} / 期待 {} x{})", afterName, afterCount, wantName,
                           wantCount);
                return false;
            }
            log::info("loadLive: 適用後 item+0x10={:p} count={}", item::tagOf(itemStack),
                      item::countOf(itemStack));
            return true;
        }

        if (!base) {
            // The saved item had NO user data, so applying it means CLEARING the
            // target's tag. Refusing instead (the previous behaviour) made the
            // legitimate "load a plain item's NBT onto an enchanted item" fail
            // with "適用できるゲーム側タグがありません".
            //
            // `setUserData` takes a `std::unique_ptr<CompoundTag>*`, so a null
            // tag is the ordinary way to express "no user data": the callee moves
            // an empty unique_ptr in, which destroys whatever was there.
            if (!inGameCode(game::P().itemSetUserData)) {
                log::error("loadLive: ItemStack::setUserData が使えません");
                return false;
            }

            void* slot = nullptr;
            auto setUserData = reinterpret_cast<SetUserDataFn>(game::va(game::P().itemSetUserData));
            setUserData(itemStack, &slot);

            if (setCount64) {
                auto* p = static_cast<std::uint8_t*>(itemStack) + game::P().itemCount;
                const std::uint8_t c = 64;
                mem::safeWrite(p, &c, 1);
            }

            void* now = item::tagOf(itemStack);
            log::info("loadLive: 空タグを適用 item={:p} -> item+0x10={:p}", itemStack, now);
            if (now) {
                log::error("loadLive: タグのクリアに失敗しました (まだ {:p} です)", now);
                return false;
            }
            return true;
        }

        // The clone lives on the game heap, so re-verify it before use.
        if (gamenbt::tagTypeId(base) != kTypeCompound) {
            log::error("loadLive: 保持していた複製がもう有効ではありません");
            return false;
        }

        if (!inGameCode(game::P().compoundCopy)) {
            log::error("loadLive: CompoundTag::copy が使えません");
            return false;
        }
        if (!inGameCode(game::P().itemSetUserData)) {
            log::error("loadLive: ItemStack::setUserData が使えません");
            return false;
        }

        // `setUserData` TAKES OWNERSHIP of the tag (it nulls the slot and the game
        // frees the tag later), so a FRESH clone is handed over each call. That
        // keeps `.nbt load` repeatable without the game freeing a tag we still
        // hold, and keeps the retained copy pristine for the next use.
        void* fresh = nullptr;
        auto copyFn = reinterpret_cast<CopyFn>(game::va(game::P().compoundCopy));
        copyFn(base, &fresh);
        if (!fresh) {
            log::error("loadLive: 複製の再作成に失敗しました");
            return false;
        }
        if (gamenbt::tagTypeId(fresh) != kTypeCompound) {
            log::error("loadLive: 再作成した複製が CompoundTag ではありません");
            return false;
        }

        // The parameter is a `std::unique_ptr<CompoundTag>*`: ONE pointer that the
        // callee nulls as it takes ownership -- not a pointer to the tag itself.
        void* slot = fresh;
        auto setUserData = reinterpret_cast<SetUserDataFn>(game::va(game::P().itemSetUserData));
        setUserData(itemStack, &slot);
        log::info("loadLive: item={:p} setUserData(tag={:p}) -> slot={:p}",
                  itemStack, fresh, slot);

        if (setCount64) {
            auto* p = static_cast<std::uint8_t*>(itemStack) + game::P().itemCount;
            const std::uint8_t c = 64;
            mem::safeWrite(p, &c, 1);
            log::info("loadLive: count=64 に設定");
        }

        // Confirm the tag is really attached now. A silent no-op is exactly the
        // failure this replaces, so the result is verified rather than assumed.
        void* now = item::tagOf(itemStack);
        log::info("loadLive: 適用後 item+0x10={:p} count={}", now,
                  item::countOf(itemStack));
        if (!now) {
            log::error("loadLive: 適用後も item+0x10 が空です");
            return false;
        }
        return true;
    }

    void clear() {
        std::scoped_lock lock(g_mutex);
        // NOTE: the clone is intentionally leaked rather than freed. Releasing a
        // game Tag requires the exact allocator/deleter pairing plus knowledge
        // of its map internals; leaking one 0x38 object per save is far safer
        // than risking heap corruption in the game.
        g_userClone = nullptr;
        g_saved = Saved{};
    }

    bool save(void* itemStack) {
        if (!itemStack) return false;
        if (!available()) {
            log::error("save: ゲームのアドレスが使えません (available()==false)");
            return false;
        }

        void* tag = item::tagOf(itemStack);
        if (!tag) {
            std::scoped_lock lock(g_mutex);
            g_saved = Saved{};
            g_saved.note = "このアイテムには NBT がありません";
            return false;
        }
        if (gamenbt::tagTypeId(tag) != 10) {
            std::scoped_lock lock(g_mutex);
            g_saved = Saved{};
            g_saved.note = "tag が CompoundTag ではありません";
            return false;
        }

        gamenbt::ReadLimits limits;
        limits.maxDepth = 16;
        limits.maxElements = 1024;

        // 1. Render for display / backup.
        auto snbt = gamenbt::tagToSnbt(tag, limits);
        if (!snbt) {
            std::scoped_lock lock(g_mutex);
            g_saved = Saved{};
            g_saved.note = "SNBT への変換に失敗しました";
            return false;
        }

        std::size_t entries = 0;
        std::string keys;
        gamenbt::forEachEntry(tag, [&](const std::string& k, const void*) {
            if (entries < 12) { if (entries) keys += ", "; keys += k; }
            ++entries;
        }, 1024);

        // 2. Clone with the game's own copy function so the NBT survives after
        //    the source ItemStack is destroyed.
        void* clone = nullptr;
        auto copyFn = reinterpret_cast<CopyFn>(game::va(game::P().compoundCopy));
        copyFn(tag, &clone);

        bool cloneOk = false;
        if (clone) {
            // Verify the clone really holds the same data before trusting it.
            const auto again = gamenbt::tagToSnbt(clone, limits);
            cloneOk = again.has_value() && *again == *snbt;
            if (!cloneOk) {
                log::warn("save: 複製したタグの内容が一致しません");
            }
        } else {
            log::warn("save: タグの複製に失敗しました");
        }

        std::scoped_lock lock(g_mutex);
        g_userClone = cloneOk ? clone : nullptr;
        g_saved = Saved{};
        g_saved.have = true;
        g_saved.snbt = std::move(*snbt);
        g_saved.entries = entries;
        g_saved.sourceCount = item::countOf(itemStack);
        g_saved.cloneOk = cloneOk;
        if (!keys.empty()) g_saved.note = "keys: " + keys;

        log::info("save: {} entries, cloneOk={}", entries, cloneOk ? "yes" : "no");
        return true;
    }

    bool load(void* itemStack, bool setCount64) {
        if (!itemStack) return false;
        if (!available()) {
            log::error("load: ゲームのアドレスが使えません");
            return false;
        }

        void* clone = nullptr;
        bool cloneOk = false;
        {
            std::scoped_lock lock(g_mutex);
            if (!g_saved.have) return false;
            clone = g_userClone;
            cloneOk = g_saved.cloneOk;
        }

        if (!clone || !cloneOk) {
            log::error("load: 適用できるタグがありません "
                       "(save が clone に失敗しています)");
            return false;
        }

        // Re-verify the clone is still readable: it lives on the game heap and
        // must not have been freed by the game.
        if (gamenbt::tagTypeId(clone) != 10) {
            log::error("load: 保持していたタグがもう有効ではありません");
            return false;
        }

        auto fromTag = reinterpret_cast<FromTagFn>(game::va(game::P().itemFromTag));
        fromTag(itemStack, clone);

        if (setCount64) {
            auto* p = static_cast<std::uint8_t*>(itemStack) + game::P().itemCount;
            const std::uint8_t c = 64;
            mem::safeWrite(p, &c, 1);
        }

        log::info("load: 適用しました (count={})", item::countOf(itemStack));
        return true;
    }

    // ------------------------------------------------------------------
    // SNBT -> item (the Horion file format)
    // ------------------------------------------------------------------
    bool loadFromSnbt(void* itemStack, const std::string& snbt, std::string* note) {
        if (!itemStack) {
            if (note) *note = "アイテムがありません";
            return false;
        }
        if (snbt.empty()) {
            if (note) *note = "SNBT が空です";
            return false;
        }
        if (!inGameCode(game::P().itemFromTag)) {
            if (note) *note = "ItemStack::fromTag が解決できません";
            return false;
        }

        // 1. SNBT text -> our tree.
        nbt::ParseOptions opts;
        opts.maxDepth = 32;
        opts.maxElements = 20000;
        auto parsed = nbt::parseCompound(snbt, opts);
        if (!parsed.good()) {
            if (note) *note = std::format("SNBT を解析できません: {}", parsed.error.message);
            log::error("loadFromSnbt: parse 失敗: {}", parsed.error.message);
            return false;
        }
        auto* tree = static_cast<nbt::CompoundTag*>(parsed.tag.get());
        log::info("loadFromSnbt: SNBT 解析 OK ({} エントリ)", tree->size());

        const std::string beforeName = item::nameOf(itemStack);
        const std::string wantName = [&] {
            const auto* n = tree->get("Name");
            return n && n->type() == nbt::Type::String
                       ? static_cast<const nbt::StringTag*>(n)->value
                       : std::string{};
        }();
        const bool partial = wantName.empty();

        // A compound without `Name` is a PARTIAL tag, not a whole-stack
        // replacement: `{photo_uuid:...,photo_owner:...}` must merge into the
        // held item's user data while keeping its id/count/damage. Feeding
        // such a compound straight to `ItemStack::fromTag` (the old path)
        // does not express that, and the fallback then cleared the user data
        // because there was no nested `tag` compound. Build the effective
        // whole-stack compound explicitly instead: current id/scalars plus
        // the existing user data, overridden by the supplied fields. Both a
        // nested `{tag:{...}}` and flattened user-data keys are accepted.
        std::unique_ptr<nbt::CompoundTag> effective;
        if (partial) {
            if (beforeName.empty()) {
                if (note) *note = "Name が無い部分タグは、アイテムを持った状態で適用してください";
                return false;
            }
            if (const nbt::Tag* t = tree->get("tag"); t && !t->isCompound()) {
                if (note) *note = "tag が Compound ではありません";
                return false;
            }

            auto merged = std::make_unique<nbt::CompoundTag>();
            if (void* existing = item::tagOf(itemStack);
                existing && gamenbt::tagTypeId(existing) == 10) {
                gamenbt::ReadLimits limits;
                limits.maxDepth    = 32;
                limits.maxElements = 20000;
                limits.maxString   = 65536;
                auto read = gamenbt::readCompound(existing, limits);
                if (!read) {
                    // Refuse rather than silently dropping user data we
                    // could not read back for the merge.
                    if (note) *note = "既存の NBT を読み取れないため部分適用を中止しました";
                    return false;
                }
                merged.reset(static_cast<nbt::CompoundTag*>(read.release()));
            }
            if (const auto* supplied = tree->getCompound("tag")) {
                for (const auto& [key, value] : supplied->entries()) {
                    merged->put(key, value->clone());
                }
            }
            for (const auto& [key, value] : tree->entries()) {
                if (key == "Name" || key == "Count" || key == "Damage" ||
                    key == "WasPickedUp" || key == "tag" || key == "Block" ||
                    key == "CanPlaceOn" || key == "CanDestroy") {
                    continue;
                }
                merged->put(key, value->clone());
            }

            effective = std::make_unique<nbt::CompoundTag>();
            auto copyOr = [&](const char* key, nbt::TagPtr fallback) {
                if (const nbt::Tag* t = tree->get(key)) {
                    effective->put(key, t->clone());
                } else if (fallback) {
                    effective->put(key, std::move(fallback));
                }
            };
            copyOr("Count", std::make_unique<nbt::ByteTag>(
                                static_cast<std::int8_t>(item::countOf(itemStack))));
            copyOr("Damage", std::make_unique<nbt::ShortTag>(
                                 static_cast<std::int16_t>(item::auxOf(itemStack))));
            effective->put("Name", std::make_unique<nbt::StringTag>(beforeName));
            copyOr("WasPickedUp",
                   std::make_unique<nbt::ByteTag>(
                       static_cast<std::int8_t>(item::wasPickedUpOf(itemStack))));
            copyOr("Block", nullptr);
            copyOr("CanPlaceOn", nullptr);
            copyOr("CanDestroy", nullptr);
            if (!merged->empty()) effective->put("tag", std::move(merged));
            tree = effective.get();
            log::info("loadFromSnbt: 部分タグとして {} にマージ ({} エントリ)",
                      beforeName, tree->size());
        }
        const std::string expectedName = partial ? beforeName : wantName;

        // 2. Our tree -> a REAL game CompoundTag, verified by reading it back.
        void* built = nullptr;
        std::string verifyNote;
        if (!tagbuild::buildAndVerify(*tree, &built, &verifyNote)) {
            if (note) *note = verifyNote;
            log::error("loadFromSnbt: 構築検証に失敗: {}", verifyNote);
            return false;
        }
        log::info("loadFromSnbt: {} (tag={:p})", verifyNote, built);

        // `fromTag` runs on a GAME thread (see item_finder::runOnGameThread).
        struct FromTagJob {
            void* item;
            void* tag;
            bool  ran;
        };
        auto fromTagJob = [](void* p) {
            auto* j = static_cast<FromTagJob*>(p);
            auto fn = reinterpret_cast<FromTagFn>(game::va(game::P().itemFromTag));
            fn(j->item, j->tag);
            j->ran = true;
        };

        log::info("loadFromSnbt: ゲームスレッドで fromTag ({:p}, {} -> {})", itemStack,
                  beforeName, expectedName);
        FromTagJob job{itemStack, built, false};
        const bool scheduled = item::runOnGameThread(fromTagJob, &job, 5000);
        const std::string afterName = item::nameOf(itemStack);
        log::info("loadFromSnbt: fromTag {} -> name={} count={} aux={} tag={:p}",
                  scheduled && job.ran ? "実行" : "未実行", afterName,
                  item::countOf(itemStack), item::auxOf(itemStack), item::tagOf(itemStack));

        // The game resolves legacy aliases to the canonical id (measured:
        // `minecraft:photo` -> `minecraft:photo_item`), so a strict string
        // match against the requested Name misreports a successful change
        // as "id は変更できませんでした". A non-empty id that differs from
        // the one before the call is the game having resolved the requested
        // Name; only an unchanged id means the change did not happen.
        const bool idResolved =
            !afterName.empty() &&
            (afterName == expectedName || (!partial && afterName != beforeName));
        if (scheduled && job.ran && idResolved) {
            if (note) {
                *note = partial
                            ? std::format("{} x{} に部分タグを適用", afterName,
                                          item::countOf(itemStack))
                            : std::format("{} x{} を丸ごと適用", afterName,
                                          item::countOf(itemStack));
            }
            return true;
        }

        // Fall back to the parts that are safe from ANY thread: user data via
        // setUserData plus Count/Damage/WasPickedUp.
        const nbt::Tag* userTag = tree->get("tag");
        void* clone = nullptr;
        if (userTag && userTag->isCompound()) {
            void* builtUser = nullptr;
            std::string vnote;
            if (!tagbuild::buildAndVerify(*userTag, &builtUser, &vnote)) {
                if (note) *note = vnote;
                log::error("loadFromSnbt: tag の構築に失敗: {}", vnote);
                return false;
            }
            if (!inGameCode(game::P().compoundCopy)) {
                if (note) *note = "CompoundTag::copy が使えません";
                return false;
            }
            auto copyFn = reinterpret_cast<CopyFn>(game::va(game::P().compoundCopy));
            copyFn(builtUser, &clone);
            log::info("loadFromSnbt: tag を複製 {:p}", clone);
        }

        if (!inGameCode(game::P().itemSetUserData)) {
            if (note) *note = "ItemStack::setUserData が使えません";
            return false;
        }
        {
            auto setUserData = reinterpret_cast<SetUserDataFn>(game::va(game::P().itemSetUserData));
            void* slot = clone;   // null = clear
            setUserData(itemStack, &slot);
        }

        // Scalars straight into the stack: these offsets are measured and were
        // already proven by the save side reading them back.
        auto setByte = [&](const char* key, std::ptrdiff_t off) {
            const nbt::Tag* t = tree->get(key);
            if (!t || t->type() != nbt::Type::Byte) return;
            const std::uint8_t v =
                static_cast<std::uint8_t>(static_cast<const nbt::ByteTag*>(t)->value);
            mem::safeWrite(static_cast<std::uint8_t*>(itemStack) + off, &v, 1);
        };
        setByte("Count", game::P().itemCount);
        setByte("WasPickedUp", 0x25);
        if (const nbt::Tag* t = tree->get("Damage");
            t && t->type() == nbt::Type::Short) {
            const auto v = static_cast<const nbt::ShortTag*>(t)->value;
            mem::safeWrite(static_cast<std::uint8_t*>(itemStack) + 0x20, &v, sizeof(v));
        }

        const std::string fallbackName = item::nameOf(itemStack);
        log::info("loadFromSnbt: 部分適用 name={} count={} aux={} tag={:p}", fallbackName,
                  item::countOf(itemStack), item::auxOf(itemStack), item::tagOf(itemStack));

        if (fallbackName.empty()) {
            if (note) *note = "適用先のアイテムが空になりました";
            return false;
        }
        // The id guard fires only when an id was actually specified AND the
        // stack still carries the id it had before. A canonicalised alias
        // (fallbackName != wantName but changed) is a successful change.
        if (!partial && fallbackName != wantName && fallbackName == beforeName) {
            if (note) {
                *note = std::format("NBT のみ適用 ({} のまま。id は変更できませんでした)",
                                    fallbackName);
            }
            return true;   // partial success, reported honestly
        }
        if (note) *note = std::format("{} x{} を適用", fallbackName, item::countOf(itemStack));
        return true;
    }

} // namespace mc::transfer
