#pragma once
//
// Moonlit Client - runtime test switches (MoonlitFlags.txt)
// ---------------------------------------------------------
// A few behaviours can only be judged in the game, and rebuilding + re-injecting
// the DLL for every variant is slow. This file reads `MoonlitFlags.txt` from the
// DLL's own directory ONCE and exposes the switches.
//
// The file is optional; when it is missing everything keeps its default. Format:
//
//     # comments allowed
//     fill=1          # 0 disables rectangle fills entirely
//     text=1          # 0 disables queued text
//     fillmode=1      # 1 = fill inside flushText (before text)
//                     # 2 = fill in the UI-context constructor (start of the pass)
//     itemicon=0      # 0 = no item icons (default), 1 = one known block (probe),
//                     # 2 = the whole grid
//
// The flags are for DIAGNOSIS: the shipped default is every feature on, mode 1.
//
#include <string>

namespace mc::flags {

    struct Flags {
        bool fill{true};
        bool text{true};
        int  fillMode{1};
        bool probe{false};   // log the first few fill/text operations in detail
        // Draws a marker (a filled bar + a big string) at the centre of the screen
        // once per frame. Used to answer "does anything we append render at all,
        // and in which coordinate space" without guessing.
        bool marker{false};
        // Also draw the marker's filled bar (tests the fill path separately).
        bool markerFill{false};
        // Which text API to queue with: 5 = drawText (explicit font, string_view;
        // the game's own path) or 4 = drawDebugText (context font, owned string).
        int textApi{5};
        // Chat-send detour: 0 = off, 1 = observe only, 2 = intercept.
        //
        // 2 is the shipping default: where `sig::chatSendTarget()` resolves, the
        // detour is the primary command choke point. At >= 2 the keyboard hook
        // deliberately leaves Enter alone so the detour is the only decider.
        int sendHook{2};
        // Chat-box heap scan: 0 = off. The scan walks ~2.3 GB and never finds the
        // box on this build (chatBoxVtable=0), so leaving it on is pure load.
        bool boxScan{false};
        // Item icons in the item grid: 0 = off, 1 = ONE known block at the first
        // cell (the coordinate/timing probe), 2 = every visible cell.
        // Both stages use the game's own item renderer; a failure leaves the cell
        // empty, never filled with a placeholder image.
        // 2 is the shipping default (verified in game on 1.26.70.03).
        int itemIcon{2};
        // Performance counters (see core/perf.hpp). OFF by default: when off each
        // counter is one relaxed load, so the measurement cannot become the cost.
        // `perf=1` turns on a single summary line every 5 seconds.
        bool perf{false};
        // P1-4 identity diagnostics. When on, ONE fresh LocalPlayer heap scan
        // (worker thread) compares its result with the pointer the ClientInstance
        // slot produced, logs every candidate, then stops. It is deliberately
        // one-shot: the scan is a ~12.5 s full-heap walk on the worker loop, and a
        // periodic version starved hotkeys/commands (2026-12-13). Default OFF.
        bool ciDiag{false};
    };

    // Reads the file on first use; never throws.
    [[nodiscard]] const Flags& get();

    // For the log line at startup.
    [[nodiscard]] std::string describe();

} // namespace mc::flags
