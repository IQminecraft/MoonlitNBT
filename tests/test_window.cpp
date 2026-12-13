//
// window_tests.cpp - foreground identity (P1-8), pure part.
//
// The rule under test: our own process always wins; another process is only
// accepted when it is the UWP host AND the title is exactly a game title. This
// is what stops a browser tab called "Minecraft" (or a second Minecraft
// instance) from receiving our key handling.
//
#include "client/window.hpp"

#include <cstdio>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    using mc::window::detail::acceptForeground;
    using mc::window::detail::titleIsGame;

    constexpr std::uint32_t kOurs = 100;
    constexpr std::uint32_t kOther = 200;

    void testOurProcess() {
        std::printf("\n-- our process --\n");
        check(acceptForeground(kOurs, kOurs, false, L""),
              "pid match is accepted even with an empty title");
        check(acceptForeground(kOurs, kOurs, false, L"Minecraft Wiki - Chrome"),
              "pid match needs no title at all");
    }

    void testOtherProcess() {
        std::printf("\n-- another process --\n");
        check(!acceptForeground(kOther, kOurs, false, L"Minecraft"),
              "another process with a Minecraft title is rejected");
        check(!acceptForeground(kOther, kOurs, false, L"Minecraft Wiki - Chrome"),
              "a browser tab is rejected");
        check(!acceptForeground(kOther, kOurs, false, L"Minecraft 1.26.70.22"),
              "a second Minecraft instance is rejected (not the UWP host)");
    }

    void testUwpHost() {
        std::printf("\n-- UWP host window --\n");
        check(acceptForeground(kOther, kOurs, true, L"Minecraft"),
              "the host window with the exact product title is accepted");
        check(acceptForeground(kOther, kOurs, true, L"Minecraft 1.26.70.22"),
              "host + title + version is accepted");
        check(acceptForeground(kOther, kOurs, true, L"Minecraft: Education Edition"),
              "host + Education title is accepted");
        check(!acceptForeground(kOther, kOurs, true, L"Minecraft Wiki"),
              "host + a title that only STARTS with the word is rejected");
        check(!acceptForeground(kOther, kOurs, true, L""),
              "host with no title is rejected (still loading, but not usable)");
    }

    void testUnknownPid() {
        std::printf("\n-- pid unavailable --\n");
        check(acceptForeground(0, kOurs, false, L"Minecraft"),
              "unknown pid falls back to the exact title");
        check(!acceptForeground(0, kOurs, false, L"Minecraft Wiki - Chrome"),
              "unknown pid does not accept a substring title");
        check(!acceptForeground(0, kOurs, false, L""),
              "unknown pid with no title is rejected");
    }

    void testTitles() {
        std::printf("\n-- product titles --\n");
        check(titleIsGame(L"Minecraft"), "Minecraft");
        check(titleIsGame(L"Minecraft Preview"), "Minecraft Preview");
        check(titleIsGame(L"Minecraft Preview 1.27.0.22"), "Preview + version");
        check(titleIsGame(L"Minecraft Education"), "Minecraft Education");
        check(titleIsGame(L"  Minecraft  "), "surrounding whitespace is ignored");
        check(!titleIsGame(L"Minecraft Wiki - Google Chrome"), "a browser tab is not a title");
        check(!titleIsGame(L"Modded Minecraft"), "a prefix is not enough");
        check(!titleIsGame(nullptr), "null title");
    }

} // namespace

int main() {
    std::printf("window_tests\n");
    testOurProcess();
    testOtherProcess();
    testUwpHost();
    testUnknownPid();
    testTitles();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
