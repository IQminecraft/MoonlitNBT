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
// There is NO heap-scan fallback any more (removed 2026-12-22, v1.1.0): on a
// build where the ClientInstance cannot be verified (1.26.63.01 has no
// ciVtable pinned) the LocalPlayer is simply unavailable instead of walking
// ~2.2 GB of heap for its vtable.
//
// AUTHORITATIVE (ServerPlayer) capture is likewise scan-free: the ctor hook
// captures it when injecting before world entry, and after entry the
// GameMode::useItemOn / attack / slot14 detours (suppress.cpp) plus the
// ItemUseOnActor dispatch detour (TickFreeze) hand the server-side Player
// to observeAuthoritativeCandidate() on the first block placement / entity
// attack / interact. Candidates must carry the exact ServerPlayer vtable
// and pass the same structural chain as a ctor capture.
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

    // Clears the cached player. Called when leaving a world, and by eject.
    void reset();

    // True when `p` plausibly points at a live ItemStack (readable, vtable inside
    // the game module, legal count byte).
    //
    // Kept internal to player.cpp: consumers use `isHeapItemStack` below, which is
    // the predicate that distinguishes a writable inventory stack from the game's
    // shared static empty stack.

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
    // This is the ONLY resolution path (no heap scan); builds where instance
    // cannot publish a verified CI (1.26.63.01) get no LocalPlayer.
    //
    // MUST run on the game thread: the CI slot is a game virtual.
    void observeClientInstancePlayer();


    // ------------------------------------------------------- authoritative
    //
    // The integrated server's Player (ServerPlayer). The CI slot's LocalPlayer
    // is a CLIENT COPY: writing it is visible until the next inventory update.
    // Only builds where the ServerPlayer ctor/vtable/inventory vtable are pinned
    // have this; elsewhere every accessor returns nullptr and the display path
    // is the only one.
    bool initializeAuthoritative();
    // Scan-free post-entry capture: a detour that received a Player*
    // (GameMode+0x08, ItemUseOnActor capture) offers it here. Published
    // only when the vtable is exactly ServerPlayer's and the structural
    // chain validates; client-side LocalPlayer candidates are ignored.
    void observeAuthoritativeCandidate(void* candidate,
                                       const char* source);
    // Same, from a GameMode* (player at +0x08, per the GameMode::attack
    // signature itself: mov rax,[rcx+8] / mov rcx,[rax+0x200]).
    void observeAuthoritativeGameMode(void* gameMode,
                                      const char* source);
    [[nodiscard]] bool authoritativeAvailable();
    [[nodiscard]] void* authoritativePlayer();
    // ItemStack in the authoritative inventory, same slot number as the display
    // side, or nullptr.
    [[nodiscard]] void* authoritativeInventoryItem(int slot);
    // The stack in the authoritative player's selected slot, or nullptr.
    [[nodiscard]] void* authoritativeSelectedItem();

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
