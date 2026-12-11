#pragma once
//
// Moonlit NBT Client - client-only chat output
//
// WHY THIS EXISTS
// ---------------
// The objective moves every hotkey action into the in-game chat, and requires
// that chat to stay CLIENT-SIDE: nothing we print may reach the server. This
// module owns the OUTPUT half -- appending a line to the game's own chat log
// without constructing or sending any packet.
//
// HOW (all measured on 1.26.63.01 -- see docs/chat_re.md)
// ------------------------------------------------------
//   * `GuiData::GuiMessages` is a `std::vector` at `GuiData+0x150`
//     (first/last/end at +0x150/+0x158/+0x160), element size 0x110, and the
//     message text is the `std::string` at element+0x08.
//   * `GuiData::_addMessage` (0x140E8BFF0) appends a GuiMessage and trims the
//     log to 100 entries.
//   * `GuiMessage`'s copy constructor (0x140E990F0) deep-copies, so a new line is
//     built by copying a REAL message and replacing only its text. Every field
//     the renderer reads (colours, timings, author) therefore stays correct --
//     inventing them from zeroes would risk an invisible or malformed line.
//
// The addresses came from a hardware write watchpoint on `GuiData+0x158`, not
// from a signature: Flarial's 1.26.x signatures are for 1.26.0-1.26.3 and hit
// nothing in this build.
//
#include <cstdint>
#include <string>

namespace mc::chat {

    // Locates `GuiData` and logs the result. Never throws.
    bool init();

    // True once `GuiData` has been located and still validates.
    [[nodiscard]] bool available();

    // Drops the cached pointer so the next call re-locates it (the game may
    // rebuild GuiData, e.g. on a resolution change).
    void invalidate();

    // The validated `GuiData*`, or nullptr.
    //
    // Exposed because GuiData is the ONE object this client locates reliably (by
    // the ScreenSize/ScreenSizeScaled/GuiScale relationship). Callers that need a
    // neighbour of ClientInstance can search for whoever points at this instead of
    // guessing, which is what chatinput does.
    [[nodiscard]] void* guiDataAddress();

    // Appends one client-only line to the game's chat.
    //
    // Runs on the game thread, because `_addMessage` touches game objects that
    // the renderer also reads. Returns false (and appends nothing) when the chat
    // cannot be used, so callers can fall back to the overlay.
    bool post(const std::string& text);

    // Human-readable state for the log.
    [[nodiscard]] std::string status();

    // Incremental GuiData search.
    //
    // The full heap walk takes ~10 s, and it used to run as one call on the worker
    // thread -- the thread that also services chat commands, so a command issued
    // right after injecting waited for the whole walk. `init()`/`post()` only START
    // it; the worker loop advances it with this small budget. Lines posted in the
    // meantime are queued and flushed as soon as the address is known.
    [[nodiscard]] bool scanPending();
    bool               scanStep(std::uint64_t budgetUs);
} // namespace mc::chat
