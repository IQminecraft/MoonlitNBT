#pragma once
//
// Moonlit Client - CodeBuilder module (World)
// -------------------------------------------
// The retail executable still contains the whole Education /
// Code Builder stack (/agent and /codebuilder commands, the
// CodeBuilder interpreter, agent instruction systems); a normal
// world just fails the education gates. Those gates are three
// bool slots on the LevelData-like object the Level holds at
// +0x90 (shared_ptr at +0x80, raw pointer at +0x90, returned by
// the Level vtable +0x568/+0x570 getter):
//
//   obj vtable +0x20  isCodeBuilderEnabled (agent spawn gate 2)
//   obj vtable +0x30  checked by /agent create before spawning
//   obj vtable +0x48  isEducationEditionLevel (agent spawn gate 1,
//                     also behind the Level vtable +0x900 wrapper)
//
// (71: agent spawn body 0x32db5b0 gates at 0x32db622/0x32db654,
// /agent create 0x2723b10 gate at 0x2723b8a; 70 is byte-identical
// in shape. See findings-agent-summon.md.)
//
// While ON, this module hooks those three slot functions and
// returns true -- but only when `this` is the captured LevelData
// object of the current world; any other caller/instance goes
// through the original, so a shared leaf function cannot leak
// the bypass elsewhere. The education flags themselves are
// never written. OFF disables the hooks and restores vanilla.
//
// The object only exists inside a world, so enabling on the
// main menu (or restoring ON from MoonlitConfig.txt at inject)
// arms a pending state that onTick completes once a world is
// loaded. Only builds with pinned agent gates (retail 70/71)
// are supported; Education passes its gates natively and
// Preview's layout is unpinned, so the module stays inert there
// instead of guessing offsets.
//
// Registration gate: /codebuilder (and the other education
// commands) are only *registered* when isEducationEditionLevel()
// passes while the command registry is built on world entry --
// before the runtime hooks above can exist, so hooking alone
// left /codebuilder an unknown command (/agent registers
// unconditionally; only its execution is gated). While ON, the
// module therefore also NOPs the registration je
// (Profile::codebuilderRegGate, bytes verified) immediately in
// onEnable -- before world entry when toggled on the menu or
// restored from config at inject -- and restores it on OFF /
// destruction. Toggling ON inside a world only takes effect for
// registration after re-entering the world (the registry is
// rebuilt then); that is logged. A failed patch is logged and
// leaves the runtime hooks working as before.
//
// AvailableCommands mask + flags-clear: registration alone did
// not surface the commands (real-hardware report 2026-12-19:
// menu ON -> world entry still gave the permission-level error
// for /agent and no completion for either). Two more layers:
// the AvailableCommands serializer drops flags&0x14 commands
// (mask rewritten 0x14->0x10, Profile::codebuilderAvailMask),
// and the registration helper only clears flag bits 1-3 in
// Education, so /agent (flags=6) and /codebuilder (flags=4)
// keep the bit2 origin-kind block that rejects player-issued
// commands. While ON the module also NOPs that helper's je
// (Profile::codebuilderFlagsClearGate) so registration clears
// bits 1-3 like Education. The permission=1 requirement on
// /agent is NOT removed by any of this and remains.
//
// Direct screen open + spawn buttons: the settings carry two
// Action buttons. "Open Code Builder" calls the game's own
// screen opener (Profile::codebuilderOpenScreen) directly --
// no education gate inside it, no command involved -- and then
// pushScreen's the result through the ScreenController
// (NonOwnerPointer from vcall(*(LocalPlayer+0xdb0), +0x660),
// hasScreen +0x1f8, push +0xc8(&screen, 0), ownership moves;
// 70/71 identical). The opener alone only creates the screen:
// the /codebuilder execute caller does exactly that and never
// displays anything, which is how the first version behaved
// on real hardware (created, alive, invisible, 2026-12-20).
// Our own ClickGui / settings window close before the push so
// they cannot cover the screen or swallow its Esc. And
// "Spawn Agent" goes through commands::enqueueSummon
// ("minecraft:agent"), whose per-spawn gate NOPs need no
// module state. Both queue a pending flag that onTick (game
// thread) consumes; the module therefore dispatches even while
// OFF, so the buttons work without toggling the gates on.
//
// UI definition supply: retail has no code.code_screen JSON UI
// definition, so onEnable (menu toggle / config restore at inject)
// and every Open press ensure the embedded MoonlitCodeBuilderUI
// resource pack is installed and registered globally
// (codebuilder_pack_install.hpp). First install/repair applies on
// the next game start and is announced by log + toast; the
// null-root guard in openScreenNow stays as the crash safety net
// and its warning distinguishes "installed, restart pending" from
// "installed but not applied".
//
// WebView enablement (案A): even pushed, the screen stayed
// invisible in retail -- a platform singleton gate
// (vtable +0x9b0, false stub in retail) prevents both
// WebviewSystem creation at startup (holder+0x60 stays null,
// so the controller ctor's navigate silently does nothing and
// no HTML loads) and web_view_renderer drawing. While ON, and
// again on every Open press (the button works while OFF),
// the module swaps that slot to the exe's own return-true
// stub (original saved, restored on OFF / destruction, left
// alone when already true). The holder is only reachable from
// the UI root control at controller+0xbf0 (root->[+0x20]+0x18
// embedded lock; the opener's game argument is a different
// object and feeding it in failed on real hardware
// 2026-12-20), which exists only once the controller ctor
// runs, so a hook on the controller navigate function
// (Profile::webviewNavigate, installed while ON and around
// the Open press while OFF) creates WebviewSystem into
// holder+0x60 when null -- replicating the startup sequence
// exactly (game allocator, base ctor, derived vtable, zeroed
// tail, [+0xb8]=[holder+0x30]; see game_profile.hpp) -- and
// then calls the original navigate. A
// validation failure only logs a warning: the screen still
// opens as before, and no half-built object is ever stored.
// The created system is game-owned and survives OFF (live
// WebView instances may reference it); only the gate slot is
// restored, so toggling OFF with the screen open stops the
// renderer again. Retail 70/71 only; elsewhere inert.
//
// MultiAgent: the 1-agent limit is only the existing-agent
// reuse branch in the spawn body and in /agent create. With
// the module ON and MultiAgent ON, both branches are patched
// to always create (Profile::agentReuseGate /
// agentCreateReuseGate) and restored when either goes OFF.
// MaxAgents caps spawns through the EntityList/button path
// (commands::spawnNow consults this module); the count is a
// per-world session count of successful spawns, because there
// is no live-entity enumeration with owner information to count
// from -- agents created by /agent create, already present in
// the world, or removed again are not reflected. Command
// targeting uses a single AgentID slot, so /agent commands
// still address only the newest agent.
//
#include <atomic>
#include <cstdint>

#include "module.hpp"

namespace mc::modules {

    class CodeBuilder : public IModule {
    public:
        CodeBuilder();
        ~CodeBuilder() override;

        void onEnable() override;
        void onDisable() override;
        void onTick() override;

    private:
        // Queued button presses (steady-clock ms of the click, 0 =
        // none). Set from the settings UI draw, consumed by onTick
        // on the game thread; stale presses (clicked on the menu,
        // where onTick does not run) expire instead of firing on
        // world entry.
        std::atomic<std::int64_t> pendingOpenMs_{0};
        std::atomic<std::int64_t> pendingSpawnMs_{0};

        void openScreenNow();
        void spawnAgentNow();
        // WebView gate (singleton vtable+0x9b0) -> return-true
        // stub. True when the gate reads true afterwards
        // (already true counts, and is left untouched).
        bool ensureWebViewGate();
        // Restores the saved gate slot when this module swapped
        // it. Called on OFF and destruction (eject).
        void restoreWebViewGate();
        // Installs the controller-navigate hook whose detour
        // creates WebviewSystem (holder resolved from the root
        // control at controller+0xbf0, exactly as the exe's
        // navigate getter does) before the original navigate
        // runs. Permanent while ON (so /codebuilder works too);
        // the Open press installs it temporarily while OFF.
        // True when the hook is in place. Failure only warns;
        // the screen still opens as before.
        bool installWebViewNavigateHook();
        // Removes the navigate hook (OFF / destruction, and
        // after a temporary Open-press install).
        void removeWebViewNavigateHook();
        // Post-push diagnostics from the controller captured by
        // the navigate detour (screen+0x10 is a refcount pair,
        // 0x100000001 on real hardware, not the controller):
        // state (+0xda8 / +0xdd1) and final URL (+0xd80) when
        // the captured controller validates; da8=2
        // (memory-warning modal, which hides the webview) is
        // called out.
        void logScreenDiagnostics(void* screen);
        // Applies/restores the two MultiAgent reuse patches to
        // match (enabled && multiAgent_). Called from onTick so a
        // settings toggle takes effect the same frame, and from
        // onDisable/destruction via restoreMultiAgent().
        void syncMultiAgent();
        void restoreMultiAgent();

        // Settings (persisted except the Action buttons).
        bool selfHostedWebView_{true};
        bool captureDelegate_{false};
        bool companionProbe_{false};
        bool companionProbeOpened_{false};
        int  companionDebugStage_{0};
        std::int64_t companionDebugNextMs_{0};
        bool multiAgent_{false};
        int  maxAgents_{8};

        // Hooks installed and enabled for the current world object.
        bool installed_{false};
        // Registration je currently NOPed by this module.
        bool regPatched_{false};
        // AvailableCommands mask byte currently rewritten (0x14->0x10).
        bool availPatched_{false};
        // Flags-clear je currently NOPed by this module.
        bool flagsPatched_{false};
        // WebView gate slot currently swapped by this module,
        // with the slot address and original function to restore.
        bool  webviewGateSwapped_{false};
        void* webviewGateSlot_{nullptr};
        void* webviewGateOriginal_{nullptr};
        // A WebView gate + navigate-hook ensure from onTick is
        // owed (set on ON and on world change; the Open press
        // always ensures directly).
        bool webviewTickPending_{false};
        // Navigate hook installed permanently (module ON), as
        // opposed to a temporary Open-press install while OFF.
        bool navigateHookPermanent_{false};
        // MultiAgent reuse branches currently patched by this module.
        bool reusePatched_{false};
        bool createReusePatched_{false};
        // Last MultiAgent desired state a sync was attempted for;
        // a failed sync is not retried until the desired state
        // flips, so a byte mismatch cannot spam every tick.
        int multiSyncAttempted_{-1};
        // Unsupported-build warning already logged (do not spam).
        bool warnedUnsupported_{false};

        // Session agent count for the MaxAgents cap (successful
        // spawns through commands::spawnNow since entering the
        // current world; reset when the gate object changes).
        std::atomic<int> spawnedAgents_{0};
        void*            lastGateObj_{nullptr};

        // Weak reference to the last opened Code Builder screen
        // (control block; the weak count is ours to release).
        // While its use count is >0 the screen is treated as still
        // open and a second press only warns -- pressing again
        // within a few seconds forces a fresh open, in case the
        // game keeps the closed screen alive somewhere.
        void*        screenControl_{nullptr};
        std::int64_t screenWarnMs_{0};
    };

    // .bind codebuilder-open <key>: queue an Open press
    // (same path as the settings Action button).
    void requestCodeBuilderOpen();

} // namespace mc::modules
