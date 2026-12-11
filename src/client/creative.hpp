#pragma once
//
// Moonlit Client - the game's CREATIVE item list (variants included)
// -----------------------------------------------------------------
// The item browser used to enumerate `ItemRegistry`, which has one entry per
// item and therefore cannot show the furniture/wood, potion, enchanted-book
// variants the creative screen offers. Those live in the creative list owner,
// which the CreativeContent packet rebuilds from scratch.
//
// LAYOUT (1.26.70.3, static analysis; see the prompt):
//
//   registry + 0x428               -> owner (lazily created)
//   owner    + 0x18 / 0x20 / 0x28  -> vector<ItemEntry> begin/end/cap, stride 0xB0
//   ItemEntry + 0x20               -> int   group index
//   ItemEntry + 0x28               -> ItemStack (0x80 bytes, aux + tag included)
//
// THREADING: `read()` calls the game's own ItemStack save helper (nameOf), so it
// MUST run on the render (game) thread -- exactly where ItemList::onRenderPost
// already calls it.
//
// LIFETIME: nothing from inside the owner may be kept. The packet rebuilds the
// vector, so `read()` extracts PLAIN DATA (strings, aux, group index) in the same
// call and verifies afterwards that the owner did not change while it was being
// read. A half-rebuilt list is never returned as `ok`.
//
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace mc::creative {

    struct Variant {
        std::string   id;       // "minecraft:oak_fence"
        std::string   tagSnbt;  // full SNBT, only filled on demand (see tagSnbtAt)
        bool          hasTag{}; // the stack carries user data (NBT)
        int           enchId{}; // first enchantment, when the tag has `ench`
        int           enchLvl{};
        void*         item{};   // the game's Item* (icon rendering), may be null
        // The creative list's OWN ItemStack for this variant. It must NOT be kept
        // beyond the frame: it points into the owner, which a packet rebuilds.
        // The icon path only uses it as a same-frame source (validated again at
        // draw time), never as storage.
        void*         sourceStack{};
        std::uint16_t aux{0};
        int           groupIdx{-1};
        std::size_t   index{};  // position in the owner's vector (for tagSnbtAt)
    };

    // The three pointers that identify "this exact list". Any change means the
    // packet rebuilt it and the cache must be thrown away.
    struct Identity {
        void* owner{};
        void* begin{};
        void* end{};

        [[nodiscard]] bool operator==(const Identity& other) const noexcept {
            return owner == other.owner && begin == other.begin && end == other.end;
        }
        [[nodiscard]] bool operator!=(const Identity& other) const noexcept {
            return !(*this == other);
        }
        [[nodiscard]] bool valid() const noexcept {
            return owner != nullptr && begin != nullptr && end != nullptr &&
                   static_cast<const std::uint8_t*>(end) >=
                       static_cast<const std::uint8_t*>(begin);
        }
    };

    struct Snapshot {
        bool                 ok{false};
        bool                 changedDuringRead{false};
        Identity             identity;
        std::vector<Variant> items;
        int                  nameFailures{0};
        int                  tagFailures{0};
        int                  itemFailures{0};   // Item* could not be resolved
        int                  nameGameCalls{0};  // entries that needed item::nameOf
        int                  taggedCount{0};    // entries that carry user data
        std::uint64_t        enchUs{0};         // time spent reading `ench` (µs)
        std::string          reason;
    };

    // Cheap: reads the three pointers only. Safe to call every frame.
    [[nodiscard]] Identity identity(void* itemRegistry);

    // Full extraction. Render thread only.
    //
    // `names` maps an Item* to its registry identifier: the caller already has it
    // from `itemreg::enumerate()` (which reads the map nodes and never calls into
    // the game), so the extractor does NOT have to ask the game for every entry.
    // That matters: `item::nameOf()` is a game call and doing it for ~2000
    // entries froze the game for ~10 s per list build. The game call is now only
    // used for an item the registry does not know.
    using NameMap = std::unordered_map<void*, std::string>;
    [[nodiscard]] Snapshot read(void* itemRegistry, const NameMap& names);

    // The full SNBT of one entry's user data, serialized ON DEMAND. The game's
    // serializer costs ~65 ms per call here, and 175 tagged entries took 11.4 s of
    // a 14 s list build, so it is only paid when the player actually gives the
    // item. The identity is re-validated first: if the owner was rebuilt the answer
    // is empty, never a stale pointer.
    [[nodiscard]] std::string tagSnbtAt(void* itemRegistry, const Identity& expected,
                                        std::size_t index);

    // Human-readable summary of the last read (for the panel footer / log).
    [[nodiscard]] const char* lastNote();

} // namespace mc::creative
