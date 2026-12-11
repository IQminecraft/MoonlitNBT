#pragma once
//
// Moonlit NBT Client - locate the live ItemStack and snapshot its NBT
//
// Why this module exists
// ---------------------
// `ItemStack::setUserData` is NOT virtual (verified: no vtable entry anywhere in
// .rdata), and scanning the heap for a vtable *value* matches unrelated data.
// The reliable way to obtain a real ItemStack is to let the game create one and
// observe it.
//
// We inline-hook two functions that provably receive/own an ItemStack*:
//
//   0x141ACBF40  ItemStack constructor   rcx = the new ItemStack*
//   0x141ACC130  ItemStack::setUserData  rcx = the ItemStack*
//
// ItemStacks are extremely short-lived, so the hook renders the NBT to a string
// IMMEDIATELY rather than storing the pointer. Storing the pointer and reading
// it later produced garbage in the live game (count=218, invalid tag pointer)
// because the memory had already been reused.
//
// Hooks are installed on demand and removed afterwards, so the game never runs
// with a detour unless the user asked for one.
//
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace mc::item {

    // All addresses and structure offsets for ItemStack come from the active
    // version profile (game_profile.hpp):
    //   itemCtor / itemSetUserData / itemCopy / itemFromTag / itemIdentifier
    //   itemStackVtable, itemWeak / itemUserData / itemAux / itemCount /
    //   itemWasPickedUp / itemStackSize
    // They differ between 1.26.63.01 and 1.26.70.03, so nothing is hard-coded
    // here any more.

    struct Snapshot {
        void*  itemStack{};
        void*  tag{};
        int    count{};
        int    capturedHits{};
        std::size_t capturedSnapshots{};
        bool   hooked{};
        std::string note;
    };

    // One item whose NBT was captured while it was alive.
    struct CapturedItemInfo {
        void*       itemStack{};
        int         count{};
        std::size_t entries{};
        std::string snbt;     // rendered at capture time
        std::string keys;     // top-level key summary
    };

    bool startCapture(int maxHits = 1000000);
    void stopCapture();

    // ---------------------------------------------------------- live actions
    //
    // Save / load have to run INSIDE the hook, on the ItemStack the game just
    // handed us, because that is the only moment the object is guaranteed
    // alive. Reading a stored `ItemStack*` later gave `tag=0x0` and then a
    // pointer whose tag id was not 10 -- i.e. memory the game had already
    // reused. The game builds and destroys thousands of ItemStacks per second.
    //
    // The action runs on the NEXT capture whose NBT has at least one entry, so
    // the player picks the item up again (or switches to it) and the operation
    // happens on a real, live item.
    enum class LiveAction {
        None,
        Save,   // read the item's NBT and retain it
        Load,   // apply the retained NBT to the item and set count = 64
    };

    // Requests an action. Returns false when no saved tag exists for Load.
    bool requestSave();
    bool requestLoad();

    // True while an action is still waiting for a suitable capture.
    [[nodiscard]] bool actionPending();

    // Arms the post-request mode: while armed, EVERY captured ItemStack that has
    // NBT is also remembered as the "current" item, and a request is consumed on
    // the first one seen. Called by startCapture.
    void setAutoApplyOnCapture(bool on);

    [[nodiscard]] std::size_t lastSavedEntryCount();
    [[nodiscard]] const std::string& lastActionNote();

    // Runs `fn(ctx)` on a GAME thread, via the capture hooks.
    //
    // Needed because some game functions touch the game CRT's THREAD-LOCAL state
    // (a `gs:[0x58]` -> module slot -> initialised-flag + registry). Calling them
    // from our own worker thread faults: that is exactly how `ItemStack::fromTag`
    // killed the process twice, even though its ABI was right and the compound
    // handed to it verified byte for byte.
    //
    // Installs the capture hooks when they are not up yet. Returns false when the
    // hooks could not be installed or the callback did not run in time.
    bool runOnGameThread(void (*fn)(void* ctx), void* ctx, int timeoutMs);

    // The UNHOOKED `ItemStack::fromTag` (the trampoline), or null when the hook
    // is not installed. Needed because applying saved NBT runs from inside the
    // capture hook, and calling the hooked address from there would recurse
    // straight back into the detour.
    [[nodiscard]] void* originalFromTag();

    [[nodiscard]] bool capturing();
    [[nodiscard]] int  capturedHits();
    // How many distinct NBT-bearing items were snapshotted.
    [[nodiscard]] std::size_t capturedCount();

    [[nodiscard]] void* lastItemStack();
    [[nodiscard]] std::vector<void*> recentItemStacks(std::size_t maxCount = 32);

    // The captured item with the most top-level NBT entries.
    [[nodiscard]] std::optional<CapturedItemInfo> bestCaptured();
    [[nodiscard]] std::vector<CapturedItemInfo> allCaptured();
    [[nodiscard]] void* bestItemStack();

    // Remembers which ItemStack `.nbt save` used, so `.nbt load` can target a
    // DIFFERENT item (the one held now).
    void markSaved(void* itemStack);

    // Most recent capture that is not the saved one.
    [[nodiscard]] void* mostRecentOther();

    [[nodiscard]] std::size_t tagEntryCount(void* itemStack);

    [[nodiscard]] Snapshot snapshot();
    [[nodiscard]] std::string describe(void* itemStack);

    // Reads the ItemStack's tag pointer and count directly. Only safe while the
    // object is alive (i.e. inside the hook).
    [[nodiscard]] void* tagOf(void* itemStack);
    [[nodiscard]] int   countOf(void* itemStack);
    // The `aux` / data value (a `short` at +0x20). This is the `Damage` field in
    // the saved NBT, and it exists on EVERY item, not just NBT-bearing ones.
    [[nodiscard]] int   auxOf(void* itemStack);

    // `wasPickedUp` (uint8 at +0x25), the `WasPickedUp` field in the saved NBT.
    [[nodiscard]] int   wasPickedUpOf(void* itemStack);

    // The item identifier, e.g. "minecraft:diamond_sword", as the game itself
    // reports it. This is the `Name` field of the saved NBT.
    //
    // Read by calling the same helper `ItemStack::save` calls, with the same
    // arguments, into an MSVC-layout `std::string` buffer. It cannot be derived
    // from the tag, because a plain item has no tag at all -- which is exactly
    // why Horion's save works for plain items and a tag-only reader does not.
    [[nodiscard]] std::string nameOf(void* itemStack);

    [[nodiscard]] bool looksLikeItemStack(const void* p);

} // namespace mc::item
