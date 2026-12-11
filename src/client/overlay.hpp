#pragma once
//
// Moonlit NBT Client - in-game feedback overlay
//
// WHY THIS EXISTS
// ---------------
// The client must show, INSIDE the game, that it injected and whether
// `.nbt save` / `.nbt load` succeeded. The natural channel is the game's chat,
// but for 1.26.63.01 the chat display path is not pinned: the strings
// `displayClientMessage` / `addMessage` / `ChatScreen` are absent or have zero
// xrefs, and Horion's 1.20 `ClientInstance` signatures return 0 hits.
//
// Drawing INTO the game is also expensive here: this build is RenderDragon
// (D3D12 + nvwgf2umx), so an in-engine overlay means writing a D3D12 renderer.
//
// A layered TOPMOST window needs neither, and it is PROVEN to work over this
// game (verified live: OCR read the probe banner back off a screenshot while the
// game was in the foreground). It carries:
//
//   * WS_EX_LAYERED + a colour key  -> only the banner is visible
//   * WS_EX_TOPMOST                 -> above the game's borderless window
//   * WS_EX_TRANSPARENT + NOACTIVATE-> click-through, never steals input
//
// Text is drawn with a NON-antialiased font on an OPAQUE band. Antialiased
// glyph edges would blend toward the colour key and leave pink fringes (that is
// exactly what garbled the first probe's OCR: "M00 ... OVE}LAY{PRO"), whereas
// every pixel of an opaque band is either the band colour or the glyph colour.
//
#include <string>

namespace mc::ui {

    // Starts the overlay thread. Safe to call once from initialize().
    void init();

    // Queues a message to display for `ms` milliseconds. Thread-safe and
    // non-blocking; never throws. Colour codes (SECT + letter) are stripped,
    // because this renders plain text.
    void toast(std::string text, int ms = 6000);

    // Convenience for the two shapes used everywhere.
    void ok(std::string text);     // green banner, 5 s
    void fail(std::string text);   // red banner, 9 s

    // The banner is drawn only while the game owns the foreground window: it is a
    // TOPMOST layered window, and nothing this client draws may appear on top of
    // other applications. Expired messages are dropped by the same timer.

    // Stops the overlay thread and destroys the window.
    void shutdown();

} // namespace mc::ui
