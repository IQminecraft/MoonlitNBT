//
// Moonlit Client - TickFreeze module (World, prototype)
// See tickfreeze_module.hpp for the mechanism and evidence.
//
#include "tickfreeze_module.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstring>

#include "../../core/heap.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../game_profile.hpp"
#include "../instance.hpp"

namespace mc::modules {
    namespace {

        // void Minecraft::setSimTimePause(Minecraft* rcx, bool edx)
        // bool Minecraft::isSimTimePaused(Minecraft* rcx)
        using SetSimTimePauseFn = void (*)(void* minecraft, bool pause);
        using IsSimTimePausedFn = bool (*)(void* minecraft);

        SetSimTimePauseFn g_setSimTimePause = nullptr;
        IsSimTimePausedFn g_isSimTimePaused = nullptr;

        // Object-chain offsets (1.26.71.01, findings §4-5).
        constexpr std::ptrdiff_t kCiMinecraft   = 0x1e0;  // CI -> Minecraft*
        constexpr std::ptrdiff_t kMcSimTimer    = 0xf8;   // Minecraft -> Timer*
        constexpr std::ptrdiff_t kMcRealTimer   = 0x100;  // Minecraft -> Timer*
        constexpr std::ptrdiff_t kTimerTps      = 0x00;   // float mTicksPerSecond
        constexpr std::ptrdiff_t kTimerStepping = 0x28;   // float mSteppingTick

        // Findings §7 signatures (71版). The pinned RVA is only ever
        // called when the live bytes match these exactly.
        constexpr const char* kSetSimTimePauseSig =
            "56 57 53 48 83 EC 30 0F 29 74 24 20 89 D3 48 89 CE 89 D0 "
            "34 01 F6 D8 0F BE C0 F3 0F 2A C0 48 8B B9 F8 00 00 00 "
            "F3 0F 10 77 0C F3 0F 11 47 28 84 D2 74 19";
        constexpr const char* kIsSimTimePausedSig =
            "48 8B 81 F8 00 00 00 F3 0F 10 40 28 0F 57 C9 0F 2E C1 "
            "0F 93 C0 C3";

        [[nodiscard]] const std::uint8_t* at(const void* base,
                                             std::ptrdiff_t offset) {
            return static_cast<const std::uint8_t*>(base) + offset;
        }

        template <typename T>
        [[nodiscard]] bool readAt(const void* base, std::ptrdiff_t offset,
                                  T& out) {
            return mem::safeRead(at(base, offset), &out, sizeof(out));
        }

        // Minecraft* from the published ClientInstance, or nullptr.
        [[nodiscard]] void* resolveMinecraft() {
            const instance::Snapshot s = instance::snapshot();
            if (s.trust != instance::Trust::full || !s.ci) return nullptr;
            void* minecraft = nullptr;
            if (!readAt(s.ci, kCiMinecraft, minecraft) || !minecraft ||
                mem::inMainModule(minecraft)) {
                return nullptr;
            }
            return minecraft;
        }

        struct Timers {
            void* sim{nullptr};
            void* real{nullptr};
            float simTps{0.0f};
            float realTps{0.0f};
            float stepping{0.0f};  // sim mSteppingTick
        };

        // Reads + sanity-checks the timer chain. This is the guard
        // that keeps a wrong CI+0x1e0 (or a half-torn-down world)
        // from turning into a call through a garbage `this`: both
        // timers must look like 20 TPS Timers and mSteppingTick must
        // be the running value (-1) or a pause/step value (>= 0).
        [[nodiscard]] bool readTimers(void* minecraft, Timers& out) {
            if (!minecraft || !mem::isReadable(minecraft, 0x108))
                return false;
            if (!readAt(minecraft, kMcSimTimer, out.sim) || !out.sim ||
                mem::inMainModule(out.sim) ||
                !mem::isReadable(out.sim, 0x30)) {
                return false;
            }
            if (!readAt(minecraft, kMcRealTimer, out.real) || !out.real ||
                mem::inMainModule(out.real) ||
                !mem::isReadable(out.real, 0x30)) {
                return false;
            }
            if (!readAt(out.sim, kTimerTps, out.simTps) ||
                !readAt(out.real, kTimerTps, out.realTps) ||
                !readAt(out.sim, kTimerStepping, out.stepping)) {
                return false;
            }
            const auto saneTps = [](float v) {
                return std::isfinite(v) && v > 19.0f && v < 21.0f;
            };
            if (!saneTps(out.simTps) || !saneTps(out.realTps))
                return false;
            if (!std::isfinite(out.stepping) ||
                (out.stepping < 0.0f && out.stepping != -1.0f)) {
                return false;
            }
            return true;
        }

        [[nodiscard]] bool verifyOne(const char* name,
                                     std::uintptr_t fileVa,
                                     const char* signature) {
            void* target = game::va(fileVa);
            const auto pattern = mem::Pattern::parse(signature);
            if (!target || !pattern ||
                !mem::isReadable(target, pattern->size()) ||
                !pattern->matchesAt(
                    static_cast<const std::uint8_t*>(target))) {
                log::error("TickFreeze: {} ({:p}) のバイト列がシグネチャと"
                           "一致しないため呼びません",
                           name, target);
                return false;
            }
            return true;
        }

    } // namespace

    TickFreeze::TickFreeze()
        : IModule("TickFreeze", Category::World,
                  "シミュレーションtickを停止します (公式ポーズ経路 "
                  "setSimTimePause)。ONでfreeze、OFFで再開。設定の"
                  "Stepでfreeze中に1tickだけ進めます。ポーズメニューを"
                  "閉じると解除されるため監視して再適用します。"
                  "1.26.71.01のみ対応 (プロトタイプ)。") {
        setRequiresWorld(true);
        // Never restore ON from MoonlitConfig.txt: a freeze armed
        // before a world exists (or left over from a previous
        // session) would be a surprise. Default OFF every start.
        setPersistEnabled(false);
        addAction("Step",
                  [this] {
                      if (!enabled()) {
                          log::info("TickFreeze: StepはモジュールOFFの"
                                    "ため無視しました");
                          return;
                      }
                      pendingSteps_.fetch_add(1,
                                              std::memory_order_relaxed);
                  },
                  "freeze中に1tickだけ進めます (freeze中のみ有効)")
            .requiresWorld = true;
    }

    TickFreeze::~TickFreeze() {
        // Eject / shutdown destroys modules without an OFF toggle
        // (ModuleMgr::clear), so the destructor is the last resume
        // path. Log is still up here (modules shut down first).
        resume("eject/モジュール破棄");
    }

    bool TickFreeze::verifyFunctions() {
        if (verified_) return true;
        const auto& profile = game::profile();
        if (!profile.setSimTimePause || !profile.isSimTimePaused) {
            log::warn("TickFreeze: このビルド ({}) では未対応です "
                      "(1.26.71.01 のみ)",
                      profile.id);
            return false;
        }
        if (!verifyOne("setSimTimePause", profile.setSimTimePause,
                       kSetSimTimePauseSig) ||
            !verifyOne("isSimTimePaused", profile.isSimTimePaused,
                       kIsSimTimePausedSig)) {
            return false;
        }
        g_setSimTimePause = reinterpret_cast<SetSimTimePauseFn>(
            game::va(profile.setSimTimePause));
        g_isSimTimePaused = reinterpret_cast<IsSimTimePausedFn>(
            game::va(profile.isSimTimePaused));
        verified_ = true;
        log::info("TickFreeze: setSimTimePause={:p} "
                  "isSimTimePaused={:p} バイト検証OK",
                  reinterpret_cast<void*>(g_setSimTimePause),
                  reinterpret_cast<void*>(g_isSimTimePaused));
        return true;
    }

    void TickFreeze::onEnable() {
        pendingSteps_.store(0, std::memory_order_relaxed);
        permanentFailure_ = false;
        waitingLogged_ = false;
        if (!verifyFunctions()) {
            permanentFailure_ = true;
            log::warn("TickFreeze: 使えないため自動でOFFにします");
            setEnabled(false);
            return;
        }
        // The freeze itself is applied from onTick (scene thread,
        // world loaded), so enabling from the menu settings window
        // arms it for world entry instead of pausing the menu.
        log::info("TickFreeze: ON (ワールド内でfreezeを適用します)");
    }

    void TickFreeze::onDisable() {
        pendingSteps_.store(0, std::memory_order_relaxed);
        resume("モジュールOFF");
    }

    bool TickFreeze::applyFreeze() {
        void* minecraft = resolveMinecraft();
        Timers timers;
        if (!readTimers(minecraft, timers)) {
            // Distinguish "no world yet" (retry) from a chain that
            // resolves but fails sanity (wrong offset / torn-down
            // object: do not keep poking it every frame).
            if (minecraft) {
                log::error("TickFreeze: Minecraft={:p} のタイマ検証に"
                           "失敗しました (CI+0x1e0 / +0xf8 / +0x100 の"
                           "想定が違う可能性)。freezeせず自動OFFします",
                           minecraft);
                permanentFailure_ = true;
            } else if (!waitingLogged_) {
                waitingLogged_ = true;
                log::info("TickFreeze: ClientInstance未捕捉のため"
                          "ワールド入場を待っています");
            }
            return false;
        }
        log::info("TickFreeze: freeze適用 Minecraft={:p} "
                  "simTimer={:p} (tps={:.1f} mSteppingTick={:.3f}) "
                  "realTimer={:p} (tps={:.1f}) isSimTimePaused={}",
                  minecraft, timers.sim, timers.simTps, timers.stepping,
                  timers.real, timers.realTps,
                  g_isSimTimePaused(minecraft));
        g_setSimTimePause(minecraft, true);
        Timers after;
        const bool ok = readTimers(minecraft, after);
        log::info("TickFreeze: freeze後 mSteppingTick={:.3f} "
                  "isSimTimePaused={}",
                  ok ? after.stepping : -999.0f,
                  g_isSimTimePaused(minecraft));
        frozen_ = true;
        frozenMinecraft_ = minecraft;
        frozenSimTimer_ = timers.sim;
        frozenPlayer_ = instance::localPlayer();
        playerMismatchTicks_ = 0;
        stepCount_ = 0;
        reapplyCount_ = 0;
        reapplyInWindow_ = 0;
        stepAwaiting_ = false;
        return true;
    }

    void TickFreeze::resume(const char* reason) {
        if (!frozen_) return;
        frozen_ = false;
        stepAwaiting_ = false;
        void* minecraft = frozenMinecraft_;
        frozenMinecraft_ = nullptr;
        frozenSimTimer_ = nullptr;
        frozenPlayer_ = nullptr;
        if (!g_setSimTimePause || !minecraft) {
            log::warn("TickFreeze: resume ({}) できません "
                      "(関数/Minecraft不明)", reason);
            return;
        }
        // Prefer the live chain: if the published CI still points
        // at the same Minecraft, it is certainly alive. Otherwise
        // (menu after exit, eject) fall back to the stored pointer
        // only while its timers still pass sanity -- a destroyed
        // world's Minecraft must not be called through.
        void* current = resolveMinecraft();
        Timers timers;
        if (current != minecraft && !readTimers(minecraft, timers)) {
            log::warn("TickFreeze: resume ({}) を見送りました "
                      "(Minecraft={:p} は既に破棄された可能性、"
                      "状態のみ解除)", reason, minecraft);
            return;
        }
        const bool haveTimers = readTimers(minecraft, timers);
        log::info("TickFreeze: resume ({}) Minecraft={:p} "
                  "simTimer={:p} mSteppingTick={:.3f} -> "
                  "setSimTimePause(false) (step {}回, 再適用 {}回)",
                  reason, minecraft, haveTimers ? timers.sim : nullptr,
                  haveTimers ? timers.stepping : -999.0f, stepCount_,
                  reapplyCount_);
        g_setSimTimePause(minecraft, false);
        Timers after;
        if (readTimers(minecraft, after)) {
            log::info("TickFreeze: resume後 mSteppingTick={:.3f} "
                      "isSimTimePaused={}",
                      after.stepping,
                      g_isSimTimePaused ? g_isSimTimePaused(minecraft)
                                         : false);
        }
    }

    void TickFreeze::onTick() {
        if (!enabled()) return;

        if (!frozen_) {
            if (permanentFailure_) return;
            // Only freeze with a live LocalPlayer: enabling during
            // world load (or on the menu) waits for entry instead
            // of pausing a half-built world.
            if (!instance::localPlayer()) {
                if (!waitingLogged_) {
                    waitingLogged_ = true;
                    log::info("TickFreeze: LocalPlayer未出現のため"
                              "ワールド入場を待っています");
                }
                return;
            }
            waitingLogged_ = false;
            if (!applyFreeze() && permanentFailure_) {
                log::warn("TickFreeze: 自動でOFFにします");
                setEnabled(false);
            }
            return;  // Step (if queued) runs from the next tick
        }

        // ---- frozen: world-switch detection. onTick does not run
        // on the main menu, so an exit is noticed on re-entry as a
        // different LocalPlayer. Debounced: respawn / dimension
        // change may swap or drop the player briefly.
        void* player = instance::localPlayer();
        if (player && frozenPlayer_ && player != frozenPlayer_) {
            if (++playerMismatchTicks_ > 90) {
                log::warn("TickFreeze: LocalPlayerが変わりました "
                          "({:p} -> {:p})。ワールド切替とみなし"
                          "resumeして自動OFFします",
                          frozenPlayer_, player);
                resume("ワールド切替検知");
                setEnabled(false);
                return;
            }
        } else {
            playerMismatchTicks_ = 0;
            if (player && !frozenPlayer_) frozenPlayer_ = player;
        }

        Timers timers;
        if (!readTimers(frozenMinecraft_, timers) ||
            timers.sim != frozenSimTimer_) {
            log::error("TickFreeze: freeze中にタイマ検証に失敗しました "
                       "(Minecraft={:p})。状態のみ解除して自動OFFします",
                       frozenMinecraft_);
            frozen_ = false;
            frozenMinecraft_ = nullptr;
            frozenSimTimer_ = nullptr;
            frozenPlayer_ = nullptr;
            setEnabled(false);
            return;
        }

        // Step completion: advanceTime consumed the 1.0 and put
        // mSteppingTick back to 0.0 (auto-refreeze).
        if (stepAwaiting_ && timers.stepping == 0.0f) {
            stepAwaiting_ = false;
            log::info("TickFreeze: step完了 ({}回目) "
                      "mSteppingTick=0.000 に戻りました",
                      stepCount_);
        }

        // ---- pause-menu conflict monitor: closing the official
        // pause menu calls setSimTimePause(false) behind our back.
        if (!g_isSimTimePaused(frozenMinecraft_) ||
            timers.stepping < 0.0f) {
            const std::uint64_t now = GetTickCount64();
            if (now - reapplyWindowStartMs_ > 2000) {
                reapplyWindowStartMs_ = now;
                reapplyInWindow_ = 0;
            }
            if (++reapplyInWindow_ > 20) {
                log::error("TickFreeze: 外部から解除され続けています "
                           "(2秒で{}回)。競合を避けるためresumeして"
                           "自動OFFします",
                           reapplyInWindow_);
                resume("外部解除の競合");
                setEnabled(false);
                return;
            }
            ++reapplyCount_;
            log::warn("TickFreeze: 外部で解除されていました "
                      "(ポーズメニュー閉じ等、mSteppingTick={:.3f})。"
                      "再適用します ({}回目)",
                      timers.stepping, reapplyCount_);
            g_setSimTimePause(frozenMinecraft_, true);
            Timers after;
            if (readTimers(frozenMinecraft_, after)) {
                log::info("TickFreeze: 再適用後 mSteppingTick={:.3f} "
                          "isSimTimePaused={}",
                          after.stepping,
                          g_isSimTimePaused(frozenMinecraft_));
                timers = after;
            }
            return;  // Step runs from the next tick
        }

        // ---- Step: one queued click per tick. Writing 1.0f makes
        // the next advanceTime run exactly one sim tick.
        if (pendingSteps_.load(std::memory_order_relaxed) > 0 &&
            timers.stepping == 0.0f) {
            const float one = 1.0f;
            void* dst = const_cast<std::uint8_t*>(
                            at(timers.sim, kTimerStepping));
            if (!mem::safeWrite(dst, &one, sizeof(one))) {
                log::error("TickFreeze: mSteppingTickへの書き込みに"
                           "失敗しました (simTimer={:p})",
                           timers.sim);
                pendingSteps_.store(0, std::memory_order_relaxed);
                return;
            }
            pendingSteps_.fetch_sub(1, std::memory_order_relaxed);
            ++stepCount_;
            stepAwaiting_ = true;
            float after = 0.0f;
            (void)readAt(timers.sim, kTimerStepping, after);
            log::info("TickFreeze: step書き込み ({}回目) "
                      "simTimer={:p} mSteppingTick {:.3f} -> {:.3f}",
                      stepCount_, timers.sim, timers.stepping, after);
        }
    }

} // namespace mc::modules
