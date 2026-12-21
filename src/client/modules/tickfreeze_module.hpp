#pragma once
//
// Moonlit Client - TickFreeze module (World, prototype)
// ----------------------------------------------------
// Freezes BLOCK UPDATES only, not the simulation itself, for
// redstone / contraption inspection. Default OFF; ON freezes,
// OFF resumes. The "Step" action in the settings lets the
// suppressed update processors run for exactly one server
// Level subtick while frozen.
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
// movement and entity ticking are not gated.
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
// findings-tick-freeze-block-update.md.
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
        void resumeNow(const char* reason);

        bool permanentFailure_{false};
        bool verified_{false};
        bool freezeRequested_{false};
        bool waitingLogged_{false};
        void* frozenPlayer_{nullptr};
        int playerMismatchTicks_{0};
        std::uint64_t freezeStartMs_{0};
    };

} // namespace mc::modules
