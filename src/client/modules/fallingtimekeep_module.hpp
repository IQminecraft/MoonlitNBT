#pragma once
//
// Moonlit Client - FallingTimeKeep module (World)
// -----------------------------------------------
// Keeps falling_block entities from timing out: the vanilla
// per-entity falling tick deletes a falling block that has
// not landed once its Time counter reaches 601 ticks, and
// also once Time >= 101 while below the dimension floor.
// Falling, landing and block placement themselves are left
// completely alone.
//
// Hook: the falling_block entity tick
//   void tick(FallingBlockActor* this, void* arg2)
//   1.26.71.01 RVA 0x51f3600 / 1.26.70.03 RVA 0x51ce150
// (rcx = this, rdx = arg2, kept in r12; the delete path calls
// arg2 vtable+0x10). While ON, the detour writes 0 to the
// Time dword (this+0x3f4) before calling the original, so
// the original's own inc makes it 1 and neither the 601 nor
// the 101 threshold can ever be reached. Everything else in
// the tick -- gravity, movement, landing test, placement,
// item drop on placement failure, landed cleanup -- runs
// exactly as vanilla. Turning the module OFF simply lets
// Time count up again from ~1; there is no catch-up delete.
//
// Why not pin some predicate to false/true (the original
// question)? The only boolean gates in this tick are the
// early returns AFTER the Time inc, gravity and movement:
//   [this+0x200] (Level) vtable+0x9e8 == true -> return
//     (71: call at +0x261, test al, jne epilogue; client-side
//     check -- on the integrated server it is already false,
//     which is exactly the side where the timeout runs, so
//     forcing false changes nothing there, and forcing false
//     on the client copy would make the client run landing /
//     placement / timeout locally. Forcing true instead
//     skips landing AND placement AND the timeout: the block
//     keeps falling/moving every tick but never places, and
//     Time keeps counting, so it would delete immediately
//     when the gate is released.)
//   byte [this+0x299] != 0 -> return
//     (the Actor removed flag; setting it has side effects
//     all over Actor handling, and it is likewise after the
//     inc, so Time would still grow.)
// Neither gives "fall and land normally, only no timeout";
// resetting Time in the detour does.
//
// Side effects to know: a falling block that can never land
// (over void / below the floor) now falls forever instead of
// despawning, and a saved entity's Time byte reads ~1. On a
// remote multiplayer server only the client copy is reset;
// the authoritative server entity still times out. In a
// local world the integrated server runs in this process, so
// both copies are covered. TickFreeze still wins: it gates
// the whole FallingBlockNormalTickSystem, so this tick is
// not called at all while frozen.
//
// Only 1.26.70.03 / 1.26.71.01 pin the address (identical
// 72-byte prologue, unique in both images, plus the inc /
// cmp 601 / cmp 101 sites at the same offsets from the
// entry); other builds have profile.fallingBlockTick == 0
// and the module auto-OFFs. Default OFF. Findings:
// findings-falling-block-time-keep.md (70 analysis:
// mcwin/falling-block-time.md).
//
#include "module.hpp"

namespace mc::modules {

    class FallingTimeKeep : public IModule {
    public:
        FallingTimeKeep();
        ~FallingTimeKeep() override;

        void onEnable() override;
        void onDisable() override;
    };

} // namespace mc::modules
