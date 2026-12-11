//
// Moonlit NBT Client - game-side descriptors
//
#include "game.hpp"

#include "../core/log.hpp"
#include "../core/memory.hpp"

#include <format>

namespace mc::game {
    namespace {

        Resolved g_resolved;

        bool isCode(std::uintptr_t fileVa) {
            void* p = va(fileVa);
            if (!p || !mem::inMainModule(p)) return false;
            for (const auto& s : mem::executableSections()) {
                const auto* b = static_cast<const std::uint8_t*>(p);
                if (b >= s.start && b < s.start + s.size) return true;
            }
            return false;
        }

        void requireCode(std::vector<std::string>& failures, const char* name,
                         std::uintptr_t fileVa) {
            if (!fileVa) {
                failures.push_back(std::format("{}: このビルドでは未確定です", name));
                return;
            }
            if (!isCode(fileVa)) {
                failures.push_back(std::format("{} ({:#x}) が実行セクション外です",
                                               name, fileVa));
            }
        }

    } // namespace

    void* va(std::uintptr_t fileVa) noexcept {
        if (fileVa == 0) return nullptr;   // "not pinned for this build"
        const auto& m = mem::mainModule();
        if (!m.valid()) return nullptr;
        // fileVa is a preferred-base VA; rebase onto the actual load address.
        constexpr std::uintptr_t kPreferredBase = 0x140000000ull;
        if (fileVa < kPreferredBase) return nullptr;
        return m.base + (fileVa - kPreferredBase);
    }

    bool looksLikeTag(const void* p) noexcept {
        if (!p || !mem::isReadable(p, 8)) return false;

        const auto vtable = *static_cast<std::uintptr_t* const*>(p);
        if (!vtable || !mem::isReadable(vtable, 8 * 32)) return false;
        if (!mem::inMainModule(vtable)) return false;

        const int id = tagIdOf(p);
        return id >= 1 && id <= 15;
    }

    int tagIdAtSlot(const void* tag, int slot) noexcept {
        if (!tag || !mem::isReadable(tag, 8)) return -1;

        void* const* vtbl = *static_cast<void* const* const*>(tag);
        if (!vtbl) return -1;
        if (!mem::isReadable(vtbl + slot, 8)) return -1;

        void* fn = vtbl[slot];
        if (!fn || !mem::inMainModule(fn)) return -1;
        if (!mem::isReadable(fn, 3)) return -1;

        const auto* b = static_cast<const std::uint8_t*>(fn);
        if (b[0] == 0xB0 && b[2] == 0xC3) return b[1];
        if (b[0] == 0xB8 && mem::isReadable(fn, 6) && b[5] == 0xC3) {
            std::int32_t v = 0;
            std::memcpy(&v, b + 1, 4);
            return v;
        }
        return -1;
    }

    int tagIdOf(const void* tag) noexcept {
        if (!tag || !mem::isReadable(tag, 8)) return -1;

        void* const* vtbl = *static_cast<void* const* const*>(tag);
        if (!vtbl) return -1;

        // Live library first (slot 5), then the dead duplicate (slot 25).
        // Handling both matters: live testing captured the player's sword
        // CompoundTag through slot 5 while some of its child tags only resolved
        // through slot 25.
        const auto& p = profile();
        if (const int id = tagIdAtSlot(tag, p.tagSlotGetId); id >= 1 && id <= 15) {
            return id;
        }
        if (const int id = tagIdAtSlot(tag, p.tagSlotGetIdAlt); id >= 1 && id <= 15) {
            return id;
        }
        return -1;
    }

    const Resolved& initialize() {
        g_resolved = Resolved{};

        const auto& m = mem::mainModule();
        if (!m.valid()) {
            g_resolved.summary = "main module not resolved";
            log::error("ゲームモジュールを特定できませんでした");
            return g_resolved;
        }

        log::info("モジュール {} base={:p} size=0x{:X}",
                  m.name, static_cast<void*>(m.base), m.size);

        // ---- pick a profile: the module version decides, the Tag vtables are
        //      the proof. Unknown versions fall back to whichever table passes.
        if (!selectProfile()) {
            g_resolved.failures.push_back(
                std::format("対応プロファイルがありません (version={})",
                            moduleVersion().empty() ? "?" : moduleVersion()));
        }

        const Profile& p = profile();
        log::info("プロファイル: {} (exe version={})", p.id,
                  moduleVersion().empty() ? "?" : moduleVersion());

        // ---- validate the Tag vtables. These are the foundation of everything.
        std::string why;
        if (!validateProfile(p, &why)) {
            g_resolved.failures.push_back("Tag vtable 検証: " + why);
        } else {
            log::info("  Tag vtable 検証 OK (getId slot {} / fallback {})",
                      p.tagSlotGetId, p.tagSlotGetIdAlt);
        }

        // ---- every game function the client calls must be executable code.
        struct Entry { const char* name; std::uintptr_t fileVa; };
        const Entry functions[] = {
            {"Tag::create",         p.tagCreate},
            {"CompoundTag::putTag", p.putTag},
            {"ListTag::add",        p.listAdd},
            {"CompoundTag::copy",   p.compoundCopy},
            {"ItemStack::ctor",     p.itemCtor},
            {"ItemStack::copy",     p.itemCopy},
            {"ItemStack::setUserData", p.itemSetUserData},
            {"ItemStack::fromTag",  p.itemFromTag},
            {"ItemStack::save",     p.itemSave},
            {"Item identifier",     p.itemIdentifier},
            {"GuiData::_addMessage", p.addMessage},
            {"GuiMessage::copy",    p.msgCopyCtor},
            {"GuiMessage::~",       p.msgDtor},
        };
        for (const auto& e : functions) {
            requireCode(g_resolved.failures, e.name, e.fileVa);
        }

        // Chat input is optional (a wrong chat-box vtable only disables the
        // chat-command path); report it without failing the whole client.
        if (p.packetBuilder && !isCode(p.packetBuilder)) {
            log::warn("  chat: packet builder ({:#x}) が実行セクション外です",
                      p.packetBuilder);
        }
        if (p.chatBoxVtable) {
            void* vt = va(p.chatBoxVtable);
            if (!vt || !mem::inMainModule(vt)) {
                log::warn("  chat: text-box vtable ({:#x}) を解決できません",
                          p.chatBoxVtable);
            }
        }

        g_resolved.ok = g_resolved.failures.empty();
        if (g_resolved.ok) {
            g_resolved.summary = std::format("profile {} validated", p.id);
            log::info("NBT 基盤の検証に成功しました");
        } else {
            g_resolved.summary = std::format("{} 件の検証に失敗", g_resolved.failures.size());
            for (const auto& f : g_resolved.failures) log::error("  {}", f);
        }

        // NOTE: there is deliberately NO self-test that CALLS game code here.
        //
        // Injection must never call game code speculatively (an earlier version
        // invoked Tag::create with the wrong ABI and crashed the game on inject).
        // Everything above is pure module-memory reading.
        return g_resolved;
    }

    std::string report() {
        const Profile& p = profile();
        std::string out = std::format("main module: {} base={:p} size=0x{:X}\n",
                                      mem::mainModule().name,
                                      static_cast<void*>(mem::mainModule().base),
                                      mem::mainModule().size);
        out += std::format("exe version: {}\n", moduleVersion().empty() ? "?" : moduleVersion());
        out += std::format("profile    : {}\n", p.id);
        out += std::format("executable sections: {}\n", mem::executableSections().size());
        for (const auto& s : mem::sections()) {
            out += std::format("  {:<8} {:p} size=0x{:<10X} {}{}\n", s.name,
                               static_cast<void*>(s.start), s.size,
                               s.readable() ? "R" : "-",
                               s.executable() ? "X" : "-");
        }
        out += std::format("resolved: {}\n", g_resolved.ok ? "yes" : "NO");
        out += std::format("summary : {}\n", g_resolved.summary);
        for (const auto& f : g_resolved.failures) out += std::format("  fail: {}\n", f);
        return out;
    }

} // namespace mc::game
