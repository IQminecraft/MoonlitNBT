#pragma once
//
// Moonlit NBT Client - chat text box reading + the chat send choke point
//
// WHY THIS EXISTS
// ---------------
// A chat line that starts with our prefix must never reach the server. Two
// mechanisms cover that, and only these:
//
//   1. THE KEYBOARD HOOK (inputhook.cpp) decides on Enter, from the union of
//      the text it watched being typed and the text the BOX actually holds.
//      Reading the box removes the "I did not see the chat open" hole (IME,
//      paste, on-screen chat button, ...), and clearing the box is what stops
//      the game from sending a swallowed line: this build polls key state, so
//      swallowing Enter alone is not enough.
//
//   2. THE SEND DETOUR (`sendhook>0`, where sig::chatSendTarget() resolves).
//      Hooking `ChatScreen::sendChat` sees the outgoing std::string and refuses
//      the original call, so no packet is built for a client command.
//
// Everything else that used to live here was removed: the TextPacket builder
// hook and the text-box `textOut` vtable hook both crashed the game and were
// disabled in shipping code (dead code with profile entries).
//
#include <functional>
#include <string>

namespace mc::chatinput {

    // Installs the send detour when `sendhook>0` and the signature resolves, and
    // starts the box-scanner thread. Never throws. A build where nothing could
    // be hooked is not fatal: the keyboard hook still intercepts.
    bool init();

    // True when the send detour is installed.
    [[nodiscard]] bool active();

    // Sends one line as the player. Must run on the game thread.
    // On 70/71 a slash line goes through the game's own typed
    // slash-command handler (the NonOwner<ClientInstance> triple
    // captured by the send detour, which survives the chat
    // screen closing), or, when no triple was captured, through
    // the internal command-execute wrapper built from the live
    // ClientInstance. A slash line is NEVER sent as a TextPacket
    // on those builds: typed slash commands do not take that
    // path and the server ignores them there. A non-slash line
    // replicates sendChat's tail from the live ClientInstance
    // (TextPacket factory + packet sender), so no chat screen
    // needs to exist or have existed. Other builds fall back to
    // calling ChatScreen::sendChat on the instance captured by
    // the send detour, which requires a live captured instance.
    // Returns false when no path could hand the line to the game.
    bool sendLine(const std::string& line);

    // Slash line through the internal execute wrapper ONLY
    // (70/71), capturing the command result byte the typed
    // handler reads from the wrapper out struct (out[0] != 0
    // is success; handler 71 0x772e344/0x772e3d5). For query
    // commands (testforblock) whose caller needs the actual
    // match result, not just "handed to the game". Returns
    // false when the wrapper path could not run; *success is
    // only written on true.
    bool sendLineWithResult(const std::string& line,
                            bool* success);

    // Local player display name (LocalPlayer+0xc00, verified
    // 70/71); empty when unreadable / not in world.
    [[nodiscard]] std::string localPlayerName();

    // Local player world position (Actor Vec3* at the profile's
    // entity.actorPosition offset, same field the spawn path
    // reads on ServerPlayer). False when unreadable / not in
    // world / implausible.
    [[nodiscard]] bool localPlayerPosition(float out[3]);

    // Registers a listener for lines the PLAYER sends through the
    // sendChat detour (chat lines and slash commands alike; client
    // commands we intercept are NOT reported). Lines sent by
    // sendLine() bypass the detour and are never reported, so a
    // listener that forwards lines back into the game cannot loop.
    // Pass an empty function to clear. The listener runs on the
    // thread that called sendChat, after the original ran; keep it
    // short and non-blocking.
    void setSentLineListener(
        std::function<void(const std::string&)> listener);

    // Human-readable state for the log.
    [[nodiscard]] std::string status();

    // ---- READING THE CHAT TEXT BOX (the send-side truth)
    //
    // The keyboard hook decides "is this a client command?" from the text it watched
    // the player type, which fails when the chat was opened any other way (the
    // on-screen button, a different key, an IME, a paste before the box was
    // noticed). Reading the box removes that state machine from the decision: the
    // box holds the text the game is actually about to send.
    //
    // Returns false when the box cannot be located or validated this call, so the
    // caller can fall back to its own accumulation instead of guessing.
    [[nodiscard]] bool readBoxText(std::string* out);

    // Clears the box's text in place. Called after a command is intercepted so that
    // a second Enter cannot send the same line: the hook swallows Enter, but the
    // characters are already IN the box, and if the UI does not close (or the player
    // presses Enter again) the game would send them.
    bool clearBoxText();

    // Locates the chat text box object, or returns false WITHOUT grabbing anything.
    //
    // Rules, in order:
    //   * the object already held is re-validated and kept while it holds
    //   * a search runs only when that validation FAILED
    //   * the search must narrow to exactly ONE candidate that also matches
    //     `typedHint` (the text the keyboard hook watched being typed); zero or
    //     several candidates means REFUSAL
    //
    // BLOCKING: the walk is 2.3 GB / several seconds, and the worker loop is also
    // the thread that PUMPS THE KEYBOARD HOOK. Running it there stalled the hook
    // exactly long enough for Enter to be delivered straight to the game --
    // observed live: `.nbt help` reached the server while a scan was in flight.
    // Use `requestBoxScan` instead, which hands the work to its own thread.
    bool ensureBoxObject(const std::string& typedHint = {});

    // Asks the scanner thread to find the box, using `typedHint` to tell the live
    // box from stale copies. Returns immediately; safe to call from the worker loop
    // and from the keyboard callback.
    //
    // Repeated calls while a scan is already running are coalesced: the newest hint
    // wins, and at most one walk is ever in flight.
    void requestBoxScan(const std::string& typedHint);

    // Stops the scanner thread. MUST be called before the module is unloaded: the
    // thread runs this DLL's code. Idempotent.
    void shutdown();

    // Whether the box object is ALREADY known, without ever scanning.
    //
    // The chat text box only exists once a world is loaded, so this doubles as a
    // cheap "is the player in a world?" probe. It deliberately never scans: the
    // caller may ask a few times a second, and the heap walk costs seconds.
    [[nodiscard]] bool boxObjectKnown();

} // namespace mc::chatinput
