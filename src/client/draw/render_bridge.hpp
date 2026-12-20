#pragma once
//
// Moonlit Client - render bridge
// ------------------------------
// ONE render hook drives the whole client:
//
//   InGamePlayScreen::render(this, ScreenContext&, FrameRenderObject const&)
//
// Its detour does, in this exact order:
//   1. snapshot this frame's game input / UI metrics, feed the LocalPlayer cache
//   2. dispatch key events (ClickGui capture -> Items UI -> keybinds)
//   3. onRenderPre  to every module
//   4. call the game's original render
//   5. onRenderPost to every module  (HUD, ClickGui, Items window)
//
// The UI render context is a stack object created INSIDE UIScene::render, so it
// never reaches this hook. A small hook on the context's constructor captures
// it (and the ClientInstance) while it is alive; the queued text commands are
// flushed at the start of the game's own flushText, and fillmode=2 paints the
// rectangles in the constructor instead. The constructor itself draws nothing
// unless that diagnostic flag is set.
//
#include <cstdint>
#include <string>

namespace mc::renderbridge {

    // Resolves the signatures, installs and enables the hooks. Requires
    // sig::initialize() to have run. Returns false when the render hook could
    // not be installed (the UI then stays disabled; the rest of the client is
    // unaffected).
    bool initialize();

    // Removes every hook. MUST run before the DLL is unloaded.
    void shutdown();

    [[nodiscard]] bool active();

    // Frames rendered since injection / flushes performed. Diagnostics for the
    // on-screen report and the log.
    [[nodiscard]] std::uint64_t frameCount();
    [[nodiscard]] std::uint64_t flushCount();

    // Last context captured by the constructor hook, or nullptr.
    [[nodiscard]] void* currentContext();

    [[nodiscard]] std::string status();

    // The game scene render is currently on the stack (true inside the detour).
    [[nodiscard]] bool inGameRenderActive();

    // A world scene rendered very recently, i.e. the player is in a world
    // rather than on the main menu / world list / loading screen. This is a
    // TIMESTAMP test, not the ClientInstance publication: that stays marked
    // in-world after leaving a world (P1-8 keeps the world instance), so it
    // cannot answer "are we on the menu right now". The ClickGui uses this
    // to grey out world-required modules on the menu.
    [[nodiscard]] bool inWorld();

    // True while the OS cursor is (or may be) VISIBLE for one of our UIs: the
    // game's release succeeded, or the Win32 fallback ran after it failed. The
    // self-drawn crosshair is drawn only when this is false.
    //
    // This no longer means "the release call worked" -- see cursor_state.hpp
    // for why the two facts are separate (P1-7).
    [[nodiscard]] bool cursorReleased();

} // namespace mc::renderbridge
