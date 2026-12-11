#pragma once
//
// Moonlit Client - pure helpers for the creative-list item variants
// ---------------------------------------------------------------
// These are the parts of the variant support that have no game dependency, so
// they live in a header and are unit-tested directly (tests/test_draw.cpp).
//
// Label rules (prompt §4.1):
//   * plain variant (aux 0, no tag)            -> "minecraft:oak_fence"
//   * aux != 0                                 -> "minecraft:wool (aux=14)"
//   * enchanted book (tag.ench[0].id/lvl)      -> "minecraft:enchanted_book (ench id=9 lvl=5)"
//   * any other tag                            -> "minecraft:written_book (tag)"
//
// The ENCHANTMENT NAME table is deliberately not part of this: ids stay numeric.
//
#include <cstdint>
#include <format>
#include <string>
#include <string_view>

namespace mc::creative_ui {

    // Reads the first `{id:<n>s,lvl:<n>s}` pair out of a tag SNBT such as
    // "{ench:[{id:9s,lvl:5s}]}". Returns false when the tag has no ench list.
    [[nodiscard]] inline bool firstEnchantment(std::string_view tagSnbt, int* outId,
                                               int* outLvl) {
        const auto ench = tagSnbt.find("ench");
        if (ench == std::string_view::npos) return false;
        const auto idPos = tagSnbt.find("id:", ench);
        const auto lvlPos = tagSnbt.find("lvl:", ench);
        if (idPos == std::string_view::npos || lvlPos == std::string_view::npos) {
            return false;
        }
        const auto parse = [&](std::size_t at, int* out) -> bool {
            // Skip the KEY, not a fixed 3 characters: "id:" is 3 long but "lvl:"
            // is 4, and using 3 for both read the ':' of "lvl:" as the value.
            const auto colon = tagSnbt.find(':', at);
            if (colon == std::string_view::npos) return false;
            at = colon + 1;
            bool negative = false;
            if (at < tagSnbt.size() && (tagSnbt[at] == '-' || tagSnbt[at] == '+')) {
                negative = tagSnbt[at] == '-';
                ++at;
            }
            int value = 0;
            bool any = false;
            while (at < tagSnbt.size() && tagSnbt[at] >= '0' && tagSnbt[at] <= '9') {
                value = value * 10 + (tagSnbt[at] - '0');
                any = true;
                ++at;
            }
            if (!any) return false;
            *out = negative ? -value : value;
            return true;
        };
        int id = 0;
        int lvl = 0;
        if (!parse(idPos, &id) || !parse(lvlPos, &lvl)) return false;
        if (outId) *outId = id;
        if (outLvl) *outLvl = lvl;
        return true;
    }

    // Label from data the extractor can get WITHOUT serializing the tag (see
    // creative::read): the enchantment is read straight from the tag, so a list
    // build no longer has to run the game's 65 ms SNBT serializer per entry.
    [[nodiscard]] inline std::string makeLabelVariant(const std::string& id,
                                                      std::uint16_t aux, bool hasTag,
                                                      int enchId, int enchLvl) {
        if (hasTag && enchId != 0) {
            return std::format("{} (ench id={} lvl={})", id, enchId, enchLvl);
        }
        if (aux != 0) return std::format("{} (aux={})", id, aux);
        if (hasTag) return std::format("{} (tag)", id);
        return id;
    }

    // Label from an already serialized tag. Kept because the tests (and any code
    // that happens to hold the SNBT) use it; the item list uses the variant above,
    // which does not need the serialized form at all.
    [[nodiscard]] inline std::string makeLabel(const std::string& id, std::uint16_t aux,
                                               const std::string& tagSnbt) {
        if (!tagSnbt.empty()) {
            int enchId = 0;
            int enchLvl = 0;
            if (firstEnchantment(tagSnbt, &enchId, &enchLvl)) {
                return std::format("{} (ench id={} lvl={})", id, enchId, enchLvl);
            }
        }
        return makeLabelVariant(id, aux, !tagSnbt.empty(), 0, 0);
    }


    // The SNBT the give path applies. `tagSnbt` already carries its braces.
    [[nodiscard]] inline std::string makeGiveSnbt(const std::string& id, int count,
                                                  int aux, const std::string& tagSnbt) {
        std::string snbt = std::format("{{Count:{}b,Damage:{}s,Name:\"{}\"}}", count, aux,
                                       id);
        if (!tagSnbt.empty()) {
            // Insert `tag:` as the last key, keeping the braces balanced.
            snbt.pop_back();  // '}'
            snbt += ",tag:";
            snbt += tagSnbt;
            snbt += '}';
        }
        return snbt;
    }

    // Some BLOCK items need the DEFAULT block state for their icon. Their legacy
    // aux conversion (aux = 0) builds a Block whose state still uses the old
    // `direction` name, while the current block definition requires
    // `minecraft:cardinal_direction`, so the renderer resolves no texture /
    // geometry and draws nothing. Passing 0x7fff as the aux makes the ItemStack
    // constructor insert the default state (which HAS the string state) instead.
    //
    // Measured on 1.26.70.3: fence gates are exactly that case (fences use
    // connection states and render fine). Kept as a narrow, testable rule: only
    // aux==0 (an explicit aux variant must keep its own state) and only the ids
    // that need it.
    [[nodiscard]] inline bool wantsDefaultBlockState(std::string_view id,
                                                     std::uint16_t aux) {
        if (aux != 0) return false;
        return id.find("fence_gate") != std::string_view::npos;
    }

    // The aux an icon stack should be built with.
    [[nodiscard]] inline std::uint16_t iconAuxFor(std::string_view id,
                                                  std::uint16_t aux) {
        return wantsDefaultBlockState(id, aux) ? static_cast<std::uint16_t>(0x7fff)
                                               : aux;
    }

} // namespace mc::creative_ui
