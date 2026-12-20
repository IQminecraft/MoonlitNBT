#pragma once
//
// Moonlit NBT Client - `.nbt save` / `.nbt load` without an SNBT parser
//
// Why this design
// ---------------
// Horion's `load` is:
//     item->fromTag(*Mojangson::parseTag(clipboard));
//     item->count = 64;
// so it needs the SNBT *parser*, which is not pinned for 1.26.63. But the
// practical purpose of save+load is "move the NBT of item A onto item B", and
// that can be done without ever round-tripping through text:
//
//   save: read the tag at ItemStack+0x10, render it to SNBT for DISPLAY with our
//         own writer (implemented and tested), and CLONE the game tag using the
//         game's own CompoundTag copy function so we own a live copy.
//
//   load: hand the retained clone to the game's item NBT reader
//         (ItemStack::fromTag) and set count = 64.
//
// So no parser, and no constructing a tag from scratch, are required.
//
#include <cstdint>
#include <optional>
#include <string>

#include "../nbt/tag.hpp"

namespace mc::transfer {

    // Every address below comes from the active version profile
    // (game_profile.hpp): itemFromTag, itemSetUserData, itemSave,
    // compoundCopy, tagCreate, putTag, listAdd and compoundTagVtable.
    //
    // The measured ABI of each one is documented in offline analysis notes,
    // offline analysis notes and offline analysis notes; only the addresses
    // move between builds.
    //
    // Reminders that the port must preserve:
    //   * `setUserData` takes OWNERSHIP of a `std::unique_ptr<CompoundTag>` slot
    //     (it nulls the slot and frees the old tag later), so hand it a clone.
    //   * `putTag` MOVES its value; never insert the same tag twice.
    //   * `Tag::create` takes the type in **dl** (rcx is the out slot).
    //   * `ItemStack::save` is not called; the client rebuilds the same keys.
    //
    // sizeof(CompoundTag) == 0x18 (vtable + pointer to the std::map header).
    constexpr std::size_t    kCompoundSize = 0x18;

    //                                                     tag-manager slots
    // `clone()` is vtable slot 9 and the scalar-deleting destructor is slot 0.
    // `putTag` MOVES its value, so a subtree that must appear in two places (or
    // that the caller wants to keep) has to be deep-copied with slot 9 first.
    constexpr int kTagSlotDtor  = 0;
    constexpr int kTagSlotClone = 9;

    // Type ids, matching the SDK order.
    constexpr int kTypeByte      = 1;
    constexpr int kTypeShort     = 2;
    constexpr int kTypeInt       = 3;
    constexpr int kTypeLong      = 4;
    constexpr int kTypeFloat     = 5;
    constexpr int kTypeDouble    = 6;
    constexpr int kTypeByteArray = 7;
    constexpr int kTypeString    = 8;
    constexpr int kTypeList      = 9;
    constexpr int kTypeCompound  = 10;
    constexpr int kTypeIntArray  = 11;

    struct Saved {
        bool        have{};
        std::string snbt;      // rendered at save time, for display
        std::size_t entries{};
        int         sourceCount{};
        bool        cloneOk{};      // the game-side clone verified against source
        std::string note;
    };

    // ---------------------------------------------------------------------
    // Capture-time operations
    //
    // These MUST be called from inside the ItemStack hook, because that is the
    // only place the ItemStack is guaranteed alive. Reading a saved
    // `ItemStack*` later does not work: the live log showed save() seeing
    // `tag=0x0` and then a tag whose id was not 10, i.e. the pointer had been
    // freed and the memory reused. The game builds and destroys ItemStacks
    // constantly (18,732 captures in a few seconds of normal play), so a stale
    // pointer is the norm, not the exception.
    // ---------------------------------------------------------------------

    // Saves the NBT of a LIVE ItemStack. Reads the game's CompoundTag into our
    // own tree immediately, renders SNBT from that copy for display, and keeps
    // the copy so `.nbt load` can apply it later when the source is long gone.
    // Returns false when the item has no NBT (a plain sword legitimately does
    // not).
    bool saveLive(void* liveItemStack);

    // Applies the saved tag to a LIVE ItemStack and forces count = 64.
    bool loadLive(void* liveItemStack, bool setCount64);

    // The retained tag from the last saveLive(), or null.
    [[nodiscard]] const nbt::Tag* pendingTag();

    // Renders the tag of `itemStack` and clones it. Must be called while the
    // ItemStack is alive (i.e. from inside the capture hook or immediately
    // after a capture).
    bool save(void* itemStack);

    // Applies the saved tag to `itemStack` and sets count = 64.
    bool load(void* itemStack, bool setCount64);

    [[nodiscard]] const Saved& saved();
    void clear();

    // True when the pinned game addresses look usable (inside the game module
    // and executable). Used to refuse operating outside the game.
    [[nodiscard]] bool available();

    // Allocates and constructs an EMPTY game CompoundTag with the game's own
    // allocator and map constructor, then verifies it renders as "{}".
    // The result becomes the pending tag for `.nbt load`.
    bool createEmpty();

    // The generation half of createEmpty(), extracted for callers that
    // need their own empty game CompoundTag (BlockNbtKeys hands one to
    // BlockActor::save). Returns a verified empty compound (getId 10,
    // renders "{}") or nullptr. No verified free path exists for game
    // tags, so the caller leaks it -- the same accepted design as the
    // retained clone above.
    [[nodiscard]] void* createEmptyCompound();

    // Applies an SNBT item compound (e.g. a file from `Minecrafts\NBT`) to
    // `itemStack` by building a REAL game CompoundTag and calling
    // `ItemStack::fromTag`, which is what replaces the item WHOLE (Name, Count,
    // Damage, WasPickedUp, tag, Block).
    //
    // The built tree is verified by reading it back with our own reader before it
    // is handed over, so a malformed build is refused instead of applied.
    bool loadFromSnbt(void* itemStack, const std::string& snbt, std::string* note);

} // namespace mc::transfer
