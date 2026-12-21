#pragma once
//
// Moonlit Client - TickFreeze module (World, prototype)
// ----------------------------------------------------
// Freezes the INTEGRATED SERVER's simulation tick and steps it one
// tick at a time, for redstone / mob behaviour inspection. Default
// OFF; ON freezes, OFF resumes. The "Step" action in the settings
// advances exactly one server tick while frozen.
//
// Why the server instance (2026-12-21 fix): client and integrated
// server have SEPARATE Minecraft instances and sim Timers. The
// first version paused the client (CI+0x1e0) via
// Minecraft::setSimTimePause, which froze the player while the
// server kept ticking -- sand fell and signs chain-broke as usual.
// Minecraft::update (RVA 0x1e54bd0) has exactly two callers: the
// ClientInstance update (client instance) and the MC_SERVER loop
// (server instance, Minecraft at [serverObj+0xc0], Timers at
// +0xe0/+0xe8). This module hooks Minecraft::update, captures the
// instance that is not the client's, and applies
// setSimTimePause(true/false) / mSteppingTick=1.0f to THAT
// instance from inside the detour, i.e. on the server thread.
// The client is never paused, so the player keeps moving; block
// updates, scheduled ticks, block entities and mobs stop on the
// authoritative side. Client-side prediction may still show a
// break/place locally until the next step/resume settles it.
//
// Mechanism (findings-tick-freeze-write-side.md,
// findings-tick-freeze-server-instance.md): setSimTimePause sets
// the sim Timer's mSteppingTick (Timer+0x28) to 0.0, so
// Timer::advanceTime returns mTicks=0 and the sim loop (incl.
// Level::tick) runs zero times. Writing mSteppingTick = 1.0f
// while frozen makes the next advanceTime run exactly one tick
// and drop back to 0.0. advanceTime runs BEFORE Minecraft::update
// in both loops, so a Step written in the detour lands on the
// following frame.
//
// Object chain: Minecraft* = *(ClientInstance+0x1e0) for the
// client; mSimTimer = *(Minecraft+0xf8), mRealTimer =
// *(Minecraft+0x100) on both instances. Before any call the
// module byte-verifies the pinned functions and sanity-checks the
// timers (mTicksPerSecond == 20, mSteppingTick -1 or >= 0). Only
// 1.26.71.01 pins the profile fields; other builds show the
// module but it stays inert (auto-OFF with a log line). On a
// remote multiplayer server there is no server instance in this
// process: capture times out and the module auto-OFFs.
//
// Resume is forced on module OFF, on eject/destruction (the
// destructor waits briefly for the server detour to apply it),
// and on world switch (LocalPlayer identity change while frozen
// -> resume + auto-OFF, so a stale freeze never leaks into the
// next world).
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
        // Minecraft::update hook (cached). False on unsupported
        // builds / signature mismatch: never call then.
        [[nodiscard]] bool verifyAndInstall();
        // Requests resume and (for eject) waits for the server
        // detour to apply it. Safe to call when not frozen.
        void resumeAndWait(const char* reason, int waitMs);

        bool permanentFailure_{false};
        bool verified_{false};
        bool freezeRequested_{false};
        bool waitingLogged_{false};
        void* frozenPlayer_{nullptr};
        int playerMismatchTicks_{0};
        std::uint64_t freezeStartMs_{0};
    };

} // namespace mc::modules
