#pragma once
//
// Moonlit NBT Client - the game's ClientInstance, captured from the UI context
//
// WHY THIS EXISTS
// ---------------
// GuiData used to be located with an incremental heap walk (gamechat.cpp);
// on builds where it never produced a hit it kept restarting and burned
// frames while the player was in a world. The UI context
// constructor already receives the ClientInstance (`ctx+0x08` points at the
// same object), and ClientInstance owns GuiData in a shared_ptr:
//
//     ClientInstance + 0x678   shared_ptr<GuiData>::get() (retail; Education +0x648)
//     ClientInstance + 0x680   its control block (Education +0x650)
//
// This module is the ONE place that remembers the instance, validates it and
// turns a profile slot into a call, so the chat output, the cursor bridge and
// the LocalPlayer lookup agree on what was validated.
//
// TRUST LEVELS
// ------------
// 1.26.63.01 has no ciVtable pinned, so the only shape check available there is
// "the grab/release slots hold executable, different functions". That is enough
// to call those two slots (the cursor), but it must NOT be used to read GuiData
// or to hand out a LocalPlayer:
//
//     Trust::cursor  identity unproven, grab/release slots validated only
//     Trust::full    primary vtable matches the profile (GuiData/LocalPlayer OK)
//
// A build with ciVtable == 0 never reaches Trust::full and every data accessor
// returns nullptr.
//
// ATOMICITY (P1-1)
// ----------------
// The pointer and its trust are published TOGETHER, with a generation counter
// (instance_state.hpp). Every reader takes ONE snapshot() and uses only that
// pair; it never checks trust and then loads the pointer again. `generation`
// changes on every publish/invalidate so consumers can drop their caches.
//
#include <cstdint>
#include <string>

#include "instance_state.hpp"

namespace mc::instance {

    // Reads `ctx + 0x08` and publishes the ClientInstance if it validates.
    // Called from the UI-context constructor detour (game thread).
    // `worldContext` is false for menu/title-screen contexts (P1-8).
    bool observeContext(void* ctx, bool worldContext = true);

    // Validates `ci` against the active profile and publishes it.
    //
    // Revalidates EVEN WHEN THE POINTER IS UNCHANGED: after an address reuse a
    // new object can appear at the same address. A failed validation invalidates
    // whatever was published (a world switch destroyed the old instance).
    //
    // `worldContext` false marks a menu/title-screen context: such a candidate
    // is ignored when a different instance is already published, so a menu
    // cannot replace (or invalidate) the world instance. It is still published
    // when nothing is known yet, but marked NOT in-world, and the data accessors
    // below refuse it.
    bool observe(void* ci, bool worldContext = true);

    // The published pair, taken in one lock. This is the accessor every consumer
    // should use.
    [[nodiscard]] Snapshot snapshot();

    // Convenience: snapshot().trust.
    [[nodiscard]] Trust trust();

    // The published pointer WITHOUT a trust guarantee. Kept for diagnostics and
    // for the cursor path, which is allowed at Trust::cursor; data consumers
    // must use snapshot().
    [[nodiscard]] void* clientInstance();

    // GuiData owned by the published instance, or nullptr. Requires Trust::full
    // AND an in-world publication (P1-8).
    //
    // Read directly from the shared_ptr member instead of calling the
    // `NonOwnerPointer<GuiData>` getter: the getter returns a 24-byte object that
    // owns a reference, and its release path has not been proven from this DLL.
    // The member pointer is validated by the GuiData primary vtable on every call.
    [[nodiscard]] void* guiData();

    // The same GuiData, for UI METRICS only: requires Trust::full and the
    // GuiData vtable check, but NOT an in-world publication. The main menu
    // has a ClientInstance (published marked not-in-world, P1-8) and its
    // GuiData already carries the real GUI scale / scaled size; without
    // reading it the menu button had to guess the scale from the client
    // area, and whenever the player's GUI-scale setting differed from
    // that guess the drawn button and its hit rectangle disagreed (the
    // 2026-12-19 "当たり判定おかしい" report). This accessor must not be
    // used for chat/LocalPlayer: those keep the in-world requirement.
    [[nodiscard]] void* guiDataForMetrics();

    // LocalPlayer from CI slot 31 (Education) / 13 (retail), or nullptr.
    // Requires Trust::full and an in-world publication.
    [[nodiscard]] void* localPlayer();

    // Slot targets, for the grab-suppression hook. nullptr when unpinned.
    [[nodiscard]] void* grabFunction();
    [[nodiscard]] void* releaseFunction();

    // Calls the pinned slot on the published instance. Returns false when the
    // slot is not pinned or its target is not executable code. Allowed at
    // Trust::cursor (this is exactly what that level is for).
    bool grab();
    bool release();

    // Forgets the instance (world switch / eject) and advances the generation.
    void reset();

} // namespace mc::instance
