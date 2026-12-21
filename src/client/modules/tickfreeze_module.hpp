#pragma once
//
// Moonlit Client - TickFreeze module (World, prototype)
// -----------------------------------------------------
// Freezes the simulation tick and steps it one tick at a time, for
// redstone / mob behaviour inspection. Default OFF; ON freezes,
// OFF resumes. The "Step" action in the settings advances exactly
// one tick while frozen.
//
// Mechanism (findings-tick-freeze-write-side.md, 1.26.71.01):
// the lever is the game's own pause path,
// Minecraft::setSimTimePause(bool) (RVA 0x1e576f0). It sets the sim
// Timer's mSteppingTick (Timer+0x28) to 0.0, so Timer::advanceTime
// returns mTicks=0 every frame and the sim loop in Minecraft::update
// runs zero times; rendering and menus keep going. Writing
// mSteppingTick = 1.0f while frozen makes the next advanceTime run
// exactly one tick and drop back to 0.0 (auto-refreeze). Resume is
// setSimTimePause(false). isSimTimePaused (RVA 0x1e57b70) is
// mSteppingTick >= 0.
//
// NOT mSimTicks: that byte is only the variable-tick rate-group
// label (constants 1/2/4/20 written by the "Set Tick Rate" systems);
// zeroing it does not stop the sim.
//
// Object chain: Minecraft* = *(ClientInstance+0x1e0),
// mSimTimer = *(Minecraft+0xf8), mRealTimer = *(Minecraft+0x100).
// Before any call the module verifies the pinned function bytes
// against the findings signatures AND sanity-checks the timers
// (mTicksPerSecond == 20, mSteppingTick -1 or >= 0); on mismatch it
// refuses to call and switches itself off. Only 1.26.71.01 pins the
// profile fields; other builds show the module but it stays inert
// (auto-OFF with a log line).
//
// The official pause menu uses the same path, so closing it while
// frozen unpauses the sim; onTick monitors isSimTimePaused and
// re-applies the freeze (logged). Resume is forced on module OFF,
// on eject/destruction (destructor), and when a world switch is
// detected (LocalPlayer identity change while frozen -> resume +
// auto-OFF, so a stale freeze never leaks into the next world).
// onTick is scene-render driven, so it does not run on the main
// menu; the menu-side OFF toggle and the destructor cover that side.
//
#include "module.hpp"

#include <atomic>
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
        // Byte-verifies the two pinned functions (cached). False on
        // unsupported builds / signature mismatch: never call then.
        [[nodiscard]] bool verifyFunctions();
        // Applies the freeze if a world is loaded. Returns false
        // when it cannot (no world yet = retry next tick; permanent
        // failure sets permanentFailure_).
        bool applyFreeze();
        // Resumes if frozen. Safe to call when not frozen.
        void resume(const char* reason);

        std::atomic<int> pendingSteps_{0};  // Step clicks queued by UI
        bool frozen_{false};
        bool permanentFailure_{false};
        bool verified_{false};
        bool waitingLogged_{false};
        bool stepAwaiting_{false};  // wrote 1.0, waiting for 0.0 back
        void* frozenMinecraft_{nullptr};
        void* frozenSimTimer_{nullptr};
        void* frozenPlayer_{nullptr};
        int playerMismatchTicks_{0};
        int stepCount_{0};
        int reapplyCount_{0};
        int reapplyInWindow_{0};
        std::uint64_t reapplyWindowStartMs_{0};
    };

} // namespace mc::modules
