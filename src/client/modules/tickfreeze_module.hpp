#pragma once
//
// Moonlit Client - TickFreeze module (World, prototype)
// ----------------------------------------------------
// Freezes BLOCK UPDATES and non-player ENTITY TICK, not the
// simulation itself, for redstone / contraption inspection.
// Default OFF; ON freezes, OFF resumes. The "Step" action in
// the settings lets the suppressed processors run for
// exactly one server Level subtick while frozen. Attacks on
// entities while frozen are queued and replayed on
// step/resume, so damage accumulates instead of applying
// (or being swallowed by hurt-invulnerability) mid-freeze.
//
// Why not pause the sim (2026-12-21, second fix): the previous
// version paused the integrated server's sim Timer via
// Minecraft::setSimTimePause. That stopped block updates, but
// it also stopped authoritative packet/action processing, so
// blocks the player placed/broke while frozen were never
// applied or saved and reverted on resume. The user-specified
// ideal is: operations are accepted, but no block updates
// result from them. So the server sim now keeps running
// (packets, setBlock, inventory, saving, entities) and only
// the update processors below are gated off:
//
//   BlockTickingQueue::process   RVA 0x3ffa230  pending +
//     random tick queues (chunk+0x130 / chunk+0x138, max 100
//     entries per chunk tick; entries stay queued while
//     frozen, so sand/liquid/scheduled ticks are deferred,
//     not dropped)
//   neighbor queue process       RVA 0x19ba540  chunk+0x1a8
//     neighbor_changed_queue (max 100 entries per chunk tick;
//     sign/torch chain-breaking etc. is deferred in queue)
//   LevelChunk::tickBlockEntities RVA 0x3dc0a00  furnace,
//     hopper and other BlockEntity ticks
//   named tick queue process     RVA 0x3fe0930  chunk+0x140
//     script named-tick queue
//   CircuitSystem tick           RVA 0x20ea110  called only
//     from the "Level - tick redstone" scope of Level subtick
//   CommandBlockSystem execute   RVA 0x7740190  ECS system
//   FallingBlockNormalTickSystem RVA 0x51218d0  ECS system
//     impl (descriptor vtable slot +0x28); already-falling
//     blocks hang in the air while frozen
//
// Entity tick (2026-12-21, findings-tick-freeze-entity-
// damage.md): chunk tick / GlobalActorLegacyTickSystem
// designate ticking entities by emplacing
// ActorTickNeededComponent (helper RVA 0x37bbb90); the
// editor pause system works by stripping that component.
// TickFreeze gates the emplace for non-player entities and
// strips existing designations at each Level subtick start
// (storage erase, vtable RVA 0x1029eec0 slot +0x10), on
// both client and server registries, player exempt by
// entity id (LocalPlayer / ServerPlayer Actor+0x18). AI,
// movement and legacy Actor tick chain off that
// designation, so mobs/items/projectiles stop while the
// player keeps moving and operating. Vehicles the player
// rides are non-player entities and also stop.
//
// Redstone: CircuitSystem tick alone leaked (user report
// 2026-12-21 21:40 JST) because circuit evaluation also
// runs synchronously from Level tick / flush wrappers.
// The common evaluate (RVA 0x20e9d80) and flush wrappers
// (RVA 0x20e9bf0 / 0x20ea5a0) are gated as well, so
// signal changes stay pending in the circuit queues and
// propagate on step/resume. Lever/button state itself is
// a player operation and still changes.
//
// Item use queue: right-click item effects that are not
// block placement (bone meal, bucket, flint and steel,
// hoe/axe/shovel, ...) would otherwise apply synchronously
// via setBlock. They are queued at the client
// GameMode::useItemOn gate (suppress.cpp; block items pass
// so placement applies/saves, empty-hand interact passes
// so lever/door/chest work, with RS propagation gated
// above) and replayed on step/resume with the currently
// selected item, which must still be the same item id.
//
// Partner-block protection (2026-12-22, findings-tick-
// freeze-partner-block.md): breaking one half of a door /
// bed / extended piston chain-broke the partner even
// while frozen, because that removal never waits for the
// neighbor queue -- it runs synchronously inside the
// outer setBlock (legacy neighborChanged, BlockLegacy
// vtable slot +0x258 via dispatch RVA 0x4c9b680, and/or
// the component permutation dispatch RVA 0x500f8b0, both
// ending in a nested BlockSource::setBlock to air). The
// setBlock wrapper (vtable slot +0x108, RVA 0x3fe9e80;
// Preview RVA 0x4a778b0, Education RVA 0x759770 at slot
// +0x100) is hooked optionally: while frozen, the detour
// tracks the same-thread setBlock stack and defers a
// nested air setBlock that removes a partner-family
// block (door *_door except *_trapdoor, minecraft:bed,
// piston / sticky_piston / *_piston_arm_collision)
// adjacent to a same-family removal. Direct breaks are
// the outer call and pass. Deferred removals replay on
// step/resume on the recording thread after revalidation
// (partner still present, other half not placed back),
// so the partner breaks then -- deferred, not dropped.
// Eject / world switch drops the queue. If the wrapper
// or getBlock (slot +0x10) is not identified or fails
// its byte signature, only this protection is disabled.
//
// Damage queue: the ItemUseOnActor dispatch lambda
// (RVA 0x32f9040) is hooked; while frozen, attack actions
// (transaction+0x70 == 1) are queued with player/target
// pointers + entity ids + click pos instead of executing,
// and replayed through GameMode vtable slot +0x78 on the
// server thread at the next step/resume subtick, after
// revalidating both actors. Interact actions pass through.
//
// The gate is a plain atomic flag checked in each detour.
// It only turns on after the integrated server's Minecraft
// instance has been captured through the Minecraft::update
// hook (RVA 0x1e54bd0; client and server have separate
// Minecraft instances -- findings-tick-freeze-server-
// instance.md), so on a remote multiplayer server capture
// times out, the gate never turns on, and the module
// auto-OFFs. The processors also exist on the client
// (prediction), and are gated there too while frozen, so
// the local view matches the authoritative state; player
// movement/operation is not gated.
//
// Step hooks Level::subtick (RVA 0x2b3f910), discriminates
// the server Level by its vtable (RVA 0x103a8cd0, slot
// +0xcd0 = ServerLevel tick RVA 0x20842a0, byte-checked at
// install), and opens the gate for exactly one server
// subtick. All gated processors run inside that subtick
// (chunk ticking / ECS entity systems / redstone scope).
//
// Resume (gate off) is immediate on module OFF and on
// eject/destruction -- no server-thread round trip is
// needed any more, so eject can never leave updates
// suppressed. World switch (LocalPlayer identity change
// while frozen) also resumes and auto-OFFs. Queued pending
// / neighbor / named ticks then process normally (up to
// the per-chunk caps), i.e. deferred updates fire on
// resume/step instead of being lost.
//
// Only 1.26.71.01 pins the profile fields; every pinned
// function is byte-verified against its findings signature
// before hooking, and any mismatch leaves the module inert
// (auto-OFF with a log line). Findings:
// findings-tick-freeze-block-update.md,
// findings-tick-freeze-entity-damage.md.
//
#include "module.hpp"

#include <cstdint>

namespace mc::modules {

    class TickFreeze : public IModule {
    public:
        TickFreeze();
        ~TickFreeze() override;

        void onEnable() override;
        void onDisable() override;
        void onTick() override;

    private:
        // Byte-verifies the pinned functions and installs the
        // hooks (cached). False on unsupported builds /
        // signature mismatch: never hook then.
        [[nodiscard]] bool verifyAndInstall();
        // Turns the update gate off immediately and clears the
        // freeze state. Safe to call when not frozen.
        void resumeNow(const char* reason,
                       bool clearQueuedAttacks = false);

        bool permanentFailure_{false};
        bool verified_{false};
        bool freezeRequested_{false};
        bool waitingLogged_{false};
        void* frozenPlayer_{nullptr};
        int playerMismatchTicks_{0};
        std::uint64_t freezeStartMs_{0};
    };

} // namespace mc::modules
