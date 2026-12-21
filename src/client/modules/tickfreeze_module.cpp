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

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>

#include "../../core/funchook.hpp"
#include "../../core/heap.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../game_profile.hpp"
#include "../instance.hpp"

namespace mc::modules {
    namespace {

        // void Minecraft::setSimTimePause(Minecraft* rcx, bool edx)
        // bool Minecraft::isSimTimePaused(Minecraft* rcx)
        // bool Minecraft::update(Minecraft* rcx)  (al stored by CI)
        using SetSimTimePauseFn = void (*)(void* minecraft, bool pause);
        using IsSimTimePausedFn = bool (*)(void* minecraft);
        using MinecraftUpdateFn = bool (*)(void* minecraft);

        SetSimTimePauseFn g_setSimTimePause = nullptr;
        IsSimTimePausedFn g_isSimTimePaused = nullptr;
        hook::FuncHook g_updateHook;

        // Shared with the Minecraft::update detour, which runs on
        // the client thread (client instance) and the MC_SERVER
        // thread (server instance). All freeze/step/resume writes
        // happen in the detour on the server thread; the module
        // only flips these request flags.
        std::atomic<void*> g_clientMinecraft{nullptr};
        std::atomic<void*> g_serverMinecraft{nullptr};
        std::atomic<void*> g_frozenServer{nullptr};
        std::atomic<bool> g_freezeWanted{false};
        std::atomic<bool> g_serverFrozen{false};
        std::atomic<int> g_pendingSteps{0};
        std::atomic<int> g_stepCount{0};
        std::atomic<bool> g_stepAwaiting{false};

        // Object-chain offsets (1.26.71.01, findings).
        constexpr std::ptrdiff_t kCiMinecraft   = 0x1e0;  // CI -> Minecraft*
        constexpr std::ptrdiff_t kMcSimTimer    = 0xf8;   // Minecraft -> Timer*
        constexpr std::ptrdiff_t kMcRealTimer   = 0x100;  // Minecraft -> Timer*
        constexpr std::ptrdiff_t kTimerTps      = 0x00;   // float mTicksPerSecond
        constexpr std::ptrdiff_t kTimerStepping = 0x28;   // float mSteppingTick

        // Findings signatures (71版). Pinned RVAs are only ever
        // called/hooked when the live bytes match these exactly.
        constexpr const char* kSetSimTimePauseSig =
            "56 57 53 48 83 EC 30 0F 29 74 24 20 89 D3 48 89 CE 89 D0 "
            "34 01 F6 D8 0F BE C0 F3 0F 2A C0 48 8B B9 F8 00 00 00 "
            "F3 0F 10 77 0C F3 0F 11 47 28 84 D2 74 19";
        constexpr const char* kIsSimTimePausedSig =
            "48 8B 81 F8 00 00 00 F3 0F 10 40 28 0F 57 C9 0F 2E C1 "
            "0F 93 C0 C3";
        constexpr const char* kMinecraftUpdateSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 48 01 00 00 "
            "48 8D AC 24 80 00 00 00 0F 29 BD B0 00 00 00 "
            "66 0F 29 B5 A0 00 00 00";

        [[nodiscard]] const std::uint8_t* at(const void* base,
                                             std::ptrdiff_t offset) {
            return static_cast<const std::uint8_t*>(base) + offset;
        }

        template <typename T>
        [[nodiscard]] bool readAt(const void* base, std::ptrdiff_t offset,
                                  T& out) {
            return mem::safeRead(at(base, offset), &out, sizeof(out));
        }

        // Client Minecraft* from the published ClientInstance.
        [[nodiscard]] void* resolveClientMinecraft() {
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
        // that keeps a wrong instance (or a half-torn-down world)
        // from turning into a call through a garbage `this`: both
        // timers must look like 20 TPS Timers and mSteppingTick
        // must be the running value (-1) or a pause/step value.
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
                           "一致しないため使いません",
                           name, target);
                return false;
            }
            return true;
        }

        // Minecraft::update detour. Client instance: pass through
        // (the player must keep moving). Any other instance with a
        // sane timer chain is the integrated server's Minecraft:
        // capture it and apply freeze/step/resume here, on the
        // server thread, before the original update runs.
        bool detourMinecraftUpdate(void* minecraft) {
            void* client =
                g_clientMinecraft.load(std::memory_order_relaxed);
            if (minecraft && client && minecraft != client &&
                g_setSimTimePause) {
                if (minecraft != g_serverMinecraft.load(
                                     std::memory_order_relaxed)) {
                    Timers timers;
                    if (readTimers(minecraft, timers)) {
                        g_serverMinecraft.store(
                            minecraft, std::memory_order_relaxed);
                        log::info("TickFreeze: サーバ側Minecraftを捕捉 "
                                  "Minecraft={:p} simTimer={:p} "
                                  "(tps={:.1f} mSteppingTick={:.3f})",
                                  minecraft, timers.sim, timers.simTps,
                                  timers.stepping);
                    }
                }
                if (minecraft == g_serverMinecraft.load(
                                     std::memory_order_relaxed)) {
                    const bool wanted =
                        g_freezeWanted.load(std::memory_order_relaxed);
                    const bool frozen =
                        g_serverFrozen.load(std::memory_order_relaxed);
                    void* frozenServer =
                        g_frozenServer.load(std::memory_order_relaxed);
                    if (wanted && (!frozen || frozenServer != minecraft)) {
                        // Fresh freeze, or the world (server
                        // instance) changed under a live freeze:
                        // freeze the instance that exists now.
                        Timers timers;
                        if (readTimers(minecraft, timers)) {
                            g_setSimTimePause(minecraft, true);
                            Timers after;
                            const bool ok = readTimers(minecraft, after);
                            g_frozenServer.store(
                                minecraft, std::memory_order_relaxed);
                            g_serverFrozen.store(
                                true, std::memory_order_relaxed);
                            g_stepCount.store(0,
                                              std::memory_order_relaxed);
                            log::info("TickFreeze: サーバfreeze適用 "
                                      "Minecraft={:p} simTimer={:p} "
                                      "mSteppingTick={:.3f} "
                                      "isSimTimePaused={}",
                                      minecraft, timers.sim,
                                      ok ? after.stepping : -999.0f,
                                      g_isSimTimePaused
                                          ? g_isSimTimePaused(minecraft)
                                          : false);
                        }
                    } else if (!wanted && frozen) {
                        if (frozenServer == minecraft) {
                            g_setSimTimePause(minecraft, false);
                            Timers after;
                            const bool ok = readTimers(minecraft, after);
                            log::info("TickFreeze: サーバresume "
                                      "Minecraft={:p} "
                                      "mSteppingTick={:.3f} (step {}回)",
                                      minecraft,
                                      ok ? after.stepping : -999.0f,
                                      g_stepCount.load(
                                          std::memory_order_relaxed));
                        } else {
                            // The frozen instance is gone (world
                            // exited while frozen); nothing to
                            // resume, just drop the stale state.
                            log::warn("TickFreeze: freeze中のサーバ"
                                      "Minecraft={:p} は既に無いため"
                                      "状態のみ解除します",
                                      frozenServer);
                        }
                        g_serverFrozen.store(false,
                                             std::memory_order_relaxed);
                        g_frozenServer.store(nullptr,
                                             std::memory_order_relaxed);
                        g_pendingSteps.store(0,
                                             std::memory_order_relaxed);
                        g_stepAwaiting.store(false,
                                             std::memory_order_relaxed);
                    } else if (wanted && frozen &&
                               frozenServer == minecraft) {
                        Timers timers;
                        if (readTimers(minecraft, timers)) {
                            if (g_stepAwaiting.load(
                                    std::memory_order_relaxed) &&
                                timers.stepping == 0.0f) {
                                g_stepAwaiting.store(
                                    false, std::memory_order_relaxed);
                                log::info("TickFreeze: step完了 ({}回目) "
                                          "mSteppingTick=0.000 に"
                                          "戻りました",
                                          g_stepCount.load(
                                              std::memory_order_relaxed));
                            }
                            // One queued Step per server update.
                            // advanceTime already ran for this
                            // frame, so the 1.0f lands on the
                            // next frame's single tick.
                            if (g_pendingSteps.load(
                                    std::memory_order_relaxed) > 0 &&
                                timers.stepping == 0.0f) {
                                const float one = 1.0f;
                                void* dst = const_cast<std::uint8_t*>(
                                    at(timers.sim, kTimerStepping));
                                if (mem::safeWrite(dst, &one,
                                                   sizeof(one))) {
                                    g_pendingSteps.fetch_sub(
                                        1, std::memory_order_relaxed);
                                    const int n =
                                        g_stepCount.fetch_add(
                                            1,
                                            std::memory_order_relaxed) +
                                        1;
                                    g_stepAwaiting.store(
                                        true,
                                        std::memory_order_relaxed);
                                    log::info("TickFreeze: step書き込み "
                                              "({}回目) simTimer={:p} "
                                              "mSteppingTick 0.000 -> "
                                              "1.000",
                                              n, timers.sim);
                                } else {
                                    log::error("TickFreeze: "
                                               "mSteppingTickへの"
                                               "書き込みに失敗しました "
                                               "(simTimer={:p})",
                                               timers.sim);
                                    g_pendingSteps.store(
                                        0, std::memory_order_relaxed);
                                }
                            }
                        }
                    }
                }
            }
            return g_updateHook.callOriginal<bool>(minecraft);
        }

    } // namespace

    TickFreeze::TickFreeze()
        : IModule("TickFreeze", Category::World,
                  "統合サーバのシミュレーションtickを停止します "
                  "(クライアントは止めないのでプレイヤーは動けます)。"
                  "ONでfreeze、OFFで再開。設定のStepでfreeze中に"
                  "1tickだけ進めます。ブロック更新・モブ・レッド"
                  "ストーンが止まります。リモートマルチでは使え"
                  "ません。1.26.71.01のみ対応 (プロトタイプ)。") {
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
                      g_pendingSteps.fetch_add(
                          1, std::memory_order_relaxed);
                  },
                  "freeze中にサーバを1tickだけ進めます (freeze中のみ有効)")
            .requiresWorld = true;
    }

    TickFreeze::~TickFreeze() {
        // Eject / shutdown destroys modules before hooks are
        // removed, so the detour is still live here: request
        // resume and wait briefly for the server thread to apply
        // it, so eject never leaves a frozen world behind.
        resumeAndWait("eject/モジュール破棄", 500);
    }

    void TickFreeze::resumeAndWait(const char* reason, int waitMs) {
        g_pendingSteps.store(0, std::memory_order_relaxed);
        const bool wasWanted =
            g_freezeWanted.exchange(false, std::memory_order_relaxed);
        freezeRequested_ = false;
        if (!g_serverFrozen.load(std::memory_order_relaxed)) {
            if (wasWanted)
                log::info("TickFreeze: resume要求 ({}) "
                          "(サーバ未freeze)",
                          reason);
            return;
        }
        log::info("TickFreeze: resume要求 ({}) サーバスレッドの"
                  "適用を待ちます",
                  reason);
        const std::uint64_t deadline = GetTickCount64() + waitMs;
        while (g_serverFrozen.load(std::memory_order_relaxed) &&
               GetTickCount64() < deadline) {
            Sleep(5);
        }
        if (g_serverFrozen.load(std::memory_order_relaxed)) {
            log::warn("TickFreeze: resume ({}) が{}ms以内に適用"
                      "されませんでした (サーバ停止中?)",
                      reason, waitMs);
        }
    }

    bool TickFreeze::verifyAndInstall() {
        if (verified_) return true;
        const auto& profile = game::profile();
        if (!profile.setSimTimePause || !profile.isSimTimePaused ||
            !profile.minecraftUpdate) {
            log::warn("TickFreeze: このビルド ({}) では未対応です "
                      "(1.26.71.01 のみ)",
                      profile.id);
            return false;
        }
        if (!verifyOne("setSimTimePause", profile.setSimTimePause,
                       kSetSimTimePauseSig) ||
            !verifyOne("isSimTimePaused", profile.isSimTimePaused,
                       kIsSimTimePausedSig) ||
            !verifyOne("Minecraft::update", profile.minecraftUpdate,
                       kMinecraftUpdateSig)) {
            return false;
        }
        g_setSimTimePause = reinterpret_cast<SetSimTimePauseFn>(
            game::va(profile.setSimTimePause));
        g_isSimTimePaused = reinterpret_cast<IsSimTimePausedFn>(
            game::va(profile.isSimTimePaused));
        if (!g_updateHook.installed()) {
            void* target = game::va(profile.minecraftUpdate);
            if (!hook::initialize() ||
                !g_updateHook.install("Minecraft::update", target,
                                      reinterpret_cast<void*>(
                                          &detourMinecraftUpdate)) ||
                !g_updateHook.enable()) {
                log::error("TickFreeze: Minecraft::updateフックを"
                           "設置できません ({})",
                           g_updateHook.lastError());
                return false;
            }
        }
        verified_ = true;
        log::info("TickFreeze: setSimTimePause={:p} "
                  "isSimTimePaused={:p} Minecraft::updateフック設置OK",
                  reinterpret_cast<void*>(g_setSimTimePause),
                  reinterpret_cast<void*>(g_isSimTimePaused));
        return true;
    }

    void TickFreeze::onEnable() {
        g_pendingSteps.store(0, std::memory_order_relaxed);
        permanentFailure_ = false;
        freezeRequested_ = false;
        waitingLogged_ = false;
        frozenPlayer_ = nullptr;
        playerMismatchTicks_ = 0;
        if (!verifyAndInstall()) {
            permanentFailure_ = true;
            log::warn("TickFreeze: 使えないため自動でOFFにします");
            setEnabled(false);
            return;
        }
        // The freeze itself is requested from onTick (world
        // loaded, client instance published) and applied by the
        // detour on the server thread.
        log::info("TickFreeze: ON (ワールド内でサーバfreezeを"
                  "適用します。クライアントは止めません)");
    }

    void TickFreeze::onDisable() {
        // No wait here: the hook stays installed, so the detour
        // applies the resume on the next server update.
        g_pendingSteps.store(0, std::memory_order_relaxed);
        g_freezeWanted.store(false, std::memory_order_relaxed);
        freezeRequested_ = false;
        log::info("TickFreeze: OFF (サーバresumeを要求しました)");
    }

    void TickFreeze::onTick() {
        if (!enabled() || permanentFailure_) return;

        // Publish the client instance so the detour can tell it
        // apart from the server's. Never freeze before this is
        // known: an unidentified instance must not be paused.
        if (void* client = resolveClientMinecraft()) {
            g_clientMinecraft.store(client, std::memory_order_relaxed);
        }

        void* player = instance::localPlayer();
        if (!freezeRequested_) {
            if (!player ||
                !g_clientMinecraft.load(std::memory_order_relaxed)) {
                if (!waitingLogged_) {
                    waitingLogged_ = true;
                    log::info("TickFreeze: ワールド入場を待っています");
                }
                return;
            }
            waitingLogged_ = false;
            frozenPlayer_ = player;
            playerMismatchTicks_ = 0;
            freezeStartMs_ = GetTickCount64();
            freezeRequested_ = true;
            g_freezeWanted.store(true, std::memory_order_relaxed);
            log::info("TickFreeze: サーバfreezeを要求しました "
                      "(捕捉・適用はサーバスレッド側)");
            return;
        }

        // ---- world-switch detection. onTick does not run on the
        // main menu, so an exit is noticed on re-entry as a
        // different LocalPlayer. Debounced: respawn / dimension
        // change may swap or drop the player briefly.
        if (player && frozenPlayer_ && player != frozenPlayer_) {
            if (++playerMismatchTicks_ > 90) {
                log::warn("TickFreeze: LocalPlayerが変わりました "
                          "({:p} -> {:p})。ワールド切替とみなし"
                          "resumeして自動OFFします",
                          frozenPlayer_, player);
                resumeAndWait("ワールド切替検知", 200);
                setEnabled(false);
                return;
            }
        } else {
            playerMismatchTicks_ = 0;
            if (player && !frozenPlayer_) frozenPlayer_ = player;
        }

        // ---- capture timeout: no server instance in this
        // process means a remote multiplayer server, where the
        // authoritative tick cannot be frozen from here.
        if (!g_serverFrozen.load(std::memory_order_relaxed) &&
            !g_serverMinecraft.load(std::memory_order_relaxed) &&
            GetTickCount64() - freezeStartMs_ > 5000) {
            log::error("TickFreeze: サーバ側Minecraftを捕捉でき"
                       "ませんでした (リモートマルチ?)。自動で"
                       "OFFにします");
            g_freezeWanted.store(false, std::memory_order_relaxed);
            freezeRequested_ = false;
            setEnabled(false);
        }
    }

} // namespace mc::modules
