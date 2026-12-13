#pragma once
//
// Moonlit NBT Client - the game's ClientInstance, captured from the UI context
//
// WHY THIS EXISTS
// ---------------
// Retail builds locate GuiData with an incremental heap walk (gamechat.cpp).
// On Minecraft Education 1.26.34.0 that walk never produces a hit, so it kept
// restarting and burned frames while the player was in a world. The UI context
// constructor already receives the ClientInstance (`ctx+0x08` points at the
// same object), and ClientInstance owns GuiData in a shared_ptr:
//
//     ClientInstance + 0x648   shared_ptr<GuiData>::get()
//     ClientInstance + 0x650   its control block
//
// The address is therefore known without searching. This module is the ONE
// place that remembers the instance, validates it and turns a profile slot into
// a call, so the chat output, the cursor bridge and the LocalPlayer lookup
// agree on what was validated.
//
// TRUST LEVELS (why "we saw an object" is not enough)
// ---------------------------------------------------
// 1.26.63.01 has no ciVtable pinned, so the only shape check available there is
// "the grab/release slots hold executable, different functions". That is enough
// to call those two slots (the cursor), but it must NOT be used to read GuiData
// or to hand out a LocalPlayer: a wrong object would be trusted. The instance
// therefore carries the level it was accepted at:
//
//     Trust::cursor  identity unproven, grab/release slots validated only
//     Trust::full    primary vtable matches the profile (GuiData/LocalPlayer OK)
//
// ALL addresses come from game::P(); a build with ciVtable == 0 never reaches
// Trust::full and every data accessor returns nullptr.
//
#include <cstdint>
#include <string>

namespace mc::instance {

    enum class Trust {
        none,    // nothing published
        cursor,  // slot shape only (cursor grab/release)
        full,    // ClientInstance vtable matches the profile
    };

    // Human-readable form for logs.
    [[nodiscard]] const char* trustName(Trust t);

    // Reads `ctx + 0x08` and publishes the ClientInstance if it validates.
    // Called from the UI-context constructor detour (game thread).
    bool observeContext(void* ctx);

    // Validates `ci` against the active profile and publishes it.
    // Validation is a vtable compare (ciVtable) plus, when pinned, the
    // grab/release slot shape; it never calls a game function.
    bool observe(void* ci);

    // What the published instance was accepted as. Trust::none when unpublished.
    [[nodiscard]] Trust trust();

    // The published instance, or nullptr.
    [[nodiscard]] void* clientInstance();

    // GuiData owned by the published instance, or nullptr.
    //
    // Requires Trust::full. Read directly from the shared_ptr member instead of
    // calling the `NonOwnerPointer<GuiData>` getter: the getter returns a
    // 24-byte object that owns a reference, and its release path has not been
    // proven from this DLL. The member pointer is stable for the lifetime of
    // the instance and is validated by the GuiData primary vtable on every call.
    [[nodiscard]] void* guiData();

    // LocalPlayer from CI slot 31 (Education) / 13 (retail), or nullptr.
    // Requires Trust::full.
    [[nodiscard]] void* localPlayer();

    // Slot targets, for the grab-suppression hook. nullptr when unpinned.
    [[nodiscard]] void* grabFunction();
    [[nodiscard]] void* releaseFunction();

    // Calls the pinned slot on the published instance. Returns false when the
    // slot is not pinned or its target is not executable code. Allowed at
    // Trust::cursor (this is exactly what that level is for).
    bool grab();
    bool release();

    // Forgets the instance (world switch / eject).
    void reset();

} // namespace mc::instance
