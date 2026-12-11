#pragma once
//
// Moonlit Client - game-side input suppression while one of our UIs is open
// -------------------------------------------------------------------------
// Releasing the mouse (slot 281) only frees the cursor; the game keeps receiving
// the button and wheel through its own input path, so the player punched and the
// hotbar scrolled. Swallowing window messages and unregistering raw input did not
// help: the wheel in particular is read from the GameInput device poll, and the
// attack comes from the GameMode layer.
//
// The analysis of 1.26.70.3 identified the four functions that matter:
//
//   GameMode::attack            0x3a75300  builds+sends the ItemUseOnActor
//                                          transaction (this is the attack packet)
//   GameMode::slot14            0x3a745f0  the other attack/interact body
//   Player::swing               0x35adf30  the arm animation + swing event
//   moveHotbarSelection         0x20df970  the ONLY hotbar change driven by the
//                                          mouse wheel
//
// HOW THEY ARE USED: the hooks are INSTALLED once and stay DISABLED. They are
// enabled only while a UI is open and disabled again the moment it closes
// (MinHook restores the original prologue). That way a detour never has to call
// the original -- which matters because the exact argument lists of these
// functions are only approximately known, and calling one with a wrong signature
// would corrupt the game.
//
#include <cstdint>

namespace mc::suppress {

    // Resolves the signatures and installs the (disabled) hooks. Safe to call
    // more than once. Returns true when at least the attack hook is installed.
    bool install();

    // Enables/disables the hooks. Called every frame with the UI state; the
    // transition is the only thing that does work.
    void setActive(bool on);
    [[nodiscard]] bool active();

    // How many calls were suppressed since the last `takeBlockedCount()`.
    [[nodiscard]] std::uint64_t takeBlockedCount();

    // Removes the hooks (eject). MUST run before the module is unloaded.
    void remove();

} // namespace mc::suppress
