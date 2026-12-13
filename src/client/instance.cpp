//
// Moonlit NBT Client - ClientInstance ownership and slot calls (see instance.hpp)
//
#include "instance.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "game.hpp"

#include <atomic>
#include <cstdint>

namespace mc::instance {
    namespace {

        std::atomic<void*> g_ci{nullptr};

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
            void* ci = g_ci.load(std::memory_order_acquire);
            void* fn = slotTarget(ci, slot);
            if (!fn) {
                log::warn("instance: {} スロット {} を呼べません (未固定/不正)", what, slot);
                return false;
            }
            reinterpret_cast<void (*)(void*)>(fn)(ci);
            return true;
        }

        [[nodiscard]] bool knownPlayerVtable(void* vt) {
            const auto& p = game::P();
            for (std::uintptr_t v : p.localPlayerVtables) {
                if (v && game::va(v) == vt) return true;
            }
            return false;
        }

    } // namespace

    bool observe(void* ci) {
        if (!ci || mem::inMainModule(ci)) return false;
        // The constructor runs on every frame; once this exact pointer is
        // published there is nothing left to validate.
        if (ci == g_ci.load(std::memory_order_acquire)) return true;
        const auto& p = game::P();
        void* vt = vtableOf(ci);

        // A rejected pointer is retried on every context construction. Log it
        // once per distinct pointer instead of flooding the log at frame rate.
        static void* s_lastRejected = nullptr;
        const auto reject = [&](const char* why, const void* a, const void* b) {
            if (ci != s_lastRejected) {
                s_lastRejected = ci;
                if (b) {
                    log::warn("instance: {} ({:p} / {:p})", why, a, b);
                } else {
                    log::warn("instance: {} ({:p})", why, a);
                }
            }
            return false;
        };

        if (!vt) return reject("ClientInstance の vtable を読めません", ci, nullptr);

        if (p.ciVtable) {
            void* expected = game::va(p.ciVtable);
            if (!expected || vt != expected) {
                return reject("ClientInstance の vtable がプロファイルと一致しません",
                              vt, expected);
            }
        }

        // A pinned grab/release pair is a second, independent shape check: the
        // slots must point at executable code and must not be the same stub.
        if (p.ciSlotGrab > 0 && p.ciSlotRelease > 0) {
            void* grab = slotTarget(ci, p.ciSlotGrab);
            void* release = slotTarget(ci, p.ciSlotRelease);
            if (!grab || !release || grab == release) {
                return reject("grab/release スロットが不正です", grab, release);
            }
        }

        s_lastRejected = nullptr;
        void* previous = g_ci.exchange(ci, std::memory_order_acq_rel);
        if (previous != ci) {
            const auto& mod = mem::mainModule();
            const auto rva = [&](const void* ptr) {
                return reinterpret_cast<std::uintptr_t>(ptr) -
                       reinterpret_cast<std::uintptr_t>(mod.base);
            };
            // Stage 0 measurement: record what the live module actually showed
            // next to what the profile claims. The profile values are only ever
            // changed from this line's evidence (see game_profile.cpp).
            log::info("instance: ClientInstance={:p} を捕捉しました", ci);
            log::info("instance: profile={} 実測 vtable RVA={:#x} "
                      "(ciVtable={:#x}/RVA {:#x}) ciGuiData=+{:#x} "
                      "guiVtable={:#x} slotLocalPlayer={}",
                      p.id, rva(vt),
                      p.ciVtable,
                      p.ciVtable ? rva(game::va(p.ciVtable)) : 0,
                      p.ciGuiData, p.guiVtable, p.ciSlotLocalPlayer);
            if (p.ciVtable == 0) {
                log::warn("instance: このビルドは ciVtable 未固定のため、"
                          "スロット形状だけで捕捉しています (LocalPlayer/GuiData の"
                          "信頼済み経路には使いません)");
            }
            if (p.ciGuiData == 0 || p.guiVtable == 0) {
                log::info("instance: ciGuiData/guiVtable 未固定のため、GuiData は"
                          "従来のヒープ走査で解決します");
            }
        }
        return true;
    }

    bool observeContext(void* ctx) {
        if (!ctx || mem::inMainModule(ctx)) return false;
        void* ci = nullptr;
        if (!mem::safeRead(static_cast<std::uint8_t*>(ctx) + 0x08, &ci, sizeof(ci))) {
            return false;
        }
        return observe(ci);
    }

    void* clientInstance() {
        return g_ci.load(std::memory_order_acquire);
    }

    void* guiData() {
        void* ci = clientInstance();
        if (!ci) return nullptr;
        const auto& p = game::P();
        if (p.ciGuiData <= 0 || p.guiVtable == 0) return nullptr;

        void* gui = nullptr;
        if (!mem::safeRead(static_cast<std::uint8_t*>(ci) + p.ciGuiData, &gui,
                           sizeof(gui))) {
            return nullptr;
        }
        if (!gui || mem::inMainModule(gui) || !mem::isReadable(gui, 8)) return nullptr;

        std::uintptr_t vt = 0;
        if (!mem::safeRead(gui, &vt, sizeof(vt))) return nullptr;
        if (vt != reinterpret_cast<std::uintptr_t>(game::va(p.guiVtable))) return nullptr;
        return gui;
    }

    void* localPlayer() {
        void* ci = clientInstance();
        const auto& p = game::P();
        if (!ci || p.ciSlotLocalPlayer <= 0) return nullptr;
        void* fn = slotTarget(ci, p.ciSlotLocalPlayer);
        if (!fn) return nullptr;

        void* player = reinterpret_cast<void* (*)(void*)>(fn)(ci);
        if (!player || mem::inMainModule(player) || !mem::isReadable(player, 8)) {
            return nullptr;
        }
        void* vt = nullptr;
        if (!mem::safeRead(player, &vt, sizeof(vt))) return nullptr;
        if (!vt || !mem::inMainModule(vt)) return nullptr;
        if (!knownPlayerVtable(vt)) {
            // The player vtable list is a whitelist, not a wildcard: a wrong
            // slot must not hand out an arbitrary heap object.
            return nullptr;
        }
        return player;
    }

    void* grabFunction() {
        return slotTarget(clientInstance(), game::P().ciSlotGrab);
    }

    void* releaseFunction() {
        return slotTarget(clientInstance(), game::P().ciSlotRelease);
    }

    bool grab() { return callSlot(game::P().ciSlotGrab, "grab"); }
    bool release() { return callSlot(game::P().ciSlotRelease, "release"); }
    bool refocus() { return callSlot(game::P().ciSlotRefocus, "refocus"); }

    void reset() {
        if (g_ci.exchange(nullptr, std::memory_order_acq_rel)) {
            log::info("instance: ClientInstance を破棄しました");
        }
    }

    std::string status() {
        void* ci = clientInstance();
        if (!ci) return "ClientInstance 未捕捉";
        void* gui = guiData();
        return gui ? "ClientInstance/GuiData 解決済み" : "ClientInstance のみ捕捉";
    }

} // namespace mc::instance
