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
// HOW THEY ARE USED: the hooks are INSTALLED once. useItemOn / attack /
// slot14 stay ENABLED (BlockPlaced source and the scan-free ServerPlayer
// capture path, v1.1.0; their register ABI is verified and forwarded
// verbatim, and they suppress themselves while a UI is open). The rest
// are enabled only while a UI is open and disabled again the moment it
// closes, so those detours never have to call the original.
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

    // TickFreeze useItemOn queue (2026-12-21): the useItemOn
    // hook is always enabled (BlockPlaced source), so a
    // second MinHook on the same target cannot be created.
    // Instead TickFreeze registers a gate here: returning
    // true swallows the call (out=0) because it was queued
    // for step/resume. Block items and empty-hand interact
    // are decided by the gate, not here.
    struct UseItemOnInfo {
        void* gameMode;
        void* itemStack;
        std::int32_t pos[3];
        std::uint8_t face;
        float hitPos[3];
        std::uint8_t hand;
        const void* block;
        std::uint8_t isFirst;
        bool isBlockItem;
        const char* itemId;  // valid only during the call
    };
    using UseItemOnGate = bool (*)(const UseItemOnInfo& info);
    void setUseItemOnGate(UseItemOnGate gate);
    [[nodiscard]] bool useItemOnAvailable();
    // Calls the original GameMode::useItemOn (trampoline,
    // bypassing the detour/gate) for queued replay.
    // Returns the out-result success bit.
    bool replayUseItemOn(void* gameMode, void* itemStack,
                         const std::int32_t pos[3],
                         std::uint8_t face, const float hitPos[3],
                         std::uint8_t hand, const void* block);

} // namespace mc::suppress
