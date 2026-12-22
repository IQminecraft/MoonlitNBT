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

    // Installs the send detour when `sendhook>0` and the signature
    // resolves. Never throws. A build where nothing could be hooked
    // is not fatal: the keyboard hook still intercepts. (The chat
    // text box heap scan was removed in v1.1.0.)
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

    // Releases captured state. Idempotent; call before unload.
    void shutdown();

} // namespace mc::chatinput
