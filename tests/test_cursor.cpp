//
// cursor_tests.cpp - cursor ownership vs release success (P1-7).
//
// Pure logic (cursor_state.hpp): the two facts used to share one boolean, so a
// failed release looked like "released" and shutdown skipped the grab.
//
#include "client/draw/cursor_state.hpp"

#include <cstdio>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    using mc::renderbridge::CursorState;

    void testSuccessfulRelease() {
        std::printf("\n-- release succeeded --\n");
        CursorState s;
        s.opened(true);
        check(s.uiOwns, "the UI owns the cursor while open");
        check(s.systemCursorVisible(), "a successful release means the system cursor is up");
        check(!s.drawOwnCursor(), "no self-drawn cursor next to the system one");
        check(s.grabOnShutdown(), "shutdown must grab back after an open UI");
    }

    void testFailedRelease() {
        std::printf("\n-- release failed (Win32 fallback) --\n");
        CursorState s;
        s.opened(false);
        check(s.uiOwns, "the UI still owns the mouse responsibility");
        check(s.fallback && !s.releaseOk, "the state records the fallback, not success");
        check(s.systemCursorVisible(),
              "the fallback counts as a visible system cursor (no double cursor)");
        check(!s.drawOwnCursor(), "no self-drawn cursor while the fallback may show one");
        check(s.grabOnShutdown(),
              "P1-7: a failed release must STILL grab back on shutdown");
    }

    void testClose() {
        std::printf("\n-- close --\n");
        CursorState s;
        s.opened(false);
        s.closed();
        check(!s.uiOwns && !s.releaseOk && !s.fallback, "close clears every flag");
        check(!s.systemCursorVisible(), "no system cursor after closing");
        check(!s.drawOwnCursor(), "nothing to draw after closing");
        check(!s.grabOnShutdown(), "shutdown has nothing to grab after closing");

        s.opened(true);
        check(s.systemCursorVisible(), "re-opening after a close works");
    }

    void testSequence() {
        std::printf("\n-- open/close/open sequence --\n");
        CursorState s;
        s.opened(true);
        s.closed();
        s.opened(false);
        check(s.uiOwns && s.fallback && !s.releaseOk,
              "the last open determines the flags (no sticky success)");
        check(s.grabOnShutdown(), "the pending grab survives a later failed open");
    }

} // namespace

int main() {
    std::printf("cursor_tests\n");
    testSuccessfulRelease();
    testFailedRelease();
    testClose();
    testSequence();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
