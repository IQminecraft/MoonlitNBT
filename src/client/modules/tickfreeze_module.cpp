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
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../../core/funchook.hpp"
#include "../../core/heap.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../game_profile.hpp"
#include "../instance.hpp"
#include "../item_finder.hpp"
#include "../player.hpp"
#include "../suppress.hpp"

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
        hook::FuncHook g_actorTickEmplaceHook;
        hook::FuncHook g_attackDispatchHook;
        hook::FuncHook g_circuitEvaluateHook;
        hook::FuncHook g_circuitUpdateHook;
        hook::FuncHook g_circuitFlushHook;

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

        // Entity tick gate state. Player entity ids
        // (Actor+0x18) are exempt in both registries; an id
        // collision in the other registry can exempt at most
        // one non-player entity there. kNoEntity = unknown:
        // while both are unknown the entity gate stays open
        // so the player can never be frozen by mistake.
        constexpr std::uint32_t kNoEntity = 0xffffffffu;
        std::atomic<std::uint32_t> g_localPlayerId{kNoEntity};
        std::atomic<std::uint32_t> g_serverPlayerId{kNoEntity};
        std::atomic<void*> g_actorTickStorageVtable{nullptr};
        std::atomic<bool> g_stripLogged{false};

        // Per-build layout (profile.tickFreeze), loaded in
        // verifyAndInstall before any hook is enabled. The
        // defaults are the 1.26.71.01 values.
        game::TickFreezeOffsets g_layout{};
        void* g_storageGetter{nullptr}; // Preview only

        // ActorTickNeeded storages seen in the emplace
        // detour, tagged with the calling thread. Stripping
        // only touches storages recorded on the current
        // (subtick) thread, so client storage is stripped
        // on the client thread and server storage on the
        // MC_SERVER thread, never cross-thread.
        struct StorageRef {
            void* storage;
            std::uint32_t threadId;
        };
        // One queued attack: everything needed to replay
        // GameMode slot +0x78 later, copied out of the
        // transaction (which does not outlive the dispatch).
        struct QueuedAttack {
            void* player;
            void* target;
            std::uint32_t playerId;
            std::uint32_t targetId;
            float click[3];
        };
        struct QueuedUseItemOn {
            std::string itemId;
            std::int32_t pos[3];
            std::uint8_t face;
            float hitPos[3];
            std::uint8_t hand;
            const void* block;
        };
        std::mutex g_stateMutex;
        std::vector<StorageRef> g_storages;
        std::vector<QueuedAttack> g_queuedAttacks;
        std::vector<QueuedUseItemOn> g_queuedUses;
        constexpr std::size_t kMaxQueuedAttacks = 512;
        constexpr std::size_t kMaxQueuedUses = 512;

        [[nodiscard]] bool suppressUpdates() {
            return g_updatesFrozen.load(std::memory_order_relaxed) &&
                   !g_stepOpen.load(std::memory_order_relaxed);
        }

        // Object-chain offsets come from profile.tickFreeze
        // (71 defaults; Preview/Education measured 2026-12-21).
        constexpr std::ptrdiff_t kTimerTps = 0x00; // float mTicksPerSecond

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
        // ActorTickNeededComponent emplace helper
        // (findings-tick-freeze-entity-damage.md). All 7
        // direct callers ignore the return value, so the
        // detour may return nullptr while frozen.
        constexpr const char* kActorTickEmplaceSig =
            "55 56 57 48 81 EC 80 00 00 00 48 8D AC 24 80 00 00 00 "
            "48 C7 45 F8 FE FF FF FF 4C 89 C6 48 89 CF 8B 02 89 45 F4";
        // ItemUseOnActor dispatch lambda: switch on
        // transaction+0x70, attack (1) tail-calls GameMode
        // vtable slot +0x78.
        // Circuit evaluate / flush wrappers (redstone
        // propagation; see game_profile.hpp).
        constexpr const char* kCircuitEvaluateSig =
            "55 56 57 53 48 83 EC 48 48 8D 6C 24 40 "
            "48 C7 45 00 FE FF FF FF 0F 57 C0 0F 29 45 E0 "
            "48 C7 45 F0 00 00 00 00 48 8B 41 08";
        constexpr const char* kCircuitUpdateSig =
            "55 56 57 48 83 EC 40 48 8D 6C 24 40 "
            "48 C7 45 F8 FE FF FF FF 48 89 CE E8 74 01 00 00 "
            "0F 57 C0 0F 29 45 E0";
        constexpr const char* kCircuitFlushSig =
            "55 56 57 48 83 EC 40 48 8D 6C 24 40 "
            "48 C7 45 F8 FE FF FF FF 48 89 CE 31 D2 "
            "E8 C2 F7 FF FF 0F 57 C0 0F 29 45 E0";
        constexpr const char* kAttackDispatchSig =
            "4C 8B 01 41 8B 40 70 83 F8 02 74 66 83 F8 01 74 30 "
            "85 C0 75 53 48 8B 41 08 48 8B 51 18 48 8B 88 E0 0A 00 00 "
            "45 0F B6 48 78 49 81 C0 EC 00 00 00";

        [[nodiscard]] const std::uint8_t* at(const void* base,
                                             std::ptrdiff_t offset) {
            return static_cast<const std::uint8_t*>(base) + offset;
        }

        template <typename T>
        [[nodiscard]] bool readAt(const void* base, std::ptrdiff_t offset,
                                  T& out) {
            return mem::safeRead(at(base, offset), &out, sizeof(out));
        }

        // ---- entity tick gate helpers -------------------
        // Actor layout (findings-entity-list.md):
        // +0x10 pools, +0x18 entity id, +0x299 removed flag.
        constexpr std::ptrdiff_t kActorPools = 0x10;
        constexpr std::ptrdiff_t kActorEntityId = 0x18;
        // Actor removed flag / Player GameMode: g_layout.

        [[nodiscard]] bool playerIdsKnown() {
            return g_localPlayerId.load(std::memory_order_relaxed) !=
                       kNoEntity ||
                   g_serverPlayerId.load(std::memory_order_relaxed) !=
                       kNoEntity;
        }

        [[nodiscard]] bool isPlayerEntityId(std::uint32_t id) {
            return id != kNoEntity &&
                   (id == g_localPlayerId.load(
                              std::memory_order_relaxed) ||
                    id == g_serverPlayerId.load(
                              std::memory_order_relaxed));
        }

        void rememberPlayerId(std::atomic<std::uint32_t>& slot,
                              void* actor) {
            std::uint32_t id = kNoEntity;
            if (actor && readAt(actor, kActorEntityId, id) &&
                id != kNoEntity) {
                slot.store(id, std::memory_order_relaxed);
            }
        }

        void recordStorage(void* storage) {
            if (!storage) return;
            void* vtable = nullptr;
            if (!readAt(storage, 0, vtable) ||
                vtable != g_actorTickStorageVtable.load(
                              std::memory_order_relaxed)) {
                return;
            }
            const std::uint32_t tid = GetCurrentThreadId();
            std::scoped_lock lock(g_stateMutex);
            for (const auto& ref : g_storages) {
                if (ref.storage == storage && ref.threadId == tid)
                    return;
            }
            if (g_storages.size() < 64)
                g_storages.push_back({storage, tid});
        }

        // Strips ActorTickNeededComponent from every
        // non-player entity in the storages recorded on
        // this thread. Same erase the editor pause system
        // uses: storage vtable slot +0x10 with iterator
        // range {&packedField, index} .. {&packedField,
        // index+1}; packed ids live at storage+0x20/+0x28.
        // Backwards iteration is swap-and-pop safe.
        void stripActorTickNeeded() {
            if (!playerIdsKnown()) return;
            std::vector<void*> storages;
            {
                const std::uint32_t tid = GetCurrentThreadId();
                std::scoped_lock lock(g_stateMutex);
                for (const auto& ref : g_storages) {
                    if (ref.threadId == tid)
                        storages.push_back(ref.storage);
                }
            }
            using EraseFn = void (*)(void* storage, void* endIter,
                                     void* beginIter);
            struct Iter {
                void* packedField;
                std::uint64_t index;
            };
            int stripped = 0;
            for (void* storage : storages) {
                void* vtable = nullptr;
                if (!readAt(storage, 0, vtable) ||
                    vtable != g_actorTickStorageVtable.load(
                                  std::memory_order_relaxed)) {
                    continue;
                }
                EraseFn erase = nullptr;
                if (!readAt(vtable, 0x10, erase) || !erase ||
                    !mem::inMainModule(
                        reinterpret_cast<const void*>(erase))) {
                    continue;
                }
                void* packedBegin = nullptr;
                void* packedEnd = nullptr;
                if (!readAt(storage, 0x20, packedBegin) ||
                    !readAt(storage, 0x28, packedEnd) ||
                    !packedBegin || !packedEnd ||
                    packedEnd < packedBegin) {
                    continue;
                }
                const std::size_t count =
                    (static_cast<const std::uint8_t*>(packedEnd) -
                     static_cast<const std::uint8_t*>(packedBegin)) /
                    sizeof(std::uint32_t);
                if (count > 200000 ||
                    !mem::isReadable(packedBegin,
                                     count * sizeof(std::uint32_t))) {
                    continue;
                }
                for (std::int64_t i =
                         static_cast<std::int64_t>(count) - 1;
                     i >= 0; --i) {
                    // Re-read: erase may shrink the packed
                    // array (swap-and-pop).
                    if (!readAt(storage, 0x20, packedBegin) ||
                        !readAt(storage, 0x28, packedEnd) ||
                        !packedBegin || !packedEnd ||
                        packedEnd < packedBegin) {
                        break;
                    }
                    const std::size_t now =
                        (static_cast<const std::uint8_t*>(packedEnd) -
                         static_cast<const std::uint8_t*>(
                             packedBegin)) /
                        sizeof(std::uint32_t);
                    if (static_cast<std::size_t>(i) >= now) continue;
                    std::uint32_t id = kNoEntity;
                    if (!readAt(packedBegin,
                                static_cast<std::ptrdiff_t>(i) * 4,
                                id)) {
                        break;
                    }
                    if (id >= 0xfffc0000u || isPlayerEntityId(id))
                        continue;
                    Iter begin{static_cast<std::uint8_t*>(storage) +
                                   0x20,
                               static_cast<std::uint64_t>(i)};
                    Iter end{static_cast<std::uint8_t*>(storage) +
                                 0x20,
                             static_cast<std::uint64_t>(i) + 1};
                    erase(storage, &end, &begin);
                    ++stripped;
                }
            }
            if (stripped > 0 &&
                !g_stripLogged.exchange(true,
                                        std::memory_order_relaxed)) {
                log::info("TickFreeze: エンティティtick指定を{}件"
                          "剥がしました (プレイヤー以外は停止)",
                          stripped);
            }
        }

        void clearQueuedAttacks() {
            std::scoped_lock lock(g_stateMutex);
            g_queuedAttacks.clear();
        }

        // Replays queued attacks on the server thread.
        // Both actors are revalidated (pointer readable,
        // entity id unchanged, target not removed, same
        // registry pools); stale entries are dropped.
        void replayQueuedAttacks() {
            std::vector<QueuedAttack> attacks;
            {
                std::scoped_lock lock(g_stateMutex);
                if (g_queuedAttacks.empty()) return;
                attacks.swap(g_queuedAttacks);
            }
            using AttackFn = void (*)(void* gameMode, void* target,
                                      const float* clickPos);
            int replayed = 0;
            int dropped = 0;
            for (auto& atk : attacks) {
                void* gameMode = nullptr;
                void* gmVtable = nullptr;
                AttackFn attack = nullptr;
                std::uint32_t playerId = kNoEntity;
                std::uint32_t targetId = kNoEntity;
                void* playerPools = nullptr;
                void* targetPools = nullptr;
                std::uint8_t removed = 1;
                const bool ok =
                    atk.player && atk.target &&
                    mem::isReadable(atk.player, static_cast<std::size_t>(g_layout.playerGameMode) + 8) &&
                    mem::isReadable(atk.target, static_cast<std::size_t>(g_layout.actorRemoved) + 1) &&
                    readAt(atk.player, kActorEntityId, playerId) &&
                    playerId == atk.playerId &&
                    readAt(atk.target, kActorEntityId, targetId) &&
                    targetId == atk.targetId &&
                    readAt(atk.target, g_layout.actorRemoved, removed) &&
                    removed == 0 &&
                    readAt(atk.player, kActorPools, playerPools) &&
                    readAt(atk.target, kActorPools, targetPools) &&
                    playerPools && playerPools == targetPools &&
                    readAt(atk.player, g_layout.playerGameMode, gameMode) &&
                    gameMode && !mem::inMainModule(gameMode) &&
                    readAt(gameMode, 0, gmVtable) && gmVtable &&
                    mem::inMainModule(gmVtable) &&
                    readAt(gmVtable, 0x78, attack) && attack &&
                    mem::inMainModule(
                        reinterpret_cast<const void*>(attack));
                if (!ok) {
                    ++dropped;
                    continue;
                }
                attack(gameMode, atk.target, atk.click);
                ++replayed;
            }
            log::info("TickFreeze: 貯めた攻撃を{}件反映しました"
                      " (破棄{}件)",
                      replayed, dropped);
        }

        void clearQueuedUses() {
            std::scoped_lock lock(g_stateMutex);
            g_queuedUses.clear();
        }

        // suppress.cpp useItemOn gate. Block placement and
        // empty-hand interact pass; non-block item effects
        // queue while frozen.
        bool useItemOnGate(const suppress::UseItemOnInfo& info) {
            if (!suppressUpdates() || info.isBlockItem ||
                !info.itemId || !info.itemId[0] ||
                std::strcmp(info.itemId, "minecraft:air") == 0) {
                return false;
            }
            QueuedUseItemOn use{};
            use.itemId = info.itemId;
            use.pos[0] = info.pos[0];
            use.pos[1] = info.pos[1];
            use.pos[2] = info.pos[2];
            use.face = info.face;
            use.hitPos[0] = info.hitPos[0];
            use.hitPos[1] = info.hitPos[1];
            use.hitPos[2] = info.hitPos[2];
            use.hand = info.hand;
            use.block = info.block;
            std::size_t queued = 0;
            {
                std::scoped_lock lock(g_stateMutex);
                if (g_queuedUses.size() < kMaxQueuedUses)
                    g_queuedUses.push_back(std::move(use));
                queued = g_queuedUses.size();
            }
            if (queued == 1 || queued % 10 == 0) {
                log::info("TickFreeze: freeze中の右クリック効果を"
                          "貯めています ({}件、再開/Stepで反映)",
                          queued);
            }
            return true;
        }

        // Replays queued item uses on the client thread.
        // The currently selected item must still be the
        // queued item id (each replay consumes from the
        // live stack as a normal right click would);
        // mismatched entries are dropped.
        void replayQueuedUses() {
            std::vector<QueuedUseItemOn> uses;
            {
                std::scoped_lock lock(g_stateMutex);
                if (g_queuedUses.empty()) return;
                uses.swap(g_queuedUses);
            }
            void* localPlayer = instance::localPlayer();
            void* gameMode = nullptr;
            void* selected = player::selectedItem();
            const std::string selectedId =
                selected ? item::nameOf(selected) : std::string{};
            if (!localPlayer ||
                !readAt(localPlayer, g_layout.playerGameMode, gameMode) ||
                !gameMode || mem::inMainModule(gameMode) ||
                !selected) {
                log::warn("TickFreeze: 貯めた右クリック効果{}件を"
                          "反映できませんでした (プレイヤー/"
                          "アイテム不明)",
                          uses.size());
                return;
            }
            int replayed = 0;
            int dropped = 0;
            for (const auto& use : uses) {
                if (use.itemId != selectedId ||
                    (use.block &&
                     !mem::isReadable(use.block, 0x10))) {
                    ++dropped;
                    continue;
                }
                // Re-read the live stack each time: the
                // previous replay may have consumed it.
                void* stack = player::selectedItem();
                if (!stack || item::nameOf(stack) != use.itemId ||
                    item::countOf(stack) <= 0) {
                    ++dropped;
                    continue;
                }
                if (suppress::replayUseItemOn(
                        gameMode, stack, use.pos, use.face,
                        use.hitPos, use.hand, use.block)) {
                    ++replayed;
                } else {
                    ++dropped;
                }
            }
            log::info("TickFreeze: 貯めた右クリック効果を{}件"
                      "反映しました (破棄{}件)",
                      replayed, dropped);
        }

        // Client Minecraft* from the published ClientInstance.
        [[nodiscard]] void* resolveClientMinecraft() {
            const instance::Snapshot s = instance::snapshot();
            if (s.trust != instance::Trust::full || !s.ci) return nullptr;
            void* minecraft = nullptr;
            if (!readAt(s.ci, g_layout.ciMinecraft, minecraft) || !minecraft ||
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
            if (!minecraft || !mem::isReadable(minecraft, static_cast<std::size_t>(g_layout.mcRealTimer) + 8))
                return false;
            if (!readAt(minecraft, g_layout.mcSimTimer, out.sim) || !out.sim ||
                mem::inMainModule(out.sim) ||
                !mem::isReadable(out.sim, static_cast<std::size_t>(g_layout.timerStepping) + 4)) {
                return false;
            }
            if (!readAt(minecraft, g_layout.mcRealTimer, out.real) || !out.real ||
                mem::inMainModule(out.real) ||
                !mem::isReadable(out.real, 0x30)) {
                return false;
            }
            if (!readAt(out.sim, kTimerTps, out.simTps) ||
                !readAt(out.real, kTimerTps, out.realTps) ||
                !readAt(out.sim, g_layout.timerStepping, out.stepping)) {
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

        // Synchronous circuit evaluation/flush paths.
        // Skipping them leaves pending component changes
        // queued in the circuit graph, so redstone signal
        // propagation accumulates until step/resume.
        void detourCircuitEvaluate(void* circuit,
                                   std::int64_t nowNs) {
            if (suppressUpdates()) return;
            g_circuitEvaluateHook.callOriginal<void>(circuit, nowNs);
        }

        void detourCircuitUpdate(void* circuit,
                                 std::int64_t nowNs) {
            if (suppressUpdates()) return;
            g_circuitUpdateHook.callOriginal<void>(circuit, nowNs);
        }

        void detourCircuitFlush(void* circuit) {
            if (suppressUpdates()) return;
            g_circuitFlushHook.callOriginal<void>(circuit);
        }

        void detourCommandBlock(void* descriptor, void* context) {
            if (suppressUpdates()) return;
            g_commandBlockHook.callOriginal<void>(descriptor, context);
        }

        void detourFallingBlock(void* descriptor, void* context) {
            if (suppressUpdates()) return;
            g_fallingBlockHook.callOriginal<void>(descriptor, context);
        }

        // ActorTickNeededComponent emplace detour. While
        // frozen, non-player entities are not designated
        // for ticking (return value is ignored by all
        // callers). Existing designations are stripped in
        // the subtick detour.
        void* detourActorTickEmplace(void* storage,
                                     const std::uint32_t* entityId,
                                     void* value) {
            if (g_layout.emplaceArgIsRegistry && storage &&
                g_storageGetter) {
                // Preview: the argument is the registry; resolve
                // the ActorTickNeeded storage the same way the
                // helper itself does (hash 0x2744aa41) so
                // stripping can find it. Cached per registry.
                static std::atomic<void*> lastRegistry{nullptr};
                static std::atomic<void*> lastStorage{nullptr};
                if (lastRegistry.load(std::memory_order_relaxed) !=
                    storage) {
                    using GetterFn = void* (*)(void* registry,
                                               std::uint32_t hash);
                    void* resolved =
                        reinterpret_cast<GetterFn>(g_storageGetter)(
                            storage, 0x2744aa41u);
                    lastStorage.store(resolved,
                                      std::memory_order_relaxed);
                    lastRegistry.store(storage,
                                       std::memory_order_relaxed);
                }
                recordStorage(
                    lastStorage.load(std::memory_order_relaxed));
            } else {
                recordStorage(storage);
            }
            if (suppressUpdates() && playerIdsKnown() && entityId) {
                std::uint32_t id = kNoEntity;
                if (mem::safeRead(entityId, &id, sizeof(id)) &&
                    !isPlayerEntityId(id)) {
                    return nullptr;
                }
            }
            return g_actorTickEmplaceHook.callOriginal<void*>(
                storage, entityId, value);
        }

        // ItemUseOnActor dispatch detour. Capture layout:
        // {transaction, player, result*, target}.
        // transaction+0x70 = action type (1 = attack),
        // transaction+0xec = click pos (Vec3). While
        // frozen, attacks are queued for step/resume
        // instead of executing; everything else passes.
        void detourAttackDispatch(void* capture) {
            if (suppressUpdates() && capture &&
                mem::isReadable(capture, 0x20)) {
                void* transaction = nullptr;
                void* player = nullptr;
                void* target = nullptr;
                std::int32_t actionType = -1;
                if (readAt(capture, g_layout.captureTransaction,
                           transaction) &&
                    readAt(capture, g_layout.capturePlayer, player) &&
                    readAt(capture, g_layout.captureTarget, target) &&
                    transaction &&
                    player && target && target != player &&
                    mem::isReadable(transaction, 0xf8) &&
                    readAt(transaction, g_layout.transactionAction, actionType) &&
                    actionType == 1) {
                    rememberPlayerId(g_serverPlayerId, player);
                    QueuedAttack atk{};
                    atk.player = player;
                    atk.target = target;
                    bool ok =
                        readAt(player, kActorEntityId, atk.playerId) &&
                        readAt(target, kActorEntityId, atk.targetId) &&
                        !isPlayerEntityId(atk.targetId);
                    for (int i = 0; ok && i < 3; ++i) {
                        ok = readAt(transaction, g_layout.transactionClick + i * 4,
                                    atk.click[i]);
                    }
                    if (ok) {
                        std::size_t queued = 0;
                        {
                            std::scoped_lock lock(g_stateMutex);
                            if (g_queuedAttacks.size() <
                                kMaxQueuedAttacks) {
                                g_queuedAttacks.push_back(atk);
                            }
                            queued = g_queuedAttacks.size();
                        }
                        if (queued == 1 || queued % 10 == 0) {
                            log::info("TickFreeze: freeze中の攻撃を"
                                      "貯めています ({}件、再開/"
                                      "Stepで反映)",
                                      queued);
                        }
                        return;
                    }
                }
            }
            g_attackDispatchHook.callOriginal<void>(capture);
        }

        // Level::subtick detour: Step opens the gate for exactly
        // one SERVER subtick. The client Level has a different
        // vtable, so client subticks never consume a Step.
        void detourLevelSubtick(void* level) {
            void* vtable = nullptr;
            const bool isServerLevel =
                level && readAt(level, 0, vtable) &&
                vtable == g_serverLevelVtable.load(
                              std::memory_order_relaxed);
            if (isServerLevel &&
                g_updatesFrozen.load(std::memory_order_relaxed) &&
                g_pendingSteps.load(std::memory_order_relaxed) > 0 &&
                !g_stepOpen.load(std::memory_order_relaxed)) {
                g_stepOpen.store(true, std::memory_order_relaxed);
                // Queued attacks land inside the stepped tick,
                // before entity systems run.
                replayQueuedAttacks();
                g_subtickHook.callOriginal<void>(level);
                g_stepOpen.store(false, std::memory_order_relaxed);
                g_pendingSteps.fetch_sub(1, std::memory_order_relaxed);
                const int n =
                    g_stepCount.fetch_add(1, std::memory_order_relaxed) +
                    1;
                log::info("TickFreeze: step完了 ({}回目) サーバsubtick "
                          "1回分だけ更新を通しました",
                          n);
                return;
            }
            if (suppressUpdates()) {
                // Strip tick designation before this subtick's
                // chunk/entity processing (thread-matched
                // storages only; see stripActorTickNeeded).
                stripActorTickNeeded();
            } else if (isServerLevel) {
                // Resume: queued attacks replay on the first
                // unfrozen server subtick.
                replayQueuedAttacks();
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
                  "ブロック更新とプレイヤー以外のエンティティ"
                  "tickを停止します (シミュレーション自体は止め"
                  "ないので、設置/破壊は適用・保存され、プレイヤー"
                  "は動けます)。ONでfreeze、OFFで再開。砂の落下・"
                  "水流・レッドストーン・かまど・モブ/アイテム/"
                  "投射物等が止まります。freeze中にエンティティを"
                  "殴ると攻撃が、骨粉などの右クリック効果も貯まり、"
                  "再開/Stepでまとめて反映されます (ブロック設置と"
                  "素手操作はそのまま)。設定のStepでfreeze中に"
                  "1tick分だけ"
                  "進めます。リモートマルチでは使えません。"
                  "通常版/Preview対応、Educationは一部のみ (neighbor/named/"
                  "コマンドブロック更新は未特定のため止まりません)。") {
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
                  "freeze中に更新とエンティティtickを1tick分"
                  "だけ進め、貯めた攻撃も反映します "
                  "(freeze中のみ有効)")
            .requiresWorld = true;
        suppress::setUseItemOnGate(&useItemOnGate);
    }

    TickFreeze::~TickFreeze() {
        // Eject / shutdown destroys modules before hooks are
        // removed. The gate is a plain flag, so clearing it here
        // is enough: eject never leaves updates suppressed.
        suppress::setUseItemOnGate(nullptr);
        resumeNow("eject/モジュール破棄", true);
    }

    void TickFreeze::resumeNow(const char* reason,
                               bool clearAttacks) {
        // Queued attacks normally survive resumeNow so they
        // replay on the next server subtick; eject / world
        // switch clears them (targets may be gone).
        if (clearAttacks) {
            clearQueuedAttacks();
            clearQueuedUses();
        }
        {
            // Recorded storages belong to the old world /
            // registries; the emplace detour re-records
            // them on the next freeze.
            std::scoped_lock lock(g_stateMutex);
            g_storages.clear();
        }
        g_stripLogged.store(false, std::memory_order_relaxed);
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
            log::info("TickFreeze: resume ({}) "
                      "(step {}回、溜まった更新は通常処理に戻ります)",
                      reason,
                      g_stepCount.load(std::memory_order_relaxed));
        }
    }

    bool TickFreeze::verifyAndInstall() {
        if (verified_) return true;
        const auto& profile = game::profile();
        const auto& layout = profile.tickFreeze;
        // Required hooks: without any of these the gate would be
        // misleading or unsafe, so the build stays unsupported.
        // neighbor / named / commandBlock are optional: Education
        // (older branch) has not yielded them, so it runs partial
        // and logs exactly what is not gated.
        if (!profile.minecraftUpdate || !profile.levelSubtick ||
            !profile.levelTick || !profile.serverLevelTick ||
            !profile.serverLevelVtable ||
            !profile.blockTickQueueProcess ||
            !profile.blockEntityTick || !profile.circuitTick ||
            !profile.fallingBlockSystemExecute ||
            !profile.actorTickNeededEmplace ||
            !profile.actorTickNeededStorageVtable ||
            !profile.actorTickNeededStorageErase ||
            !profile.itemUseOnActorDispatch ||
            !profile.circuitEvaluate || !profile.circuitUpdate ||
            !profile.circuitFlush ||
            (layout.emplaceArgIsRegistry &&
             !layout.actorTickStorageGetter)) {
            log::warn("TickFreeze: このビルド ({}) では未対応です",
                      profile.id);
            return false;
        }
        if (!suppress::useItemOnAvailable()) {
            log::error("TickFreeze: useItemOnフックが無いため"
                       "右クリック効果を貯められません。使いません");
            return false;
        }
        const auto sig = [](const char* pinned,
                            const char* fallback) {
            return pinned ? pinned : fallback;
        };
        struct VerifySpec {
            const char* name;
            std::uintptr_t fileVa;
            const char* signature;
            bool optional;
        };
        const std::array<VerifySpec, 14> verifySpecs{{
            {"Minecraft::update", profile.minecraftUpdate,
             sig(layout.sigMinecraftUpdate, kMinecraftUpdateSig),
             false},
            {"Level::subtick", profile.levelSubtick,
             sig(layout.sigLevelSubtick, kLevelSubtickSig), false},
            {"BlockTickingQueue::process",
             profile.blockTickQueueProcess,
             sig(layout.sigBlockTickQueue, kBlockTickQueueSig),
             false},
            {"neighbor queue process", profile.neighborQueueProcess,
             sig(layout.sigNeighborQueue, kNeighborQueueSig), true},
            {"LevelChunk::tickBlockEntities", profile.blockEntityTick,
             sig(layout.sigBlockEntityTick, kBlockEntityTickSig),
             false},
            {"named tick queue process",
             profile.namedTickQueueProcess,
             sig(layout.sigNamedTickQueue, kNamedTickQueueSig), true},
            {"CircuitSystem tick", profile.circuitTick,
             sig(layout.sigCircuitTick, kCircuitTickSig), false},
            {"CommandBlockSystem execute",
             profile.commandBlockSystemExecute,
             sig(layout.sigCommandBlock, kCommandBlockSig), true},
            {"FallingBlockNormalTickSystem",
             profile.fallingBlockSystemExecute,
             sig(layout.sigFallingBlock, kFallingBlockSig), false},
            {"ActorTickNeeded emplace",
             profile.actorTickNeededEmplace,
             sig(layout.sigActorTickEmplace, kActorTickEmplaceSig),
             false},
            {"ItemUseOnActor dispatch",
             profile.itemUseOnActorDispatch,
             sig(layout.sigAttackDispatch, kAttackDispatchSig),
             false},
            {"Circuit evaluate", profile.circuitEvaluate,
             sig(layout.sigCircuitEvaluate, kCircuitEvaluateSig),
             false},
            {"Circuit update", profile.circuitUpdate,
             sig(layout.sigCircuitUpdate, kCircuitUpdateSig), false},
            {"Circuit flush", profile.circuitFlush,
             sig(layout.sigCircuitFlush, kCircuitFlushSig), false},
        }};
        std::string missing;
        for (const auto& spec : verifySpecs) {
            if (!spec.fileVa) {
                if (!missing.empty()) missing += ", ";
                missing += spec.name;
                continue;
            }
            if (!verifyOne(spec.name, spec.fileVa, spec.signature)) {
                return false;
            }
        }
        // Server Level identity for Step: the pinned vtable must
        // really be the ServerLevel vtable (levelTickSlot ==
        // common Level tick, serverLevelTickSlot == ServerLevel
        // tick), otherwise Step could open on the wrong Level.
        void* vtable = game::va(profile.serverLevelVtable);
        void* slotTick = nullptr;
        void* slotServerTick = nullptr;
        const std::size_t vtableBytes = static_cast<std::size_t>(
            (layout.levelTickSlot > layout.serverLevelTickSlot
                 ? layout.levelTickSlot
                 : layout.serverLevelTickSlot) +
            8);
        if (!vtable || !mem::isReadable(vtable, vtableBytes) ||
            !readAt(vtable, layout.levelTickSlot, slotTick) ||
            slotTick != game::va(profile.levelTick) ||
            !readAt(vtable, layout.serverLevelTickSlot,
                    slotServerTick) ||
            slotServerTick != game::va(profile.serverLevelTick)) {
            log::error("TickFreeze: ServerLevel vtable ({:p}) の"
                       "スロットが想定と違うため使いません",
                       vtable);
            return false;
        }
        g_serverLevelVtable.store(vtable, std::memory_order_relaxed);
        // ActorTickNeeded storage identity: its vtable slot
        // +0x10 must be the pinned erase, otherwise
        // stripping could call the wrong function.
        void* storageVtable =
            game::va(profile.actorTickNeededStorageVtable);
        void* slotErase = nullptr;
        if (!storageVtable ||
            !mem::isReadable(storageVtable, 0x18) ||
            !readAt(storageVtable, 0x10, slotErase) ||
            slotErase !=
                game::va(profile.actorTickNeededStorageErase)) {
            log::error("TickFreeze: ActorTickNeeded storage vtable "
                       "({:p}) のeraseスロットが想定と違うため"
                       "使いません",
                       storageVtable);
            return false;
        }
        g_actorTickStorageVtable.store(storageVtable,
                                       std::memory_order_relaxed);
        // Publish the layout before enabling any hook.
        g_layout = layout;
        g_storageGetter = layout.actorTickStorageGetter
                              ? game::va(layout.actorTickStorageGetter)
                              : nullptr;

        struct HookSpec {
            const char* name;
            std::uintptr_t fileVa;
            void* detour;
            hook::FuncHook* hook;
        };
        const std::array<HookSpec, 14> specs{{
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
            {"ActorTickNeeded emplace",
             profile.actorTickNeededEmplace,
             reinterpret_cast<void*>(&detourActorTickEmplace),
             &g_actorTickEmplaceHook},
            {"ItemUseOnActor dispatch",
             profile.itemUseOnActorDispatch,
             reinterpret_cast<void*>(&detourAttackDispatch),
             &g_attackDispatchHook},
            {"Circuit evaluate", profile.circuitEvaluate,
             reinterpret_cast<void*>(&detourCircuitEvaluate),
             &g_circuitEvaluateHook},
            {"Circuit update", profile.circuitUpdate,
             reinterpret_cast<void*>(&detourCircuitUpdate),
             &g_circuitUpdateHook},
            {"Circuit flush", profile.circuitFlush,
             reinterpret_cast<void*>(&detourCircuitFlush),
             &g_circuitFlushHook},
        }};
        if (!hook::initialize()) {
            log::error("TickFreeze: MinHookを初期化できません");
            return false;
        }
        std::vector<hook::FuncHook*> hooks;
        for (const auto& spec : specs) {
            if (!spec.fileVa) continue; // partial build (see above)
            if (!spec.hook->installed() &&
                !spec.hook->install(spec.name, game::va(spec.fileVa),
                                    spec.detour)) {
                log::error("TickFreeze: {}フックを設置できません ({})",
                           spec.name, spec.hook->lastError());
                return false;
            }
            hooks.push_back(spec.hook);
        }
        if (!hook::FuncHook::setEnabledBatch(hooks, true)) {
            log::error("TickFreeze: フックを有効化できません");
            return false;
        }
        verified_ = true;
        if (missing.empty()) {
            log::info("TickFreeze: フック{}本設置OK "
                      "(ブロック更新7種 + 回路評価3種 + "
                      "エンティティtick指定 + 攻撃dispatch + "
                      "捕捉/Step用)",
                      hooks.size());
        } else {
            log::warn("TickFreeze: フック{}本設置OK (部分対応: {} "
                      "は未特定のため止まりません)",
                      hooks.size(), missing);
        }
        return true;
    }

    void TickFreeze::onEnable() {
        // Start from a clean state: the gate only turns on after
        // the server instance is (re)captured in this session,
        // which is also what makes the remote-multiplayer
        // capture timeout work after a local world.
        resumeNow("ON前の状態リセット", true);
        g_localPlayerId.store(kNoEntity, std::memory_order_relaxed);
        g_serverPlayerId.store(kNoEntity, std::memory_order_relaxed);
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
        log::info("TickFreeze: ON (ワールド内でfreezeを"
                  "適用します。simは止めません)");
    }

    void TickFreeze::onDisable() {
        resumeNow("モジュールOFF");
        // Item uses replay client-side now; attacks replay
        // on the next server subtick (gate is already off).
        replayQueuedUses();
        log::info("TickFreeze: OFF (再開しました。貯めた攻撃は"
                  "次のサーバtickで反映されます)");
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
        // Step: replay queued item uses so their effects
        // land around the stepped tick. (Client->server
        // transaction timing vs the server subtick is not
        // strictly ordered; see findings.)
        if (g_pendingSteps.load(std::memory_order_relaxed) > 0) {
            replayQueuedUses();
        }
        // Keep the exempt player ids current (respawn /
        // dimension change may change them).
        rememberPlayerId(g_localPlayerId, player);
        if (void* serverPlayer = player::authoritativePlayer()) {
            rememberPlayerId(g_serverPlayerId, serverPlayer);
        }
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
            log::info("TickFreeze: freezeを要求しました "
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
                resumeNow("ワールド切替検知", true);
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
