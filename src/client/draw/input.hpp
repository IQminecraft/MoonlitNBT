#pragma once
//
// Moonlit Client - game input bridge
// ---------------------------------
// The UI never calls GetAsyncKeyState / GetCursorPos itself. Input is fed to
// this bridge by two sources: the Win32 keyboard/mouse hooks (inputhook.cpp)
// and the poll of the game's own input globals (draw/game_input.cpp). The bridge
// only stores the latest state and a queue of edge events.
//
// Mouse position is in GUI-scaled UI units, the same space DrawUtils uses.
//
#include <cstdint>
#include <string>

namespace mc::gameinput {

    struct State {
        float mouseX{0.0f};
        float mouseY{0.0f};
        bool  leftDown{false};
        bool  rightDown{false};
        bool  leftPressed{false};   // edge, this frame
        bool  rightPressed{false};  // edge, this frame
        float wheel{0.0f};          // accumulated this frame
        bool  valid{false};         // true once the game reported real input
    };

    // Clears the per-frame edges/wheel. Called at the start of the scene render.
    void beginFrame();

    [[nodiscard]] const State& state();

    // A click edge is offered to the UI front-to-back. The first consumer takes
    // it; later ones (e.g. the Items window under a ClickGui window) see false.
    [[nodiscard]] bool leftClickAvailable();
    void consumeLeftClick();
    [[nodiscard]] bool rightClickAvailable();
    void consumeRightClick();

    // Wheel delta is likewise consumable once per frame.
    [[nodiscard]] float wheelAvailable();
    void consumeWheel();

    // ---- feeders. Called from the game input hook. Thread-safe.
    void setMouse(float guiX, float guiY);
    void setButtons(bool left, bool right);
    // Single-button setters: the game's .data globals only carry the LEFT button,
    // while the right button comes from the mouse hook. Using `setButtons` from
    // both feeders would let the per-frame left-button read clear the right one.
    void setLeftButton(bool down);
    void setRightButton(bool down);
    // Sets the held state WITHOUT counting a press edge. For re-syncing to
    // the physical buttons after an input-source switch (useHookInput resets
    // the left button to "up"; an OS poll that then reports the still-held
    // button through setLeftButton would invent a second click).
    void syncButtons(bool left, bool right);
    void addWheel(float delta);
    void setValid(bool v);

    // ------------------------------------------------- our-UI input source
    //
    // While one of our windows is open the GAME's input globals are no longer a
    // usable source: the hook swallows the left click so the player does not
    // punch the world through the UI, and it feeds the cursor + button here
    // instead. Turn this on for the whole time a window is open (render bridge,
    // once per frame). `setMousePixels` takes CLIENT pixels, exactly like the
    // game's own cursor global.
    void useHookInput(bool on);
    [[nodiscard]] bool hookInputActive();
    void setMousePixels(int clientX, int clientY);
    // The two scale factors the conversion needs. Fed once per frame by the game
    // input source (which reads them from the draw metrics), so this bridge does
    // not have to link against the draw backend.
    void setScaleFactors(float guiScale, float uiScale);

    // ------------------------------------------------- click-through guard
    //
    // A panel (the main-menu settings window) publishes its rectangle in
    // DESIGN units while open. The mouse hook and the window subclass ask
    // here whether a click lands inside it: inside clicks are consumed so
    // they cannot press the game's menu buttons behind the panel, outside
    // clicks keep their previous handling. Inactive (no panel) means the
    // in-world UI behaviour -- swallow everything while a window is open.
    void setBlockedRect(float x, float y, float w, float h);
    void clearBlockedRect();
    [[nodiscard]] bool blockedRectActive();
    [[nodiscard]] bool pointInBlockedRect(float designX, float designY);
    // CLIENT pixels -> design units with the same factors setMousePixels
    // uses, then the rectangle test above.
    [[nodiscard]] bool pointInBlockedRectClient(int clientX, int clientY);

    // ---- text-input state (search box focus), published by the render
    // bridge each frame so the worker-thread .bind poll can stay silent
    // while the user is typing. Chat typing is tracked in inputhook.
    void setTextInputActive(bool on);
    [[nodiscard]] bool textInputActive();

    // ---- game-screen state (pause / inventory / container), published
    // by the render bridge each frame so the worker-thread .bind poll
    // can stay silent while a game screen owns the mouse: module
    // keybinds must not open our windows over the ESC screen.
    void setGameScreenActive(bool on);
    [[nodiscard]] bool gameScreenActive();

    // ---- key events. Queued from the input hook and drained on the game thread.
    void pushKey(int vk, bool down);
    bool popKey(int& vk, bool& down);

    // ---- typed characters (for the item search box). Queued like keys.
    void pushChar(std::uint32_t codepoint);
    bool popChar(std::uint32_t& codepoint);

    // ---- diagnostics
    [[nodiscard]] const char* sourceName();
    void setSourceName(const char* name);
    [[nodiscard]] std::uint64_t keyEventCount();
    [[nodiscard]] std::uint64_t mouseEventCount();
    // Monotonic click counters (never reset), for the CPS readout.
    [[nodiscard]] std::uint64_t leftPressTotal();
    [[nodiscard]] std::uint64_t rightPressTotal();

    // Human-readable key name for the ClickGui ("Insert", "F6", "A", ...).
    [[nodiscard]] std::string keyName(int vk);

    // ------------------------------------------------------- game source
    //
    // Reads the game's OWN input globals (resolved by signature in sig.cpp):
    //   * per-VK key state array (uint32[256], 1 = down)
    //   * cursor position in client pixels (int16 x, int16 y)
    //   * left mouse button (uint8)
    // Polling them from the render detour is "the game's input path"; this is
    // NOT GetAsyncKeyState / GetCursorPos.
    bool initializeGameSource();
    void pollGameSource();
    [[nodiscard]] bool gameSourceActive();

} // namespace mc::gameinput
