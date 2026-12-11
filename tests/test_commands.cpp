//
// command_tests.cpp - the `.nbt` command parser.
//
// This is the SECURITY-relevant part of the chat feature: `isClientCommand`
// decides which lines are stopped before they reach the server, and `executeNow`
// decides what they do. A parser bug here means either a player's `.nbt` line
// leaks to the server, or a legitimate command silently does nothing.
//
// The actions themselves need the game and are exercised live; what is tested
// here is the pure text handling, which is where the edge cases live.
//
#include "client/commands.hpp"
#include "client/gamechat.hpp"
#include "client/chatinput.hpp"

#include <cstdio>
#include <string>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    void testPrefixRecognition() {
        std::printf("\n-- lines that MUST be intercepted --\n");
        const char* yes[] = {
            ".nbt help",
            ".nbt save",
            ".nbt load",
            ".nbt",
            ".eject",
            ".items",
            ".items diamond",
            ".item diamond_sword",
            ".itemlist",
            ".give diamond 1",
            ".bind clickgui insert",   // must be owned, or it reaches the server
            ".bind clickgui none",
            ".help",
            ".HELP",
            ".NBT SAVE",          // case-insensitive
            ".Eject",
            "  .nbt help",        // leading whitespace
            ".nbt help  ",        // trailing whitespace
            ".nbt\thelp",         // tab separator
            // The chat opener artifact: the 't' that opens the box can land in
            // the text. These MUST still be intercepted, because otherwise the
            // line is forwarded to the server -- the one outcome that is not
            // allowed.
            "t.nbt help",
            "t.nbt save",
            "t.eject",
            "T.NBT HELP",
            "/.nbt save",
            "t/.nbt load",
        };
        for (const char* s : yes) check(mc::commands::isClientCommand(s), s);
    }

    void testNotIntercepted() {
        std::printf("\n-- lines that MUST reach the server unchanged --\n");
        const char* no[] = {
            "hello world",
            "nbt save",           // no dot
            "..nbt save",         // double dot is not our prefix
            "x.nbt save",         // prefix must be at the START
            "say .nbt save",      // a message that merely mentions it
            "",
            "   ",
            "/give @s diamond",
            // WORD BOUNDARY. The client owns a prefix only when a separator
            // follows it. `.giveaway` used to be swallowed by `.give` and then
            // silently dropped (executeNow matches the whole word), which lost a
            // player's chat line -- the exact bug this list pins down.
            ".giveaway diamond",
            ".nbtx",
            ".ejectnow",
            ".itemx",
            ".itemsx foo",
            ".itemlistx",
            // A leading 't' that does NOT reveal our prefix is part of the
            // player's own message and must be preserved.
            "thanks",
            "tell me about .nbt",
            "tt.nbt",
        };
        for (const char* s : no) check(!mc::commands::isClientCommand(s), s);
    }

    void testUnknownSubcommandIsHandled() {
        std::printf("\n-- dispatch of unknown/edge input --\n");
        // executeNow must claim a line that starts with our prefix even when the
        // subcommand is unknown, otherwise it would fall through to the server.
        check(mc::commands::executeNow(".nbt bogus"),
              ".nbt bogus is claimed (not forwarded)");
        check(mc::commands::executeNow(".nbt"), "bare .nbt is claimed");
        check(mc::commands::executeNow(".items"), ".items is claimed");
        check(mc::commands::executeNow(".item minecraft:apple"), ".item is claimed");
        check(!mc::commands::executeNow("hello"), "unrelated line is not claimed");
        check(!mc::commands::executeNow(""), "empty line is not claimed");
    }

    void testQueueIsBoundedAndDrains() {
        std::printf("\n-- interception queue --\n");
        // The queue is filled from the GAME THREAD by the send hook, so it must
        // be bounded: unbounded growth there is memory the client does not
        // control. Draining must hand the lines back.
        for (int i = 0; i < 40; ++i) {
            mc::commands::enqueue(".nbt help");
        }
        const int ran = mc::commands::drain();
        check(ran == 16, "queue caps at 16 entries and drains exactly those");
        check(mc::commands::drain() == 0, "second drain finds nothing");

        mc::commands::enqueue(".nbt bogus");
        check(mc::commands::drain() == 1, "a queued command is executed");
    }

    void testQueueSurvivesGarbage() {
        std::printf("\n-- hostile input --\n");
        // The two lines that DO start with our prefix must still be claimed and
        // handled, and the oversized non-command line must be left alone. What
        // matters is that a huge or control-character line neither crashes nor
        // stops the lines behind it from being processed.
        mc::commands::enqueue(std::string(5000, 'A'));          // not ours -> ignored
        mc::commands::enqueue(".nbt " + std::string(2000, 'z')); // ours, unknown sub
        mc::commands::enqueue(".nbt save\r\n");                  // ours, trailing CRLF
        const int ran = mc::commands::drain();
        check(ran == 2, "oversized/unknown/CRLF lines drain without crashing");
        check(mc::commands::drain() == 0, "queue is empty afterwards");
    }

    void testModulesAreInertBeforeInit() {
        std::printf("\n-- modules before initialization --\n");
        // None of these may touch the game before their init() has resolved the
        // addresses; they are reachable from paths that can run early.
        check(!mc::chat::available(), "chat is unavailable before init");
        check(!mc::chatinput::active(), "send hook is inactive before init");
        check(mc::chatinput::blockedPackets() == 0, "blocked counter starts at 0");
        check(!mc::chat::status().empty(), "chat status is non-empty");
    }

} // namespace

int main() {
    std::printf("command_tests\n");
    testPrefixRecognition();
    testNotIntercepted();
    testUnknownSubcommandIsHandled();
    testQueueIsBoundedAndDrains();
    testQueueSurvivesGarbage();
    testModulesAreInertBeforeInit();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
