//
// education_tests.cpp - Education Play gate / one-shot latch
//
#include "client/education_logic.hpp"

#include <cstdio>

namespace {
    int g_pass = 0, g_fail = 0;
    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    void testVersionGate() {
        std::printf("\n-- version gate --\n");
        using mc::edu::logic::isEducationVersion;
        check(isEducationVersion("1.26.34.0"), "executable FileVersion 1.26.34.0 is Education");
        check(!isEducationVersion("1.26.3400.0"),
              "package version 1.26.3400.0 is NOT accepted as 1.26.34.0");
        check(!isEducationVersion("1.26.34.1"), "a patched 1.26.34.1 is not accepted");
        check(!isEducationVersion("1.26.70.03"), "Bedrock 1.26.70.03 is not Education");
        check(!isEducationVersion("1.27.0.22"), "Preview 1.27.0.22 is not Education");
        check(!isEducationVersion(""), "unknown version is not Education");
        check(!isEducationVersion("garbage"), "unparseable version is not Education");
    }

    void testButtonRect() {
        std::printf("\n-- button placement --\n");
        using mc::edu::logic::buttonRect;
        const auto r = buttonRect(854.0f, 480.0f);
        check(r.x > 600.0f && r.y > 350.0f, "button is in the bottom-right corner");
        check(r.contains(r.x + 1.0f, r.y + 1.0f), "the rect contains its own top-left");
        check(!r.contains(0.0f, 0.0f), "the rect does not cover the origin");
        const auto small = buttonRect(0.0f, 0.0f);
        check(small.w > 0.0f && small.h > 0.0f, "zero metrics still yield a usable rect");
    }

    void testLatch() {
        std::printf("\n-- one-shot latch --\n");
        mc::edu::logic::ClickLatch latch;
        check(latch.beginPress(1000), "first press is accepted");
        check(!latch.beginPress(1000), "a second press in the same frame is rejected");
        check(latch.busy(), "the latch is busy while the action runs");
        latch.finish(1000, true);
        check(!latch.beginPress(1001), "a press right after success is locked out");
        check(latch.cooling(1200), "success keeps the cooldown");
        check(latch.beginPress(1701), "a press after the 700 ms cooldown is accepted again");

        mc::edu::logic::ClickLatch fail;
        check(fail.beginPress(2000), "failure path: first press accepted");
        fail.finish(2000, false);
        check(!fail.beginPress(2100), "failure path: immediate retry is suppressed");
        check(fail.beginPress(2301), "failure path: retry after the short lock is allowed");
    }

    void testRelativePath() {
        std::printf("\n-- pack relative paths --\n");
        using mc::edu::logic::normalizeRelativePath;
        // The installed-folder walk returns '\', the embedded table uses '/',
        // and Windows names compare case-insensitively: all three spellings must
        // name the same file, or the pack verifier would delete/rewrite good
        // files or miss a stray one.
        check(normalizeRelativePath("textures\\1.png") == "textures/1.png",
              "a backslash path matches the embedded slash spelling");
        check(normalizeRelativePath("UI\\China.JSON") == "ui/china.json",
              "comparison ignores case");
        check(normalizeRelativePath("ui/china.json") == normalizeRelativePath("UI\\China.JSON"),
              "both spellings of the same pack file compare equal");
        check(normalizeRelativePath("contents.json.bak") != "contents.json",
              "a backup file is NOT the pack file");
        check(normalizeRelativePath("").empty(), "the empty path stays empty");
    }

    void testClickThroughDoesNotDouble() {
        std::printf("\n-- held mouse cannot repeat --\n");
        mc::edu::logic::ClickLatch latch;
        int calls = 0;
        for (int frame = 0; frame < 30; ++frame) {
            const std::uint64_t now = 1000 + static_cast<std::uint64_t>(frame) * 16;
            if (latch.beginPress(now)) {
                ++calls;
                latch.finish(now, true);
            }
        }
        check(calls == 1, "30 frames of a held button perform exactly one action");
    }
}

int main() {
    std::printf("== Education Play logic tests ==\n");
    testVersionGate();
    testButtonRect();
    testLatch();
    testRelativePath();
    testClickThroughDoesNotDouble();
    std::printf("\n%d passed / %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
