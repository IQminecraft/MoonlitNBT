#pragma once
//
// Moonlit NBT Client - the `.nbt` / `.eject` command layer
//
// WHY THIS EXISTS
// ---------------
// Operations are reachable from the game's chat. (The old F5-F9 NBT hotkeys
// were removed; only F10 eject keeps a hotkey, see hotkeys.hpp.)
//
//     .nbt help     show the command list
//     .nbt save     put the held item's SNBT in the chat AND on the clipboard
//     .nbt load     apply the CLIPBOARD's SNBT to the held item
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
// The ACTIONS are separated from the TRANSPORT that triggers them on purpose,
// so a future trigger can reuse the same bodies instead of duplicating them.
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

    // Spawns entity type `id` ("minecraft:pig") next to the authoritative
    // player by calling the game's own /summon spawn entry point directly
    // (profile entitySpawn) -- no chat line is sent, so no ChatScreen
    // capture is needed and types the command parser would reject can
    // still spawn when they carry a factory function. Executed by
    // drainSpawn() on the game thread. Result/failure via say*.
    void enqueueSummon(std::string id);

    // Agent-count cap hook for the CodeBuilder module's MultiAgent
    // limit. spawnNow consults `check` before spawning
    // minecraft:agent (return false + a refusal line to block the
    // spawn) and calls `onSpawned` after a successful agent spawn,
    // so the module can keep its session count. Both run on the
    // game thread inside drainSpawn. Installed/cleared by the
    // module (nullptr clears); the command layer itself has no
    // module dependency, same pattern as setModuleChecker.
    void setAgentCapCheck(
        std::function<bool(std::string& refusal)> check,
        std::function<void()> onSpawned);

    // Executes queued summons. MUST run on the game (render) thread:
    // the spawn path resolves items through the TLS ItemRegistry
    // context, which our worker thread does not have -- calling it
    // there hits the game's null-shared_ptr deadc0de assert
    // (2026-12-19 allay crash, exe+0x31de8f9). Called from the
    // render bridge detour.
    int drainSpawn();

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
