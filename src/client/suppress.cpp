//
// Moonlit Client - game-side input suppression (see suppress.hpp)
//
#include "suppress.hpp"

#include "../core/funchook.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "sig.hpp"

#include <atomic>

namespace mc::suppress {
    namespace {

        std::atomic<bool>          g_active{false};
        std::atomic<std::uint64_t> g_blocked{0};
        // Per-hook counters: without them "the hotbar still scrolled" cannot be
        // told apart from "that function was never called".
        std::atomic<std::uint64_t> g_hitAttack{0};
        std::atomic<std::uint64_t> g_hitSlot14{0};
        std::atomic<std::uint64_t> g_hitSwing{0};
        std::atomic<std::uint64_t> g_hitHotbar{0};
        std::atomic<std::uint64_t> g_hitSlot{0};

        hook::FuncHook* g_attack{};
        hook::FuncHook* g_slot14{};
        hook::FuncHook* g_swing{};
        hook::FuncHook* g_hotbar{};
        hook::FuncHook* g_slot{};
        bool            g_installed{false};

        // The detours deliberately take no parameters: they never call the
        // original (the hook is only enabled while the UI owns the input), so the
        // argument list does not have to match. Only the RETURN value matters.
        bool detourAttack() {
            g_blocked.fetch_add(1, std::memory_order_relaxed);
            g_hitAttack.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        bool detourSlot14() {
            g_blocked.fetch_add(1, std::memory_order_relaxed);
            g_hitSlot14.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        bool detourSwing() {
            g_blocked.fetch_add(1, std::memory_order_relaxed);
            g_hitSwing.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        void detourHotbar() {
            g_blocked.fetch_add(1, std::memory_order_relaxed);
            g_hitHotbar.fetch_add(1, std::memory_order_relaxed);
        }

        bool detourSlot() {
            g_blocked.fetch_add(1, std::memory_order_relaxed);
            g_hitSlot.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        [[nodiscard]] hook::FuncHook* addHook(const char* signature, const char* name,
                                              void* detour) {
            void* target = sig::address(signature);
            if (!target || !mem::inMainModule(target) || !mem::isExecutable(target)) {
                log::warn("suppress: {} が未解決のためフックしません ({})", signature, name);
                return nullptr;
            }
            auto* hookPtr = hook::HookRegistry::get().add(name, target, detour);
            if (!hookPtr) {
                log::warn("suppress: {} のフックを作成できません", name);
                return nullptr;
            }
            // The enable/disable validation probe happens once for all five
            // hooks in install() (batched into one MinHook thread freeze);
            // per-hook probes cost ~100 ms each at inject time.
            const auto& mod = mem::mainModule();
            log::info("suppress: {} をフックしました ({:#x})", name,
                      reinterpret_cast<std::uintptr_t>(target) -
                          reinterpret_cast<std::uintptr_t>(mod.base));
            return hookPtr;
        }

        void applyToAll(bool on) {
            hook::FuncHook* all[] = {g_attack, g_slot14, g_swing, g_hotbar,
                                     g_slot};
            if (hook::FuncHook::setEnabledBatch(all, on)) return;
            // Batch refused: fall back to individual toggles so one bad
            // hook cannot leave the rest in the wrong state.
            for (hook::FuncHook* h : all) {
                if (!h) continue;
                if (on) {
                    h->enable();
                } else {
                    h->disable();
                }
            }
        }

        // Enables every created hook once so MinHook validates the targets,
        // then disables them again: the UI-open transition enables them for
        // real. Batched, this is two thread freezes instead of ten.
        void probeAll() {
            hook::FuncHook** slots[] = {&g_attack, &g_slot14, &g_swing,
                                        &g_hotbar, &g_slot};
            hook::FuncHook* all[] = {g_attack, g_slot14, g_swing, g_hotbar,
                                     g_slot};
            if (hook::FuncHook::setEnabledBatch(all, true)) {
                if (hook::FuncHook::setEnabledBatch(all, false)) return;
                // Could not turn them back off in one go: do it per hook so
                // suppression never stays armed while the UI is closed.
                for (hook::FuncHook* h : all) {
                    if (h) h->disable();
                }
                return;
            }
            // Batch enable refused: probe individually and drop the hooks
            // MinHook will not enable, as the old per-hook probe did.
            for (hook::FuncHook** slot : slots) {
                hook::FuncHook* h = *slot;
                if (!h) continue;
                if (!h->enable()) {
                    log::warn("suppress: {} のフックを有効化できません ({})",
                              h->name(), h->lastError());
                    h->remove();
                    *slot = nullptr;
                    continue;
                }
                h->disable();
            }
        }

    } // namespace

    bool install() {
        if (g_installed) return g_attack != nullptr;
        g_installed = true;
        g_attack = addHook("GameMode::attack", "GameMode::attack",
                           reinterpret_cast<void*>(&detourAttack));
        g_slot14 = addHook("GameMode::slot14", "GameMode::slot14",
                           reinterpret_cast<void*>(&detourSlot14));
        g_swing = addHook("Player::swing", "Player::swing",
                          reinterpret_cast<void*>(&detourSwing));
        g_hotbar = addHook("moveHotbarSelection", "moveHotbarSelection",
                           reinterpret_cast<void*>(&detourHotbar));
        g_slot = addHook("setSelectedSlot", "setSelectedSlot",
                         reinterpret_cast<void*>(&detourSlot));
        probeAll();
        const int ok = (g_attack ? 1 : 0) + (g_slot14 ? 1 : 0) + (g_swing ? 1 : 0) +
                       (g_hotbar ? 1 : 0) + (g_slot ? 1 : 0);
        log::info("suppress: {}/5 本のフックを設置しました (UI表示中のみ有効)", ok);
        return g_attack != nullptr;
    }

    void setActive(bool on) {
        if (on == g_active.exchange(on, std::memory_order_relaxed)) return;
        applyToAll(on);
        if (on) {
            log::info("suppress: 入力抑制を有効にしました (攻撃/スイング/ホットバー/slot)");
        } else {
            const auto attack = g_hitAttack.exchange(0, std::memory_order_relaxed);
            const auto slot14 = g_hitSlot14.exchange(0, std::memory_order_relaxed);
            const auto swing = g_hitSwing.exchange(0, std::memory_order_relaxed);
            const auto hotbar = g_hitHotbar.exchange(0, std::memory_order_relaxed);
            const auto slot = g_hitSlot.exchange(0, std::memory_order_relaxed);
            g_blocked.store(0, std::memory_order_relaxed);
            log::info("suppress: 入力抑制を無効にしました "
                      "(攻撃 {} / slot14 {} / スイング {} / ホットバー {} / slot {})",
                      attack, slot14, swing, hotbar, slot);
        }
    }

    bool active() { return g_active.load(std::memory_order_relaxed); }

    std::uint64_t takeBlockedCount() {
        return g_blocked.exchange(0, std::memory_order_relaxed);
    }

    void remove() {
        g_active.store(false, std::memory_order_relaxed);
        for (hook::FuncHook** h : {&g_attack, &g_slot14, &g_swing, &g_hotbar, &g_slot}) {
            if (!*h) continue;
            (*h)->remove();
            *h = nullptr;
        }
        g_installed = false;
    }

} // namespace mc::suppress
