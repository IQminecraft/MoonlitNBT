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

#include <array>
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

        // bool Minecraft::update(Minecraft* rcx)  (al stored by CI)
        // void Level::subtick(Level* rcx)
        // bool BlockTickingQueue::process(queue, dimension,
        //      const int64* tickOrThreshold, int maxCount,
        //      bool flag) -- false when nothing was processed,
        //      which is also the empty-queue result, so the
        //      detour returns false while frozen and the
        //      entries stay queued.
        // The remaining gated processors are all void with
        // pointer/integer args; the detours only need to skip
        // or forward them unchanged.
        using MinecraftUpdateFn = bool (*)(void* minecraft);
        using Void1Fn = void (*)(void* a);
        using Void2Fn = void (*)(void* a, void* b);
        using Void3Fn = void (*)(void* a, void* b, void* c);
        using CircuitTickFn = void (*)(void* circuit,
                                       std::int64_t nowNs);
        using BlockTickQueueFn = bool (*)(void* queue,
                                          void* dimension,
                                          const void* tickPtr,
                                          int maxCount, bool flag);

        hook::FuncHook g_updateHook;
        hook::FuncHook g_subtickHook;
        hook::FuncHook g_blockTickQueueHook;
        hook::FuncHook g_neighborQueueHook;
        hook::FuncHook g_blockEntityTickHook;
        hook::FuncHook g_namedTickQueueHook;
        hook::FuncHook g_circuitTickHook;
        hook::FuncHook g_commandBlockHook;
        hook::FuncHook g_fallingBlockHook;

        // Shared with the detours, which run on the client
        // thread, the MC_SERVER thread and ECS job threads.
        // The gate is the whole mechanism: while it is on (and
        // no Step is open) the update processors are skipped;
        // everything else in the sim keeps running.
        std::atomic<void*> g_clientMinecraft{nullptr};
        std::atomic<void*> g_serverMinecraft{nullptr};
        std::atomic<void*> g_frozenServer{nullptr};
        std::atomic<void*> g_serverLevelVtable{nullptr};
        std::atomic<bool> g_freezeWanted{false};
        std::atomic<bool> g_serverFrozen{false};
        std::atomic<bool> g_updatesFrozen{false};
        std::atomic<bool> g_stepOpen{false};
        std::atomic<int> g_pendingSteps{0};
        std::atomic<int> g_stepCount{0};

        [[nodiscard]] bool suppressUpdates() {
            return g_updatesFrozen.load(std::memory_order_relaxed) &&
                   !g_stepOpen.load(std::memory_order_relaxed);
        }

        // Object-chain offsets (1.26.71.01, findings).
        constexpr std::ptrdiff_t kCiMinecraft   = 0x1e0;  // CI -> Minecraft*
        constexpr std::ptrdiff_t kMcSimTimer    = 0xf8;   // Minecraft -> Timer*
        constexpr std::ptrdiff_t kMcRealTimer   = 0x100;  // Minecraft -> Timer*
        constexpr std::ptrdiff_t kTimerTps      = 0x00;   // float mTicksPerSecond
        constexpr std::ptrdiff_t kTimerStepping = 0x28;   // float mSteppingTick

        // Findings signatures (71版, findings-tick-freeze-
        // block-update.md). Pinned RVAs are only ever hooked
        // when the live bytes match these exactly.
        constexpr const char* kMinecraftUpdateSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 48 01 00 00 "
            "48 8D AC 24 80 00 00 00 0F 29 BD B0 00 00 00 "
            "66 0F 29 B5 A0 00 00 00";
        constexpr const char* kLevelSubtickSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC D8 02 00 00 "
            "48 8D AC 24 80 00 00 00 0F 29 BD 40 02 00 00";
        constexpr const char* kBlockTickQueueSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC D8 00 00 00 "
            "48 8D AC 24 80 00 00 00 48 C7 45 50 FE FF FF FF 4C 89 C3";
        constexpr const char* kNeighborQueueSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 83 EC 78 "
            "48 8D 6C 24 70 48 C7 45 00 FE FF FF FF 48 89 D7 48 89 CB";
        constexpr const char* kBlockEntityTickSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 83 EC 78 "
            "48 8D 6C 24 70 48 C7 45 00 FE FF FF FF 49 89 D5 48 89 CE";
        constexpr const char* kNamedTickQueueSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 98 01 00 00 "
            "48 8D AC 24 80 00 00 00 0F 29 B5 00 01 00 00";
        constexpr const char* kCircuitTickSig =
            "55 41 57 41 56 56 57 53 48 81 EC 88 00 00 00 "
            "48 8D AC 24 80 00 00 00 48 C7 45 00 FE FF FF FF 4C 8B 71 68";
        constexpr const char* kCommandBlockSig =
            "55 41 56 56 57 53 48 81 EC 90 00 00 00 "
            "48 8D AC 24 80 00 00 00 48 C7 45 08 FE FF FF FF "
            "48 89 D7 48 89 55 B0";
        constexpr const char* kFallingBlockSig =
            "55 56 57 53 48 81 EC 88 00 00 00 "
            "48 8D AC 24 80 00 00 00 48 C7 45 00 FE FF FF FF "
            "48 89 CE 80 79 48 00 75 08";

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
        // from being captured as the integrated server: both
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

        // ---- gated update processors. Skipping them defers
        // the work: pending / neighbor / named entries stay in
        // their chunk queues and process on step/resume.
        bool detourBlockTickQueue(void* queue, void* dimension,
                                  const void* tickPtr, int maxCount,
                                  bool flag) {
            if (suppressUpdates()) return false;
            return g_blockTickQueueHook.callOriginal<bool>(
                queue, dimension, tickPtr, maxCount, flag);
        }

        void detourNeighborQueue(void* queue, void* dimension) {
            if (suppressUpdates()) return;
            g_neighborQueueHook.callOriginal<void>(queue, dimension);
        }

        void detourBlockEntityTick(void* chunk, void* dimension) {
            if (suppressUpdates()) return;
            g_blockEntityTickHook.callOriginal<void>(chunk, dimension);
        }

        void detourNamedTickQueue(void* queue, void* dimension,
                                  void* tickPtr) {
            if (suppressUpdates()) return;
            g_namedTickQueueHook.callOriginal<void>(queue, dimension,
                                                    tickPtr);
        }

        void detourCircuitTick(void* circuit, std::int64_t nowNs) {
            if (suppressUpdates()) return;
            g_circuitTickHook.callOriginal<void>(circuit, nowNs);
        }

        void detourCommandBlock(void* descriptor, void* context) {
            if (suppressUpdates()) return;
            g_commandBlockHook.callOriginal<void>(descriptor, context);
        }

        void detourFallingBlock(void* descriptor, void* context) {
            if (suppressUpdates()) return;
            g_fallingBlockHook.callOriginal<void>(descriptor, context);
        }

        // Level::subtick detour: Step opens the gate for exactly
        // one SERVER subtick. The client Level has a different
        // vtable, so client subticks never consume a Step.
        void detourLevelSubtick(void* level) {
            void* vtable = nullptr;
            if (level &&
                g_updatesFrozen.load(std::memory_order_relaxed) &&
                g_pendingSteps.load(std::memory_order_relaxed) > 0 &&
                !g_stepOpen.load(std::memory_order_relaxed) &&
                readAt(level, 0, vtable) &&
                vtable == g_serverLevelVtable.load(
                              std::memory_order_relaxed)) {
                g_stepOpen.store(true, std::memory_order_relaxed);
                g_subtickHook.callOriginal<void>(level);
                g_stepOpen.store(false, std::memory_order_relaxed);
                g_pendingSteps.fetch_sub(1, std::memory_order_relaxed);
                const int n =
                    g_stepCount.fetch_add(1, std::memory_order_relaxed) +
                    1;
                log::info("TickFreeze: step完了 ({}回目) サーバsubtick "
                          "1回分だけブロック更新を通しました",
                          n);
                return;
            }
            g_subtickHook.callOriginal<void>(level);
        }

        // Minecraft::update detour. Client instance: pass through.
        // Any other instance with a sane timer chain is the
        // integrated server's Minecraft: capture it, and only
        // then turn the update gate on. The sim itself is never
        // paused, so player operations keep being applied and
        // saved while frozen.
        bool detourMinecraftUpdate(void* minecraft) {
            void* client =
                g_clientMinecraft.load(std::memory_order_relaxed);
            if (minecraft && client && minecraft != client) {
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
                        // gate the instance that exists now.
                        g_frozenServer.store(
                            minecraft, std::memory_order_relaxed);
                        g_serverFrozen.store(
                            true, std::memory_order_relaxed);
                        g_stepCount.store(0,
                                          std::memory_order_relaxed);
                        g_updatesFrozen.store(
                            true, std::memory_order_relaxed);
                        log::info("TickFreeze: ブロック更新freeze適用 "
                                  "Minecraft={:p} (simは止めません。"
                                  "設置/破壊は適用・保存されます)",
                                  minecraft);
                    } else if (!wanted && frozen) {
                        g_updatesFrozen.store(
                            false, std::memory_order_relaxed);
                        g_stepOpen.store(false,
                                         std::memory_order_relaxed);
                        g_serverFrozen.store(
                            false, std::memory_order_relaxed);
                        g_frozenServer.store(
                            nullptr, std::memory_order_relaxed);
                        g_pendingSteps.store(
                            0, std::memory_order_relaxed);
                        log::info("TickFreeze: ブロック更新resume "
                                  "Minecraft={:p} (step {}回)",
                                  minecraft,
                                  g_stepCount.load(
                                      std::memory_order_relaxed));
                    }
                }
            }
            return g_updateHook.callOriginal<bool>(minecraft);
        }

    } // namespace

    TickFreeze::TickFreeze()
        : IModule("TickFreeze", Category::World,
                  "ブロック更新だけを停止します (シミュレーション"
                  "自体は止めないので、設置/破壊は適用・保存され、"
                  "プレイヤーやモブも動きます)。ONでfreeze、OFFで"
                  "再開。砂の落下・看板の連鎖破壊・水流・レッド"
                  "ストーン・かまど等が止まります。設定のStepで"
                  "freeze中に更新を1tick分だけ進めます。リモート"
                  "マルチでは使えません。1.26.71.01のみ対応 "
                  "(プロトタイプ)。") {
        setRequiresWorld(true);
        // Never restore ON from MoonlitConfig.txt: a freeze armed
        // before a world exists (or left over from a previous
        // session) would be a surprise. Default OFF every start.
        setPersistEnabled(false);
        addAction("Step",
                  [this] {
                      if (!enabled() ||
                          !g_updatesFrozen.load(
                              std::memory_order_relaxed)) {
                          log::info("TickFreeze: Stepはfreeze中でない"
                                    "ため無視しました");
                          return;
                      }
                      g_pendingSteps.fetch_add(
                          1, std::memory_order_relaxed);
                  },
                  "freeze中にブロック更新を1tick分だけ進めます "
                  "(freeze中のみ有効)")
            .requiresWorld = true;
    }

    TickFreeze::~TickFreeze() {
        // Eject / shutdown destroys modules before hooks are
        // removed. The gate is a plain flag, so clearing it here
        // is enough: eject never leaves updates suppressed.
        resumeNow("eject/モジュール破棄");
    }

    void TickFreeze::resumeNow(const char* reason) {
        const bool wasWanted =
            g_freezeWanted.exchange(false, std::memory_order_relaxed);
        const bool wasFrozen =
            g_updatesFrozen.exchange(false, std::memory_order_relaxed);
        g_stepOpen.store(false, std::memory_order_relaxed);
        g_pendingSteps.store(0, std::memory_order_relaxed);
        g_serverFrozen.store(false, std::memory_order_relaxed);
        g_frozenServer.store(nullptr, std::memory_order_relaxed);
        freezeRequested_ = false;
        if (wasWanted || wasFrozen) {
            log::info("TickFreeze: ブロック更新resume ({}) "
                      "(step {}回、溜まった更新は通常処理に戻ります)",
                      reason,
                      g_stepCount.load(std::memory_order_relaxed));
        }
    }

    bool TickFreeze::verifyAndInstall() {
        if (verified_) return true;
        const auto& profile = game::profile();
        if (!profile.minecraftUpdate || !profile.levelSubtick ||
            !profile.levelTick || !profile.serverLevelTick ||
            !profile.serverLevelVtable ||
            !profile.blockTickQueueProcess ||
            !profile.neighborQueueProcess ||
            !profile.blockEntityTick ||
            !profile.namedTickQueueProcess || !profile.circuitTick ||
            !profile.commandBlockSystemExecute ||
            !profile.fallingBlockSystemExecute) {
            log::warn("TickFreeze: このビルド ({}) では未対応です "
                      "(1.26.71.01 のみ)",
                      profile.id);
            return false;
        }
        if (!verifyOne("Minecraft::update", profile.minecraftUpdate,
                       kMinecraftUpdateSig) ||
            !verifyOne("Level::subtick", profile.levelSubtick,
                       kLevelSubtickSig) ||
            !verifyOne("BlockTickingQueue::process",
                       profile.blockTickQueueProcess,
                       kBlockTickQueueSig) ||
            !verifyOne("neighbor queue process",
                       profile.neighborQueueProcess,
                       kNeighborQueueSig) ||
            !verifyOne("LevelChunk::tickBlockEntities",
                       profile.blockEntityTick, kBlockEntityTickSig) ||
            !verifyOne("named tick queue process",
                       profile.namedTickQueueProcess,
                       kNamedTickQueueSig) ||
            !verifyOne("CircuitSystem tick", profile.circuitTick,
                       kCircuitTickSig) ||
            !verifyOne("CommandBlockSystem execute",
                       profile.commandBlockSystemExecute,
                       kCommandBlockSig) ||
            !verifyOne("FallingBlockNormalTickSystem",
                       profile.fallingBlockSystemExecute,
                       kFallingBlockSig)) {
            return false;
        }
        // Server Level identity for Step: the pinned vtable must
        // really be the ServerLevel vtable (slot +0x3c0 = common
        // Level tick, slot +0xcd0 = ServerLevel tick), otherwise
        // Step could open on the wrong Level.
        void* vtable = game::va(profile.serverLevelVtable);
        void* slotTick = nullptr;
        void* slotServerTick = nullptr;
        if (!vtable || !mem::isReadable(vtable, 0xcd8) ||
            !readAt(vtable, 0x3c0, slotTick) ||
            slotTick != game::va(profile.levelTick) ||
            !readAt(vtable, 0xcd0, slotServerTick) ||
            slotServerTick != game::va(profile.serverLevelTick)) {
            log::error("TickFreeze: ServerLevel vtable ({:p}) の"
                       "スロットが想定と違うため使いません",
                       vtable);
            return false;
        }
        g_serverLevelVtable.store(vtable, std::memory_order_relaxed);

        struct HookSpec {
            const char* name;
            std::uintptr_t fileVa;
            void* detour;
            hook::FuncHook* hook;
        };
        const std::array<HookSpec, 9> specs{{
            {"Minecraft::update", profile.minecraftUpdate,
             reinterpret_cast<void*>(&detourMinecraftUpdate),
             &g_updateHook},
            {"Level::subtick", profile.levelSubtick,
             reinterpret_cast<void*>(&detourLevelSubtick),
             &g_subtickHook},
            {"BlockTickingQueue::process",
             profile.blockTickQueueProcess,
             reinterpret_cast<void*>(&detourBlockTickQueue),
             &g_blockTickQueueHook},
            {"neighbor queue process", profile.neighborQueueProcess,
             reinterpret_cast<void*>(&detourNeighborQueue),
             &g_neighborQueueHook},
            {"LevelChunk::tickBlockEntities", profile.blockEntityTick,
             reinterpret_cast<void*>(&detourBlockEntityTick),
             &g_blockEntityTickHook},
            {"named tick queue process",
             profile.namedTickQueueProcess,
             reinterpret_cast<void*>(&detourNamedTickQueue),
             &g_namedTickQueueHook},
            {"CircuitSystem tick", profile.circuitTick,
             reinterpret_cast<void*>(&detourCircuitTick),
             &g_circuitTickHook},
            {"CommandBlockSystem execute",
             profile.commandBlockSystemExecute,
             reinterpret_cast<void*>(&detourCommandBlock),
             &g_commandBlockHook},
            {"FallingBlockNormalTickSystem",
             profile.fallingBlockSystemExecute,
             reinterpret_cast<void*>(&detourFallingBlock),
             &g_fallingBlockHook},
        }};
        if (!hook::initialize()) {
            log::error("TickFreeze: MinHookを初期化できません");
            return false;
        }
        for (const auto& spec : specs) {
            if (spec.hook->installed()) continue;
            if (!spec.hook->install(spec.name, game::va(spec.fileVa),
                                    spec.detour)) {
                log::error("TickFreeze: {}フックを設置できません ({})",
                           spec.name, spec.hook->lastError());
                return false;
            }
        }
        std::array<hook::FuncHook*, 9> hooks{};
        for (std::size_t i = 0; i < specs.size(); ++i)
            hooks[i] = specs[i].hook;
        if (!hook::FuncHook::setEnabledBatch(hooks, true)) {
            log::error("TickFreeze: フックを有効化できません");
            return false;
        }
        verified_ = true;
        log::info("TickFreeze: ブロック更新フック9本設置OK "
                  "(pending/random・neighbor・BE・named・circuit・"
                  "command block・falling block + 捕捉/Step用)");
        return true;
    }

    void TickFreeze::onEnable() {
        // Start from a clean state: the gate only turns on after
        // the server instance is (re)captured in this session,
        // which is also what makes the remote-multiplayer
        // capture timeout work after a local world.
        resumeNow("ON前の状態リセット");
        g_clientMinecraft.store(nullptr, std::memory_order_relaxed);
        g_serverMinecraft.store(nullptr, std::memory_order_relaxed);
        g_stepCount.store(0, std::memory_order_relaxed);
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
        // detour once the server instance is captured.
        log::info("TickFreeze: ON (ワールド内でブロック更新"
                  "freezeを適用します。simは止めません)");
    }

    void TickFreeze::onDisable() {
        resumeNow("モジュールOFF");
        log::info("TickFreeze: OFF (ブロック更新を再開しました)");
    }

    void TickFreeze::onTick() {
        if (!enabled() || permanentFailure_) return;

        // Publish the client instance so the detour can tell it
        // apart from the server's. Never freeze before this is
        // known: an unidentified instance must not be gated.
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
            log::info("TickFreeze: ブロック更新freezeを要求しました "
                      "(サーバ捕捉後に適用)");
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
                resumeNow("ワールド切替検知");
                setEnabled(false);
                return;
            }
        } else {
            playerMismatchTicks_ = 0;
            if (player && !frozenPlayer_) frozenPlayer_ = player;
        }

        // ---- capture timeout: no server instance in this
        // process means a remote multiplayer server, where the
        // authoritative block updates cannot be gated from here.
        // The gate never turned on in that case.
        if (!g_serverFrozen.load(std::memory_order_relaxed) &&
            !g_serverMinecraft.load(std::memory_order_relaxed) &&
            GetTickCount64() - freezeStartMs_ > 5000) {
            log::error("TickFreeze: サーバ側Minecraftを捕捉でき"
                       "ませんでした (リモートマルチ?)。自動で"
                       "OFFにします");
            resumeNow("サーバ捕捉タイムアウト");
            setEnabled(false);
        }
    }

} // namespace mc::modules
