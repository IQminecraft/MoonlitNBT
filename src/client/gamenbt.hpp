#pragma once
//
// Moonlit NBT Client - reader/writer for the game's LIVE NBT objects
//
// All offsets here were derived by disassembling the 1.26.63.01 binary; see
// docs/compound_layout.md and docs/itemstack_layout.md for the evidence.
//
// Every access goes through a guarded read, so a stale or bogus pointer is a
// skipped field rather than a crash.
//
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <utility>

#include "../nbt/tag.hpp"

namespace mc::gamenbt {

    // All CompoundTag / ListTag / ItemStack layout offsets come from the active
    // version profile (game_profile.hpp): compoundMapHeader, mapHeaderRoot,
    // nodeLeft/Parent/Right/Color/Key/Value/Stride, listElemType/First/End,
    // itemUserData/itemCount/itemWasPickedUp and tagPayload.
    //
    // Measured evidence: docs/compound_layout.md and docs/itemstack_layout.md.

    // ------------------------------------------------------------- reader
    struct ReadLimits {
        int         maxDepth    = 32;
        std::size_t maxElements = 4096;
        std::size_t maxString   = 4096;
    };

    // Converts a live game Tag* into our own tag tree.
    // Returns nullptr when `tag` is not a readable Tag.
    [[nodiscard]] nbt::TagPtr readTag(const void* tag, const ReadLimits& limits = {});

    // Converts a live game CompoundTag* into our own compound.
    [[nodiscard]] nbt::TagPtr readCompound(const void* compound,
                                           const ReadLimits& limits = {});

    // Serializes a live Tag* directly to SNBT (no intermediate tree).
    [[nodiscard]] std::optional<std::string> tagToSnbt(const void* tag,
                                                       const ReadLimits& limits = {});

    // Reads the FIRST enchantment of a live tag: {ench:[{id:9s,lvl:5s}]} -> 9/5.
    //
    // This exists because the item list needs the enchantment for its LABEL, and
    // serializing the whole tag with `tagToSnbt` costs ~65 ms per call on this
    // build (175 tagged entries = 11.4 s of a 14 s list build). Reading the two
    // shorts walks the tag directly instead.
    [[nodiscard]] bool firstEnchantmentOf(const void* tag, int* outId, int* outLvl);

    // ------------------------------------------------------------ helpers
    // Reads the TagType id of a live tag via vtable slot 25.
    [[nodiscard]] int tagTypeId(const void* tag) noexcept;

    // Reads an MSVC std::string that STARTS at `at`
    // (16-byte SSO buffer, size at +0x10, capacity at +0x18).
    bool readStdString(const void* at, std::string& out, std::size_t maxLen);

    // Reads the key std::string of an RB node (the string sits at node + 0x20).
    bool readNodeKey(const void* node, std::string& out, std::size_t maxLen);

    // True when `node` is the tree's nil/end sentinel.
    [[nodiscard]] bool nodeIsNil(const void* node) noexcept;

    // Iterates a compound's entries in key order, calling back with (key, tag).
    // This is a real in-order tree walk, so the order matches std::map.
    // Defined inline so any callable type works without explicit instantiation.
    void forEachEntryImpl(const void* compound,
                          const std::function<void(const std::string&, const void*)>& fn,
                          std::size_t maxEntries);

    template <typename Fn>
    void forEachEntry(const void* compound, Fn&& fn, std::size_t maxEntries = 4096) {
        forEachEntryImpl(compound,
                         std::function<void(const std::string&, const void*)>(
                             std::forward<Fn>(fn)),
                         maxEntries);
    }

    // Diagnostics: describes what was found at a candidate CompoundTag.
    [[nodiscard]] std::string describeCompound(const void* compound);

    // Number of top-level entries in a live CompoundTag. Cheap: it reads the
    // map size, falling back to a tree walk if that looks wrong. Returns 0 for a
    // null pointer or a non-compound.
    [[nodiscard]] std::size_t entryCount(const void* compound) noexcept;

    // Per-child diagnostic for the "keys read but entries==0" failure.
    //
    // The tree walk can report real keys while conversion rejects every child,
    // which means the child Tag pointers are not resolving through the slot
    // `tagIdOf` probes. This reports, for each child: the pointer, its vtable,
    // the raw bytes of the `getId` thunk at BOTH known slots, and the id each
    // slot decodes to. That distinguishes "wrong slot" from "not a Tag at all".
    [[nodiscard]] std::string describeChildren(const void* compound, int maxChildren);

} // namespace mc::gamenbt
