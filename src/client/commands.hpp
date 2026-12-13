#pragma once
//
// Moonlit NBT Client - the `.nbt` / `.eject` command layer
//
// WHY THIS EXISTS
// ---------------
// Operations are reachable from the game's chat, and the same actions also have
// hotkey defaults (see hotkeys.hpp):
//
//     .nbt help     show the command list
//     .nbt save     put the held item's SNBT in the chat AND on the clipboard
//     .nbt load     apply the NBT held by the client to the held item
//     .nbt snbt     apply the CLIPBOARD's SNBT to the held item
//     .nbt dump     write the remembered SNBT out
//     .items [f]    open the ITEM LIST panel inside the ClickGui (.item is an alias)
//     .give <item>  give that item to an EMPTY inventory slot (held stack if full)
//     .eject        unload the client
//
// PREFIX POLICY (decided, see ownsPrefix in commands.cpp):
//   * the prefix is FIXED to '.' -- the configurable-prefix idea was dropped,
//     because a configurable prefix and "`.item` is also ours" contradict each
//     other (a user setting the prefix to '.' would silently own a different set);
//   * a prefix is owned only at a WORD BOUNDARY, so `.giveaway` stays normal chat;
//   * unknown `.` words are NOT owned (fail-open: they are ordinary chat), while
//     every known prefix is fail-closed (never forwarded, even if execution fails).
//
// The ACTIONS are separated from the TRANSPORT that triggers them on purpose:
// the SAME action is reachable from a hotkey (F6) and from a chat line
// (`.nbt save`). Duplicating the bodies would let the two drift, and the chat
// path is exactly where a divergence would go unnoticed.
//
// All output goes through `say*`, which posts to the client-only chat and falls
// back to the overlay. Nothing here ever builds or sends a packet.
//
#include <functional>
#include <string>

namespace mc::commands {

    // ---------------------------------------------------------------- prefixes
    // The client owns these chat prefixes. A line starting with one of them is
    // intercepted BEFORE the server ever sees it (see chatinput.cpp).
    [[nodiscard]] bool isClientCommand(const std::string& line);

    // ---------------------------------------------------------------- output
    // All three log, write to the output file, and print to the client chat.
    void say(const std::string& msg);
    void sayOk(const std::string& msg);
    void sayFail(const std::string& msg);

    // --------------------------------------------------------------- actions
    // Each returns true on success. They may be slow (the first save scans the
    // heap for the player), so they must NOT run on the game thread.
    bool actionSave();
    bool actionLoad();
    bool actionLoadSnbt();
    bool actionDump();
    bool actionToggleCapture();
    bool actionEject();
    void actionHelp();

    // Module-existence check for `.bind`. Installed by the client at startup.
    //
    // The parser is linked into the TEST executables, which do not link the module
    // system, so it cannot call `ModuleMgr` directly. When no checker is installed
    // (tests) the name is accepted as-is.
    void setModuleChecker(std::function<bool(const std::string&)> checker);

    // ----------------------------------------------------- item list / give
    // TOGGLES the separate Items window (`.items` again closes it). `filter` may
    // be empty and seeds the search box when the window opens.
    // The UI layer is reached through `uilink` (a callback), so this file has no
    // dependency on the module/render layer.
    bool actionItems(const std::string& filter);

    // Gives `itemName` ("minecraft:diamond_sword" or a bare "diamond_sword") to
    // the HELD slot and returns a one-line human readable result. Used by both
    // `.give` and the item browser's click. CLIENT-SIDE, like `.nbt load`.
    std::string giveItem(const std::string& itemName, int count);

    // Variant-aware give for the item browser: `aux` and the tag SNBT travel as
    // DATA, never through a `.give` chat line -- a tag contains spaces, quotes and
    // colons that the line parser would mangle. Runs on the worker thread, like
    // every other action, so the render thread never touches the give path.
    void enqueueGive(std::string id, int aux, std::string tagSnbt, int count);

    // Runs `line` immediately. Returns false when the line is not ours.
    bool executeNow(const std::string& line);

    // ---------------------------------------------------------------- queue
    // A command is INTERCEPTED on the game thread (inside the send hook) but
    // must be EXECUTED on our worker thread: `save` walks the heap for several
    // seconds, which on the game thread would freeze the game. So the hook only
    // enqueues, and the worker loop drains.
    void enqueue(std::string line);

    // Executes everything queued. Called from the client worker loop.
    // Returns how many commands ran.
    int drain();

} // namespace mc::commands
