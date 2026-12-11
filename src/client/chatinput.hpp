#pragma once
//
// Moonlit NBT Client - chat SEND interception (client-side command channel)
//
// WHY THIS EXISTS
// ---------------
// The objective requires that a chat line starting with our prefix never reaches
// the server: the player types `.nbt save`, the client must stop it there, run
// the command locally, and answer in the local chat.
//
// HOW (measured on 1.26.63.01)
// ----------------------------
//   * The 419-slot object reachable from a module global is `ClientInstance`:
//     its `+0x1C8` holds a heap object with an 8-slot vtable, i.e. a
//     `LoopbackPacketSender` (the same 8-slot interface Horion patches).
//   * Every outbound packet goes through that object's vtable slot 2
//     (`sendToServer`), so patching ONE slot gives us a choke point that is
//     cheaper and far safer than an inline hook in game code.
//   * `Packet::getId` is vtable slot 1, so a packet can be identified without
//     knowing any class layout. Bedrock's id 9 is TextPacket.
//
// Dropping the call is what "blocked before the server" means: the packet object
// still exists, but no connector ever sees it.
//
#include <string>

namespace mc::chatinput {

    // Locates ClientInstance and the packet sender, then patches the send slot.
    // Never throws. Returns false (and hooks nothing) when the chain does not
    // validate, so the client keeps working without chat commands.
    bool init();

    [[nodiscard]] bool active();

    // Diagnostics: how many outbound packets have passed through the hook, and
    // how many of them were OUR commands and therefore never forwarded.
    [[nodiscard]] unsigned long long seenPackets();
    [[nodiscard]] unsigned long long blockedPackets();

    // Human-readable state for the log.
    [[nodiscard]] std::string status();

    // ---- READING THE CHAT TEXT BOX (the send-side truth)
    //
    // The keyboard hook used to decide "is this a client command?" from the text it
    // had watched the player type. That state machine is what let commands through:
    // it only accumulates after it has SEEN the key that opened the chat, so a chat
    // opened any other way (the on-screen button, a different key, an IME, a paste
    // before the box was noticed) leaves `pending` empty and the command is sent.
    // Observed in play: `.nbt help` appeared in the chat log twice as a real player
    // message while only one interception was logged.
    //
    // Reading the box removes the state machine from the decision. The box holds the
    // text the game is actually about to send, whatever route put it there.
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
    // Refusal is the safe outcome and the caller is built for it: the keyboard hook
    // decides interception on the union of this box and its own accumulation, so a
    // missing box costs nothing except the cases only the box can see (text pasted
    // or IME-composed before the hook noticed the chat had opened).
    //
    // `typedHint` empty means "nothing is being typed", and then no search is
    // attempted at all -- without a line to match against, a vtable hit cannot be
    // told apart from a stale copy of the same vtable.
    //
    // BLOCKING, AND THAT IS WHY IT IS NOT CALLED FROM THE WORKER LOOP ANY MORE.
    // The walk is 2.3 GB / several seconds, and the worker loop is also the thread
    // that PUMPS THE KEYBOARD HOOK. Running it there stalled the hook exactly long
    // enough for Enter to be delivered straight to the game -- observed live:
    // `.nbt help` reached the server while a scan was in flight. Use
    // `requestBoxScan` instead, which hands the work to its own thread.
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
    // cheap "is the player in a world?" probe for the HUD logo. It deliberately
    // never scans: the logo thread asks a few times a second, and the heap walk
    // costs seconds.
    [[nodiscard]] bool boxObjectKnown();

} // namespace mc::chatinput
