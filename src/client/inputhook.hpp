#pragma once
//
// Moonlit NBT Client - chat command interception via a keyboard hook
//
// WHY THIS EXISTS (and why it is not a game-internal hook)
// -------------------------------------------------------
// The objective requires that a chat line starting with our prefix never reaches
// the server, while everything else passes through untouched.
//
// The "proper" way would be to hook the code that sends the packet. That was
// attempted thoroughly and FAILED on this build, for reasons now documented in
// offline analysis notes:
//   * packet RTTI names are stripped, so TextPacket's vtable cannot be found from
//     its type name;
//   * scanning .rdata for an `getId` thunk returning 9 yields 33 candidates, and
//     NONE is referenced from code, so they are coincidences;
//   * the object at `ClientInstance+0x1C8` is not the sender (wrong size, and
//     hooking all its slots caught nothing);
//   * a hardware watchpoint on the single live packet object found did not
//     capture a TextPacket at all.
//
// A keyboard hook does not need ANY of that. It stops the line at the source:
// the client accumulates what the player types into the chat, and when Enter is
// pressed for a line it owns, it SWALLOWS the key, closes the chat (discarding the
// text) and runs the command locally. The game never sees Enter, so no packet is
// ever built and nothing can reach the server -- which is exactly the guarantee
// the objective asks for, achieved without touching game code.
//
// TRADE-OFF, stated plainly: the accumulated text comes from translating virtual
// keys, so a line typed through an IME (composition) cannot be recognised. ASCII
// commands such as `.nbt help` are unaffected, and a line we cannot read is left
// alone -- it is forwarded by the game as normal, never silently eaten.
//
#include <string>

namespace mc::inputhook {

    // Installs the hook. Safe to call once; returns false when the hook could not
    // be installed, in which case the client simply keeps working without chat
    // commands (the hotkeys are unaffected).
    bool install();

    // Removes the hook. MUST be called before the DLL is unloaded, or Windows will
    // call back into freed code.
    void remove();

    [[nodiscard]] bool active();

    // True while the game chat box is being typed in (tracked by the
    // keyboard hook: T / '/' opens, Enter / Esc closes), plus a short
    // grace after it closes so the closing key itself cannot fire a
    // module keybind. Module keybinds must not react to typed text.
    [[nodiscard]] bool chatTextInputActive();

    // Lines that were recognised and are waiting to run.
    [[nodiscard]] unsigned long long interceptedCount();

    // Current accumulated chat text, for diagnostics.
    [[nodiscard]] std::string pendingText();
    [[nodiscard]] std::string status();

    // Performs any chat-close the hook asked for. MUST be called from the WORKER
    // thread, never from the hook: closing the chat attaches the input queue, and
    // doing that inside a low-level keyboard callback deadlocks the process (the
    // callback runs while Windows holds the queue lock that the attach waits on).
    void serviceClose();

    // ------------------------------------------------------ mouse (wheel/right)
    //
    // The wheel and the right button are only needed while the ClickGui is open,
    // so the mouse hook is installed ON DEMAND. Keeping a WH_MOUSE_LL hook
    // installed all the time made the whole desktop's mouse lag: a low-level hook
    // is serviced by the installing thread's message queue, and this client's
    // worker loop sleeps between iterations, so every mouse move waited for it.
    // (Measured live on 2026-12-10: "injected and the mouse went slow".)
    void setMouseCapture(bool wanted);

    // ------------------------------------------- window subclass (our UI)
    //
    // Low-level hooks and Raw Input were BOTH bypassed by this game: with the
    // left click swallowed and the raw mouse device removed it still attacked, so
    // the button must arrive as a window message we never see (WM_POINTER* is the
    // prime suspect). Subclassing the GAME WINDOW is the only place where every
    // one of those paths is visible; while a UI is open this installs the
    // subclass, feeds the client's UI from it and swallows the mouse messages.
    //
    // It is removed the moment the last window closes and on eject: a WndProc
    // that outlives the module is an immediate crash.
    void setUiWindowOwned(bool owned);
    [[nodiscard]] bool uiWindowOwned();

    // Applies a pending setMouseCapture() request. MUST be called from the thread
    // that pumps messages (the client worker loop).
    void serviceMouseHook();

    [[nodiscard]] bool mouseCaptureWanted();
    [[nodiscard]] bool mouseHookInstalled();

} // namespace mc::inputhook
