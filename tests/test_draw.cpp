//
// draw_tests.cpp - the pure parts of the draw backend
//
// The rendering itself needs the game, but two things that used to be wrong are
// pure functions and are pinned here:
//
//   * the 15-byte string truncation (MSVC SSO) that cut every long module name,
//     every `minecraft:` item name and Japanese text mid-character;
//   * ScanResult's default match count, which used to be 1 so a scan that found
//     nothing still reported a unique hit.
//
#include "client/creative_label.hpp"
#include "client/draw/text_fit.hpp"
#include "core/memory.hpp"

#include <cstdio>
#include <string>
#include <string_view>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    void testShortStringsAreUntouched() {
        std::printf("\n-- strings that fit --\n");
        using mc::draw::detail::utf8ClampLength;
        check(utf8ClampLength("", 4096) == 0, "empty string stays empty");
        check(utf8ClampLength("ItemList", 4096) == 8, "short ASCII is not truncated");
        check(utf8ClampLength("minecraft:diamond_sword", 4096) == 23,
              "a full minecraft: identifier is kept (23 bytes > the old 15)");
        check(utf8ClampLength("0123456789abcdef", 4096) == 16,
              "16 bytes is kept (the old limit dropped one byte)");
    }

    void testUtf8Boundaries() {
        std::printf("\n-- UTF-8 is never split --\n");
        using mc::draw::detail::utf8ClampLength;
        // "あ" = E3 81 82 (3 bytes). Cut at 4 would land inside the second char.
        const std::string jp = "ああ";           // 6 bytes
        check(utf8ClampLength(jp, 5) == 3, "cut at 5 keeps one whole character");
        check(utf8ClampLength(jp, 4) == 3, "cut at 4 keeps one whole character");
        check(utf8ClampLength(jp, 3) == 3, "exact character boundary is kept");
        check(utf8ClampLength(jp, 1) == 0, "cut inside the first character yields 0");
        // A 2-byte character (C3 A9 = é).
        const std::string ac = "a\xC3\xA9" "b";   // 4 bytes
        check(utf8ClampLength(ac, 2) == 1, "2-byte character is not split");
        check(utf8ClampLength(ac, 3) == 3, "complete 2-byte character is kept");
    }

    void testClampIsMonotonic() {
        std::printf("\n-- clamp never grows the input --\n");
        using mc::draw::detail::utf8ClampLength;
        const std::string s = "MOONLITNBT v1.0.0 - アイテム一覧";
        for (std::size_t limit = 0; limit <= s.size() + 8; ++limit) {
            const auto n = utf8ClampLength(s, limit);
            if (n > s.size() || n > limit) {
                check(false, "clamped length stays within the input and the limit");
                return;
            }
        }
        check(true, "clamped length stays within the input and the limit");
    }

    void testScanResultDefault() {
        std::printf("\n-- ScanResult --\n");
        const mc::mem::ScanResult empty{};
        check(empty.count == 0, "a default scan result has 0 matches");
        check(!empty.unique(), "a default scan result is NOT unique");
        check(empty.address == nullptr, "a default scan result has no address");
        mc::mem::ScanResult one{};
        one.count = 1;
        check(one.unique(), "exactly one match is unique");
        one.count = 2;
        check(!one.unique(), "two matches are not unique");
    }

    void testVariantLabels() {
        std::printf("\n-- creative variant labels --\n");
        using mc::creative_ui::firstEnchantment;
        using mc::creative_ui::makeGiveSnbt;
        using mc::creative_ui::makeLabel;

        // Plain variant: the label IS the id, so an id search keeps working.
        check(makeLabel("minecraft:oak_fence", 0, "") == "minecraft:oak_fence",
              "no suffix for a plain variant");
        // aux variants are marked.
        check(makeLabel("minecraft:wool", 14, "") == "minecraft:wool (aux=14)",
              "aux suffix");
        // Enchanted books are labelled with the FIRST enchantment, numerically.
        const std::string ench = "{ench:[{id:9s,lvl:5s}]}";
        check(makeLabel("minecraft:enchanted_book", 0, ench) ==
                  "minecraft:enchanted_book (ench id=9 lvl=5)",
              "enchanted book label carries id/lvl");
        // Any other tag is only marked as "tag".
        check(makeLabel("minecraft:written_book", 0, "{author:\"x\"}") ==
                  "minecraft:written_book (tag)",
              "other tags are marked, not printed");
        // aux wins over a plain tag when both are present.
        check(makeLabel("minecraft:potion", 4, "{x:1}") == "minecraft:potion (aux=4)",
              "aux takes precedence over the generic tag mark");

        int id = 0;
        int lvl = 0;
        check(firstEnchantment(ench, &id, &lvl) && id == 9 && lvl == 5,
              "first enchantment is parsed");
        check(!firstEnchantment("{Damage:1}", nullptr, nullptr),
              "no ench list -> false");
        check(firstEnchantment("{ench:[{id:34s,lvl:3s},{id:9s,lvl:1s}]}", &id, &lvl) &&
                  id == 34 && lvl == 3,
              "multi-enchant tags take the first entry");
    }

    void testGiveSnbt() {
        std::printf("\n-- variant give SNBT --\n");
        using mc::creative_ui::makeGiveSnbt;
        check(makeGiveSnbt("minecraft:oak_fence", 1, 0, "") ==
                  "{Count:1b,Damage:0s,Name:\"minecraft:oak_fence\"}",
              "plain give SNBT");
        check(makeGiveSnbt("minecraft:wool", 1, 14, "") ==
                  "{Count:1b,Damage:14s,Name:\"minecraft:wool\"}",
              "aux goes into Damage");
        const auto book = makeGiveSnbt("minecraft:enchanted_book", 1, 0,
                                       "{ench:[{id:9s,lvl:5s}]}");
        check(book == "{Count:1b,Damage:0s,Name:\"minecraft:enchanted_book\","
                       "tag:{ench:[{id:9s,lvl:5s}]}}",
              "tag is appended as a nested compound");
        check(book.front() == '{' && book.back() == '}',
              "braces stay balanced");
    }

    void testIconAux() {
        std::printf("\n-- icon aux override --\n");
        using mc::creative_ui::iconAuxFor;
        using mc::creative_ui::wantsDefaultBlockState;
        // Fence gates need the default block state (the legacy aux conversion
        // builds a Block without minecraft:cardinal_direction).
        check(wantsDefaultBlockState("minecraft:fence_gate", 0),
              "oak fence gate (legacy id) wants the default state");
        check(wantsDefaultBlockState("minecraft:spruce_fence_gate", 0),
              "per-wood fence gate wants the default state");
        check(iconAuxFor("minecraft:oak_fence_gate", 0) == 0x7fff,
              "fence gate icon aux is 0x7fff");
        // Everything else keeps its own aux.
        check(!wantsDefaultBlockState("minecraft:oak_fence", 0),
              "fences keep their state");
        check(iconAuxFor("minecraft:wool", 14) == 14, "aux variants keep their aux");
        check(iconAuxFor("minecraft:stone", 0) == 0, "plain items keep aux 0");
    }

} // namespace

int main() {
    std::printf("draw_tests\n");
    testShortStringsAreUntouched();
    testUtf8Boundaries();
    testClampIsMonotonic();
    testScanResultDefault();
    testVariantLabels();
    testGiveSnbt();
    testIconAux();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
