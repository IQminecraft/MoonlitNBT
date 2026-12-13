#pragma once
//
// Moonlit NBT Client - cursor ownership state (pure)
//
// WHY THIS EXISTS (P1-7)
// ----------------------
// One boolean used to mean two things: "one of our UIs owns the mouse" and "the
// game's mouse is released". A failed release then looked like success, so
// shutdown skipped the grab (the game kept a free cursor) and the UI stopped
// drawing its own cursor next to a mouse the game still owned.
//
// The two facts are separate here:
//   uiOwns          our UI is open and we are responsible for the mouse
//   releaseOk       the game's release slot was called successfully
//   fallback        the Win32 fallback (ShowCursor/ClipCursor/ReleaseCapture) ran
//
// Consumers ask `systemCursorVisible()` before drawing their own cursor, and
// shutdown asks `grabOnShutdown()` -- which is true even when the release failed.
//
#include <cstdint>

namespace mc::renderbridge {

    struct CursorState {
        bool uiOwns{false};
        bool releaseOk{false};
        bool fallback{false};

        // A UI opened and we attempted to take the mouse.
        void opened(bool releaseSucceeded) {
            uiOwns = true;
            releaseOk = releaseSucceeded;
            fallback = !releaseSucceeded;
        }

        // The UI closed (or the instance was invalidated): nothing is owned and
        // the game owns its mouse again.
        void closed() {
            uiOwns = false;
            releaseOk = false;
            fallback = false;
        }

        // The OS cursor is (or may be, via the Win32 fallback) visible: do NOT
        // draw our own on top of it.
        [[nodiscard]] bool systemCursorVisible() const {
            return releaseOk || fallback;
        }

        // Draw the self-drawn crosshair only when no system cursor is visible.
        [[nodiscard]] bool drawOwnCursor() const {
            return uiOwns && !systemCursorVisible();
        }

        // Shutdown must restore the game's mouse even when the release failed:
        // the UI was opened, so the grab state must be re-applied.
        [[nodiscard]] bool grabOnShutdown() const { return uiOwns; }
    };

} // namespace mc::renderbridge
