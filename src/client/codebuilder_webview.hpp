#pragma once
//
// Moonlit Client - self-hosted Code Builder WebView (WebView2)
//
// Retail Minecraft has no platform WebView implementation: the
// singleton vtable+0x9b8 create slot is an empty-shared_ptr stub,
// so the game's code.code_screen opens blank (and late-creating
// the holder/WebviewSystem crashed the game on 2026-12-20
// 01:26). This host therefore bypasses the game's WebView stack
// entirely: when the controller navigate detour captures the
// final MakeCode URL, we show our own borderless top-level
// window (owned by the game window, covering its client rect)
// hosting a WebView2 control on a dedicated STA thread.
//
// Stage 1: display only. Esc / close button / screen close
// hides; reopening shows the same control again (no reload
// unless the URL changed); the window follows the game window
// on resize/move; shutdown() (eject) tears everything down and
// joins the thread before the DLL unmaps.
//
// Stage 2: the real Education bridge JS is injected with
// AddScriptToExecuteOnDocumentCreated; page postMessage calls
// arrive via WebMessageReceived and are answered here with
// window.ipcRenderer.responseFromApp(...) envelopes (the
// websocket-style header/body protocol: commandRequest ->
// commandResponse with the same requestId, subscribe/ping
// acked, contentLoaded -> onShow + event envelope), so the
// editor handshake completes instead of reloading.
// command/sendToHost payloads are the structured websocket
// form (messagePurpose=commandRequest, body.name + body.input;
// a commandLine string is also accepted): geteduclientinfo /
// getlocalplayername / closechat are answered locally with the
// documented response fields, everything else is rebuilt into
// a command line and forwarded on the game thread (tick)
// through chatinput::sendLine, answered with the same
// requestId. messagePurpose=subscribe is recorded; while
// PlayerMessage is subscribed, chat lines the player sends
// (chatinput sendChat detour; slash commands excluded,
// sendLine lines never reported) are forwarded to the page as
// a PlayerMessage event envelope, which is what starts an
// onChatCommand program. Forwarding into
// the game's delegate is NOT done: capturing it requires
// creating the holder/WebviewSystem, which crashed retail on
// 2026-12-20 01:26 and again 02:17 (holder+0x70 null deref,
// RVA 0x121235f) when the removed experimental delegate-capture setting was ON, so
// that setting is inert on retail now (see codebuilder_module).
//
#include <string>

namespace mc::cbwebview {

    // Shows the host window with `url` (UTF-8). Starts the STA
    // thread on first use. Thread-safe, non-blocking; failures
    // are logged and leave the game screen as it was.
    void show(const std::string& url);

    // Hides the host window (control kept alive for reopen).
    void hide();

    [[nodiscard]] bool visible();

    // Game-thread housekeeping: drains queued IPC messages
    // (logging + dismiss handling). Cheap when idle.
    void tick();

    // BlockPlaced event source (suppress useItemOn detour):
    // queued, forwarded on tick while subscribed.
    void onBlockPlaced(const std::string& itemId, int aux);

    // Companion command completion. The game's response functor
    // (callback vtable+0x10) supplies a complete JS statement of the
    // form window.ipcRenderer.responseFromApp('<commandResponse>');
    // we execute it in the page, then emit the AgentCommand event for
    // agent requests after the commandResponse. Safe from any thread.
    void deliverNativeResponse(const std::string& script);

    // TEMPORARY test hook: queues the same host message MakeCode sends
    // for a structured commandRequest (name + input) so the full
    // conversion -> companion -> native response -> AgentCommand path
    // can be exercised without the editor. Removed once tested.
    void injectMakeCodeCommandRequestForTest(
        const std::string& requestId, const std::string& name,
        const std::string& inputJson);

    // Eject path: closes the control, destroys the window and
    // joins the STA thread. Idempotent.
    void shutdown();

} // namespace mc::cbwebview
