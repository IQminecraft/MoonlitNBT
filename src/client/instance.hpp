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
// place that remembers the instance and turns a profile slot into a call, so
// the chat output and the cursor bridge agree on what was validated.
//
// ALL addresses come from game::P(); a build with ciVtable == 0 simply never
// publishes an instance, and every accessor returns nullptr.
//
#include <cstdint>
#include <string>

namespace mc::instance {

    // Reads `ctx + 0x08` and publishes the ClientInstance if it validates.
    // Called from the UI-context constructor detour (game thread).
    bool observeContext(void* ctx);

    // Validates `ci` against the active profile and publishes it.
    // Validation is a vtable compare (ciVtable) plus the grab/release slots
    // when they are pinned; it never calls a game function.
    bool observe(void* ci);

    // The published instance, or nullptr.
    [[nodiscard]] void* clientInstance();

    // GuiData owned by the published instance, or nullptr.
    //
    // Read directly from the shared_ptr member instead of calling the
    // `NonOwnerPointer<GuiData>` getter: the getter returns a 24-byte object
    // that owns a reference, and its release path has not been proven from
    // this DLL. The member pointer is stable for the lifetime of the instance
    // and is validated by the GuiData primary vtable on every call.
    [[nodiscard]] void* guiData();

    // LocalPlayer from CI slot 31 (Education) / 13 (retail), or nullptr.
    [[nodiscard]] void* localPlayer();

    // Slot targets, for the grab-suppression hook. nullptr when unpinned.
    [[nodiscard]] void* grabFunction();
    [[nodiscard]] void* releaseFunction();

    // Calls the pinned slot on the published instance. Returns false when the
    // slot is not pinned or its target is not executable code.
    bool grab();
    bool release();
    bool refocus();

    // Forgets the instance (world switch / eject).
    void reset();

    // Log-friendly description of what was captured.
    [[nodiscard]] std::string status();

} // namespace mc::instance
