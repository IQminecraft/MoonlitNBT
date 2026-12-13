#pragma once
//
// Moonlit NBT Client - the AUTHORITATIVE held ItemStack
//
// WHY THIS EXISTS
// ---------------
// `.nbt save` works, so the reader and SNBT writer are correct. `.nbt load`
// attaches NBT to a game object successfully (`ItemStack::setUserData` moves the
// tag in and `item+0x10` changes), yet re-saving the same item shows the old NBT.
//
// Measured cause: the object reached from a hook is a TRANSIENT copy. The game
// refills it from the inventory, so a write to it is discarded:
//
//     saveLive: item=0xeed5cfd0a0      <- the SAME address on every save
//     [copy] dst=0x3e2876b4a50 src=0x3e286324ce0
//     loadLive: item=0x3e286324ce0     <- a different object entirely
//
// The fix is to stop writing to whatever a hook handed us and instead write to the
// ItemStack the PLAYER actually holds. `LocalPlayer::getSelectedItem` provides
// exactly that, and Horion uses the same route:
//
//     C_ItemStack* item = g_Data.getLocalPlayer()->getSelectedItem();
//
// FINDING THE PLAYER
// ------------------
// PRIMARY: ClientInstance slot 13 (retail) / 31 (Education) returns the live
// LocalPlayer. The render thread reads it every frame (observeClientInstancePlayer)
// and publishes it here, so a verified build needs no search at all.
//
// FALLBACK: `getSelectedItem` sits at slot 77 of two known LocalPlayer vtables,
// so on a build where the ClientInstance cannot be verified (1.26.63.01 has no
// ciVtable pinned) the player is found by SCANNING the heap for an object whose
// first qword is one of those vtables. The scan is rate-limited (a failed scan
// is not retried for kScanRetryMs) and the candidate is validated before use
// (its vtable must read back and calling slot 77 must return an ItemStack).
//
#include <cstdint>
#include <string>
#include <vector>

namespace mc::player {

    // Locates the live LocalPlayer and returns the selected ItemStack*.
    //
    // Returns nullptr when the player cannot be found (not in a world yet) or the
    // call did not produce an ItemStack. Never throws.
    //
    // The result is cached only for the current frame-ish window; callers should
    // treat it as valid at the moment of the call and not hold it indefinitely.
    [[nodiscard]] void* selectedItem();

    // The player object found by the last successful lookup, or nullptr.
    [[nodiscard]] void* localPlayer();

    // Clears the cached player. Called when leaving a world, and by eject.
    void reset();

    // True when the vtable chain was verified for this build (slot 77 is an
    // accessor and both vtables are inside the module).
    [[nodiscard]] bool available();

    // True when `p` plausibly points at a live ItemStack (readable, vtable inside
    // the game module, legal count byte).
    //
    // Every consumer of `selectedItem()` must call this before treating the
    // pointer as an ItemStack. That is not paranoia: `findPlayer` once returned
    // the PLAYER object by mistake, and handing it to the NBT writer killed the
    // game process outright (`saveLive` read the player's fields as an
    // ItemStack). A falsy check turns that class of mistake into a message.
    [[nodiscard]] bool isItemStack(const void* p);

    // True when `p` is an ItemStack that BELONGS TO THE INVENTORY, i.e. it is
    // heap-allocated.
    //
    // `getSelectedItem` returns the game's static empty stack (inside .data) when
    // the hand is empty. That object passes `isItemStack`, but it is shared by
    // the whole process: writing NBT into it would corrupt a global. Callers must
    // therefore use THIS predicate before reading or writing, and report "手に
    // アイテムを持っていません" instead of pretending the operation worked.
    [[nodiscard]] bool isHeapItemStack(const void* p);

    // ------------------------------------------------------------- HUD helpers
    //
    // World position of the cached LocalPlayer. Returns false when the player or
    // the position chain is not available for this build (the HUD then prints
    // "--" instead of inventing coordinates).
    bool worldPosition(float& x, float& y, float& z);

    // Names of the four armour pieces (head, chest, legs, feet) from the game's
    // inventory, empty strings omitted. The icon path is not identified for
    // 1.26.70.3, so the HUD draws these names as text (documented TODO).
    [[nodiscard]] std::vector<std::string> armorNames();

    // ----------------------------------------------------------- diagnostics
    //
    // Feeds the LocalPlayer cache from the ClientInstance slot (game thread).
    // This is the PRIMARY resolution path now; the heap scan in selectedItem()
    // is the fallback for builds where instance cannot publish a verified CI
    // (1.26.63.01) or before the first world frame.
    //
    // MUST run on the game thread: the CI slot is a game virtual.
    void observeClientInstancePlayer();

    // ------------------------------------------------------------- inventory
    //
    // One inventory slot's ItemStack (null when the slot is unreadable). The chain
    // is verified in offline analysis notes; the call is a GAME virtual
    // call, so the give path (worker thread) is the only intended caller.
    [[nodiscard]] void* inventoryItem(int slot);

    // First EMPTY main-inventory slot (0..35, hotbar first), or -1. An empty stack
    // has no item, which is what "put it where /give would" means.
    [[nodiscard]] int findEmptyInventorySlot();

} // namespace mc::player
