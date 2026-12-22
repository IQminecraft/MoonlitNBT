//
// Moonlit Client - game-side input suppression (see suppress.hpp)
//
#include "suppress.hpp"

#include "../core/funchook.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "sig.hpp"
#include "codebuilder_webview.hpp"
#include "game.hpp"
#include "item_finder.hpp"
#include "player.hpp"
#include <cstdint>
#include <cstring>

#include <atomic>

namespace mc::suppress {
    namespace {

        std::atomic<bool>          g_active{false};
        std::atomic<std::uint64_t> g_blocked{0};
        // Per-hook counters: without them "the hotbar still scrolled" cannot be
        // told apart from "that function was never called".
        std::atomic<std::uint64_t> g_hitAttack{0};
        std::atomic<std::uint64_t> g_hitSlot14{0};
        std::atomic<std::uint64_t> g_hitUseItemOn{0};
        std::atomic<std::uint64_t> g_hitStartDestroy{0};
        std::atomic<std::uint64_t> g_hitContinueDestroy{0};
        std::atomic<std::uint64_t> g_hitSwing{0};
        std::atomic<std::uint64_t> g_hitHotbar{0};
        std::atomic<std::uint64_t> g_hitSlot{0};

        hook::FuncHook* g_attack{};
        hook::FuncHook* g_slot14{};
        hook::FuncHook* g_useItemOn{};
        hook::FuncHook* g_startDestroy{};
        hook::FuncHook* g_continueDestroy{};
        hook::FuncHook* g_swing{};
        hook::FuncHook* g_hotbar{};
        hook::FuncHook* g_slot{};
        bool            g_installed{false};
        UseItemOnGate   g_useItemOnGate{nullptr};

        // attack / slot14 are ALWAYS enabled (v1.1.0): they are the
        // scan-free ServerPlayer capture path. The integrated server
        // calls the same GameMode bodies with the ServerPlayer's
        // GameMode (ItemUseOnActor dispatch: slot+0x70 interact /
        // slot+0x78 attack, rcx=*(player+0xae0)), so offering
        // GameMode+0x08 to player::observeAuthoritativeGameMode
        // captures the authoritative player on the first entity
        // attack/interact after a post-entry inject. Client calls
        // offer the LocalPlayer and are rejected by vtable.
        //
        // ABI (71 verified 2026-12-22, findings-heap-scan-removal):
        // attack body (sig target) is (GameMode*, Actor* target,
        // uint8 flag, Vec3* click); the vtable slot15 wrapper sets
        // flag=1. slot14 is (GameMode*, Actor* target, Vec3* click,
        // uint8). Both return bool in al and take no stack args, so
        // forwarding the four register qwords verbatim is exact.
        // While a UI owns the input they suppress instead (return
        // false, original not called) as before.
        bool detourAttack(void* gameMode, void* target,
                          std::uintptr_t flag, void* click) {
            if (g_active.load(std::memory_order_relaxed)) {
                g_blocked.fetch_add(1, std::memory_order_relaxed);
                g_hitAttack.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            player::observeAuthoritativeGameMode(
                gameMode, "GameMode::attack");
            return g_attack->callOriginal<bool>(gameMode, target, flag,
                                                click);
        }

        bool detourSlot14(void* gameMode, void* target, void* click,
                          std::uintptr_t flag) {
            if (g_active.load(std::memory_order_relaxed)) {
                g_blocked.fetch_add(1, std::memory_order_relaxed);
                g_hitSlot14.fetch_add(1, std::memory_order_relaxed);
                return false;
            }
            player::observeAuthoritativeGameMode(
                gameMode, "GameMode::slot14");
            return g_slot14->callOriginal<bool>(gameMode, target, click,
                                                flag);
        }

        // Right-click placement / interaction (GameMode vtable slot13).
        // Without this the UI click placed blocks behind the panel --
        // slot14 alone is only the other attack/interact body.
        // Full ABI (71 verified 2026-12-20): hidden out-result
        // byte, ItemStack&, BlockPos&, face, hitPos&, hand,
        // Block const*, isFirstEvent. Always enabled: while a
        // UI is open it suppresses (out=0), otherwise it calls
        // the original and reports successful block placement
        // to the CodeBuilder host (BlockPlaced event).
        std::uint8_t* detourUseItemOn(void* self, std::uint8_t* out,
                                      void* itemStack,
                                      const std::int32_t* pos,
                                      std::uint8_t face,
                                      const float* hitPos,
                                      std::uint8_t hand,
                                      const void* block,
                                      std::uint8_t isFirst) {
            if (g_active.load(std::memory_order_relaxed)) {
                g_blocked.fetch_add(1, std::memory_order_relaxed);
                g_hitUseItemOn.fetch_add(1, std::memory_order_relaxed);
                if (out) *out = 0;
                return out;
            }
            // Scan-free ServerPlayer capture (v1.1.0): the server
            // validates placement through the same GameMode body, so
            // a post-entry inject captures on first block placement.
            player::observeAuthoritativeGameMode(
                self, "GameMode::useItemOn");
            // Capture before the call: placement may consume it.
            std::string itemId;
            int aux = 0;
            bool isBlockItem = false;
            if (itemStack && mem::isReadable(itemStack, 0x28)) {
                void* itemBlock = nullptr;
                std::memcpy(&itemBlock,
                            static_cast<const std::uint8_t*>(itemStack) +
                                game::P().itemBlock,
                            sizeof(itemBlock));
                isBlockItem = itemBlock != nullptr;
                if (item::countOf(itemStack) > 0) {
                    itemId = item::nameOf(itemStack);
                    aux = item::auxOf(itemStack);
                }
            }
            if (g_useItemOnGate && pos && hitPos) {
                UseItemOnInfo info{};
                info.gameMode = self;
                info.itemStack = itemStack;
                info.pos[0] = pos[0];
                info.pos[1] = pos[1];
                info.pos[2] = pos[2];
                info.face = face;
                info.hitPos[0] = hitPos[0];
                info.hitPos[1] = hitPos[1];
                info.hitPos[2] = hitPos[2];
                info.hand = hand;
                info.block = block;
                info.isFirst = isFirst;
                info.isBlockItem = isBlockItem;
                info.itemId = itemId.c_str();
                if (g_useItemOnGate(info)) {
                    if (out) *out = 0;
                    return out;
                }
            }
            auto* r = g_useItemOn->callOriginal<std::uint8_t*>(
                self, out, itemStack, pos, face, hitPos, hand,
                block, isFirst);
            if (isBlockItem && !itemId.empty() && out &&
                (*out & 1))
                cbwebview::onBlockPlaced(itemId, aux);
            return r;
        }

        // Left-click block breaking (GameMode vtable slot1/2). The
        // swing animation was already suppressed, but destroy progress
        // ran through these two, so UI clicks still broke blocks.
        bool detourStartDestroy() {
            g_blocked.fetch_add(1, std::memory_order_relaxed);
            g_hitStartDestroy.fetch_add(1, std::memory_order_relaxed);
            return false;
        }

        bool detourContinueDestroy() {
            g_blocked.fetch_add(1, std::memory_order_relaxed);
            g_hitContinueDestroy.fetch_add(1, std::memory_order_relaxed);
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
            // useItemOn / attack / slot14 stay enabled (BlockPlaced
            // source + ServerPlayer capture; they suppress themselves
            // while g_active).
            hook::FuncHook* all[] = {g_startDestroy, g_continueDestroy,
                                     g_swing, g_hotbar, g_slot};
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
            hook::FuncHook** slots[] = {&g_attack, &g_slot14, &g_useItemOn,
                                        &g_startDestroy, &g_continueDestroy,
                                        &g_swing, &g_hotbar, &g_slot};
            hook::FuncHook* all[] = {g_attack, g_slot14, g_useItemOn,
                                     g_startDestroy, g_continueDestroy,
                                     g_swing, g_hotbar, g_slot};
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
        g_useItemOn = addHook("GameMode::useItemOn", "GameMode::useItemOn",
                              reinterpret_cast<void*>(&detourUseItemOn));
        g_startDestroy = addHook("GameMode::startDestroyBlock",
                                 "GameMode::startDestroyBlock",
                                 reinterpret_cast<void*>(&detourStartDestroy));
        g_continueDestroy =
            addHook("GameMode::continueDestroyBlock",
                    "GameMode::continueDestroyBlock",
                    reinterpret_cast<void*>(&detourContinueDestroy));
        g_swing = addHook("Player::swing", "Player::swing",
                          reinterpret_cast<void*>(&detourSwing));
        g_hotbar = addHook("moveHotbarSelection", "moveHotbarSelection",
                           reinterpret_cast<void*>(&detourHotbar));
        g_slot = addHook("setSelectedSlot", "setSelectedSlot",
                         reinterpret_cast<void*>(&detourSlot));
        probeAll();
        if (g_useItemOn) g_useItemOn->enable();
        if (g_attack) g_attack->enable();
        if (g_slot14) g_slot14->enable();
        const int ok = (g_attack ? 1 : 0) + (g_slot14 ? 1 : 0) +
                       (g_useItemOn ? 1 : 0) + (g_startDestroy ? 1 : 0) +
                       (g_continueDestroy ? 1 : 0) + (g_swing ? 1 : 0) +
                       (g_hotbar ? 1 : 0) + (g_slot ? 1 : 0);
        log::info("suppress: {}/8 本のフックを設置しました "
                  "(useItemOn/attack/slot14は常時有効=権威捕捉、他はUI表示中のみ)",
                  ok);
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
            const auto useItemOn =
                g_hitUseItemOn.exchange(0, std::memory_order_relaxed);
            const auto startDestroy =
                g_hitStartDestroy.exchange(0, std::memory_order_relaxed);
            const auto continueDestroy =
                g_hitContinueDestroy.exchange(0, std::memory_order_relaxed);
            const auto swing = g_hitSwing.exchange(0, std::memory_order_relaxed);
            const auto hotbar = g_hitHotbar.exchange(0, std::memory_order_relaxed);
            const auto slot = g_hitSlot.exchange(0, std::memory_order_relaxed);
            g_blocked.store(0, std::memory_order_relaxed);
            log::info("suppress: 入力抑制を無効にしました "
                      "(攻撃 {} / slot14 {} / useItemOn {} / 破壊開始 {} / "
                      "破壊継続 {} / スイング {} / ホットバー {} / slot {})",
                      attack, slot14, useItemOn, startDestroy,
                      continueDestroy, swing, hotbar, slot);
        }
    }

    bool active() { return g_active.load(std::memory_order_relaxed); }

    std::uint64_t takeBlockedCount() {
        return g_blocked.exchange(0, std::memory_order_relaxed);
    }

    void setUseItemOnGate(UseItemOnGate gate) {
        g_useItemOnGate = gate;
    }

    bool useItemOnAvailable() {
        return g_useItemOn && g_useItemOn->installed();
    }

    bool replayUseItemOn(void* gameMode, void* itemStack,
                         const std::int32_t pos[3],
                         std::uint8_t face, const float hitPos[3],
                         std::uint8_t hand, const void* block) {
        if (!useItemOnAvailable() || !gameMode || !itemStack ||
            !pos || !hitPos) {
            return false;
        }
        std::uint8_t out = 0;
        g_useItemOn->callOriginal<std::uint8_t*>(
            gameMode, &out, itemStack, pos, face, hitPos, hand,
            block, static_cast<std::uint8_t>(1));
        return (out & 1) != 0;
    }

    void remove() {
        g_useItemOnGate = nullptr;
        g_active.store(false, std::memory_order_relaxed);
        for (hook::FuncHook** h :
             {&g_attack, &g_slot14, &g_useItemOn, &g_startDestroy,
              &g_continueDestroy, &g_swing, &g_hotbar, &g_slot}) {
            if (!*h) continue;
            (*h)->remove();
            *h = nullptr;
        }
        g_installed = false;
    }

} // namespace mc::suppress
