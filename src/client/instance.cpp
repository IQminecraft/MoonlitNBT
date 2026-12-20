//
// Moonlit NBT Client - ClientInstance ownership and slot calls (see instance.hpp)
//
#include "instance.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "game.hpp"

#include <cstdint>
#include <cstring>

namespace mc::instance {
    namespace {

        // The one published pair. Every reader takes a snapshot; every writer
        // (observe/reset) replaces the pair and the generation together.
        State g_state;

        [[nodiscard]] bool executableInModule(const void* p) {
            return p && mem::inMainModule(p) && mem::isExecutable(p);
        }

        [[nodiscard]] void* vtableOf(void* object) {
            void* vt = nullptr;
            if (!object || mem::inMainModule(object) ||
                !mem::safeRead(object, &vt, sizeof(vt))) {
                return nullptr;
            }
            return vt && mem::inMainModule(vt) ? vt : nullptr;
        }

        [[nodiscard]] void* slotTarget(void* ci, int slot) {
            if (!ci || slot <= 0) return nullptr;
            void* vt = vtableOf(ci);
            if (!vt) return nullptr;
            void* fn = nullptr;
            if (!mem::safeRead(static_cast<void**>(vt) + slot, &fn, sizeof(fn)) ||
                !executableInModule(fn)) {
                return nullptr;
            }
            return fn;
        }

        bool callSlot(int slot, const char* what) {
            const Snapshot s = g_state.snapshot();
            if (!s.ci || s.trust == Trust::none) {
                log::warn("instance: {} を呼べません (ClientInstance 未捕捉)", what);
                return false;
            }
            void* fn = slotTarget(s.ci, slot);
            if (!fn) {
                log::warn("instance: {} スロット {} を呼べません (未固定/不正)", what, slot);
                return false;
            }
            reinterpret_cast<void (*)(void*)>(fn)(s.ci);
            return true;
        }

        [[nodiscard]] bool knownPlayerVtable(void* vt) {
            const auto& p = game::P();
            for (std::uintptr_t v : p.localPlayerVtables) {
                if (v && game::va(v) == vt) return true;
            }
            return false;
        }

        // Logs what the live module showed next to what the profile claims.
        // The profile values are only ever changed from this evidence (P1-4).
        void logCapture(const void* ci, const void* vt, Trust level) {
            const auto& p = game::P();
            const auto& mod = mem::mainModule();
            const auto rva = [&](const void* ptr) {
                return reinterpret_cast<std::uintptr_t>(ptr) -
                       reinterpret_cast<std::uintptr_t>(mod.base);
            };
            log::info("instance: ClientInstance={:p} を捕捉しました (信頼={})", ci,
                      trustName(level));
            log::info("instance: profile={} 実測 vtable RVA={:#x} "
                      "(ciVtable={:#x}/RVA {:#x}) ciGuiData=+{:#x} "
                      "guiVtable={:#x} slotLocalPlayer={}",
                      p.id, rva(vt), p.ciVtable,
                      p.ciVtable ? rva(game::va(p.ciVtable)) : 0, p.ciGuiData,
                      p.guiVtable, p.ciSlotLocalPlayer);
            if (p.ciVtable == 0) {
                log::warn("instance: このビルドは ciVtable 未固定のため、スロット形状"
                          "だけで捕捉しています (カーソル用途のみ。LocalPlayer/GuiData "
                          "の信頼済み経路には使いません)");
            }
            if (p.ciGuiData == 0 || p.guiVtable == 0) {
                log::info("instance: ciGuiData/guiVtable 未固定のため、GuiData は"
                          "従来のヒープ走査で解決します");
            } else {
                // P1-4: record the LIVE GuiData pointer when the offset is
                // pinned, next to the profile value.
                void* gui = nullptr;
                if (mem::safeRead(static_cast<const std::uint8_t*>(ci) + p.ciGuiData,
                                  &gui, sizeof(gui)) && gui) {
                    log::info("instance: 実測 ciGuiData(+{:#x}) => {:p}", p.ciGuiData,
                              gui);
                }
            }
        }

    } // namespace

    bool observe(void* ci, bool worldContext) {
        if (!ci || mem::inMainModule(ci)) return false;

        // A menu/title-screen context must not replace or invalidate a different
        // instance that was accepted from the world (P1-8). When nothing is
        // published yet it may still publish (marked inWorld=false).
        const Snapshot current = g_state.snapshot();
        if (!worldContext && current.ci && current.ci != ci) {
            static void* s_lastMenu = nullptr;
            if (ci != s_lastMenu) {
                s_lastMenu = ci;
                log::info("instance: ワールド外の UI 文脈の ClientInstance {:p} は"
                          "無視します (公開中 {:p})", ci, current.ci);
            }
            return false;
        }

        const auto& p = game::P();
        // Fast path: same CI already published at full trust. observe() runs
        // on every UI-context construction (per frame); re-validating meant
        // several safeRead (VirtualQuery+RPM) calls per frame. Direct vtable
        // compare only -- the object was proven when first published, and a
        // different vtable at the same address falls through to full checks.
        if (current.ci == ci && current.trust == Trust::full && p.ciVtable) {
            void* vtDirect = nullptr;
            std::memcpy(&vtDirect, ci, sizeof(vtDirect));
            if (vtDirect == game::va(p.ciVtable)) {
                (void)g_state.publish(ci, Trust::full,
                                      worldContext || current.inWorld);
                return true;
            }
        }
        void* vt = vtableOf(ci);

        // A rejected pointer is retried on every context construction. Log it
        // once per distinct pointer instead of flooding the log at frame rate.
        static void* s_lastRejected = nullptr;
        const auto reject = [&](const char* why, const void* a, const void* b) {
            const bool invalidated = g_state.reject(ci);
            if (ci != s_lastRejected) {
                s_lastRejected = ci;
                if (b) {
                    log::warn("instance: {} ({:p} / {:p})", why, a, b);
                } else {
                    log::warn("instance: {} ({:p})", why, a);
                }
                if (invalidated) {
                    log::warn("instance: 検証に失敗したため公開中の ClientInstance を"
                              "無効化しました (世代を進めます)");
                }
            }
            return false;
        };

        if (!vt) return reject("ClientInstance の vtable を読めません", ci, nullptr);

        Trust level = Trust::none;
        if (p.ciVtable) {
            void* expected = game::va(p.ciVtable);
            if (!expected || vt != expected) {
                return reject("ClientInstance の vtable がプロファイルと一致しません",
                              vt, expected);
            }
            level = Trust::full;
        }

        // A pinned grab/release pair is a second, independent shape check. When
        // the vtable could not prove identity (1.26.63.01), this slot shape is
        // the ONLY check, which is why it is accepted as Trust::cursor and never
        // as Trust::full.
        if (p.ciSlotGrab > 0 && p.ciSlotRelease > 0) {
            void* grab = slotTarget(ci, p.ciSlotGrab);
            void* release = slotTarget(ci, p.ciSlotRelease);
            if (!grab || !release || grab == release) {
                if (level == Trust::full) {
                    // Identity is proven; only the cursor helper is disabled.
                    log::warn("instance: grab/release スロットが不正です "
                              "(grab={:p} / release={:p})。カーソル操作のみ無効化します",
                              grab, release);
                } else {
                    return reject("grab/release スロットが不正です", grab, release);
                }
            } else if (level == Trust::none) {
                level = Trust::cursor;
            }
        } else if (level == Trust::none) {
            return reject("vtable も grab/release スロットも未固定です", ci, nullptr);
        }

        s_lastRejected = nullptr;
        // A menu context that sees the SAME instance must not downgrade an
        // in-world publication: pause/inventory screens construct UI contexts
        // too, and the data path would otherwise lose LocalPlayer/GuiData until
        // the next world frame.
        const bool sameAsPublished = current.ci == ci;
        const bool inWorld =
            worldContext || (sameAsPublished && current.inWorld);
        // publish() replaces the whole pair (pointer, trust, in-world) in one
        // lock and bumps the generation only when something really changed
        // (including the same address coming back at a different trust level).
        if (g_state.publish(ci, level, inWorld)) logCapture(ci, vt, level);
        return true;
    }

    bool observeContext(void* ctx, bool worldContext) {
        if (!ctx || mem::inMainModule(ctx)) return false;
        void* ci = nullptr;
        if (!mem::safeRead(static_cast<std::uint8_t*>(ctx) + 0x08, &ci, sizeof(ci))) {
            return false;
        }
        return observe(ci, worldContext);
    }

    Snapshot snapshot() { return g_state.snapshot(); }

    Trust trust() { return g_state.snapshot().trust; }

    void* clientInstance() { return g_state.snapshot().ci; }

    namespace {
        void* guiDataImpl(bool requireInWorld) {
            const Snapshot s = g_state.snapshot();
            if (s.trust != Trust::full || (requireInWorld && !s.inWorld) || !s.ci)
                return nullptr;
            const auto& p = game::P();
            if (p.ciGuiData <= 0 || p.guiVtable == 0) return nullptr;

            void* gui = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(s.ci) + p.ciGuiData, &gui,
                               sizeof(gui))) {
                return nullptr;
            }
            if (!gui || mem::inMainModule(gui) || !mem::isReadable(gui, 8)) return nullptr;

            std::uintptr_t vt = 0;
            if (!mem::safeRead(gui, &vt, sizeof(vt))) return nullptr;
            if (vt != reinterpret_cast<std::uintptr_t>(game::va(p.guiVtable))) return nullptr;
            return gui;
        }
    } // namespace

    void* guiData() { return guiDataImpl(true); }

    void* guiDataForMetrics() { return guiDataImpl(false); }

    void* localPlayer() {
        const Snapshot s = g_state.snapshot();
        if (s.trust != Trust::full || !s.inWorld || !s.ci) return nullptr;
        const auto& p = game::P();
        if (p.ciSlotLocalPlayer <= 0) return nullptr;
        // Cache the slot target per CI (called every frame).
        static void* s_ci = nullptr;
        static void* s_fn = nullptr;
        void* fn = nullptr;
        if (s_ci == s.ci && s_fn) {
            fn = s_fn;
        } else {
            fn = slotTarget(s.ci, p.ciSlotLocalPlayer);
            s_ci = s.ci;
            s_fn = fn;
        }
        if (!fn) return nullptr;

        void* player = reinterpret_cast<void* (*)(void*)>(fn)(s.ci);
        if (!player || mem::inMainModule(player)) return nullptr;
        void* vt = nullptr;
        std::memcpy(&vt, player, sizeof(vt));  // live object from CI slot
        if (!vt || !mem::inMainModule(vt)) return nullptr;
        if (!knownPlayerVtable(vt)) {
            // The player vtable list is a whitelist, not a wildcard: a wrong
            // slot must not hand out an arbitrary heap object.
            return nullptr;
        }
        return player;
    }

    void* grabFunction() {
        return slotTarget(g_state.snapshot().ci, game::P().ciSlotGrab);
    }

    void* releaseFunction() {
        return slotTarget(g_state.snapshot().ci, game::P().ciSlotRelease);
    }

    bool grab() { return callSlot(game::P().ciSlotGrab, "grab"); }
    bool release() { return callSlot(game::P().ciSlotRelease, "release"); }

    void reset() {
        if (g_state.reset()) {
            log::info("instance: ClientInstance を破棄しました");
        }
    }

} // namespace mc::instance
