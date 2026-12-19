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
// HOW (all measured on 1.26.63.01 -- see offline analysis notes)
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
    // On builds where the profile pins the ClientInstance (Education), this is
    // read from the CI's shared_ptr member; on older builds it is the incremental
    // heap scan. Exposed because chatinput uses GuiData as an anchor to find a
    // neighbour of ClientInstance.
    [[nodiscard]] void* guiDataAddress();

    // Appends one client-only line to the game's chat.
    //
    // Runs on the game thread, because `_addMessage` touches game objects that
    // the renderer also reads. Returns false (and appends nothing) when the chat
    // cannot be used, so callers can fall back to the overlay. The caller
    // blocks up to `timeoutMs` waiting for the game thread to pick the job
    // up (and holds the post mutex meanwhile), so banner-style callers on a
    // latency-sensitive path pass a short timeout instead of the default.
    bool post(const std::string& text, int timeoutMs = 8000);

    // Human-readable state for the log.
    [[nodiscard]] std::string status();

    // Incremental GuiData search (retail/Preview only).
    //
    // Education resolves GuiData through the ClientInstance instead; there
    // `scanPending` only reports queued lines that can now be flushed, and
    // `scanStep` flushes them without touching the heap. The worker loop calls
    // both with a small budget, so a command issued right after injecting is not
    // stuck behind a ~10 s walk.
    [[nodiscard]] bool scanPending();
    bool               scanStep(std::uint64_t budgetUs);
} // namespace mc::chat
