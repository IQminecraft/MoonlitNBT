#pragma once
//
// Moonlit NBT Client - diagnostic output sink
//
// THIS IS NOT A COMMAND CHANNEL.
//
// An earlier version let the user drive the client by appending lines to a text
// file. That was removed: the objective is hotkey operation, and editing a text
// file mid-game was unusable in practice. There is now NO input path here -- the
// client only writes.
//
// What remains is a plain-text mirror of everything the client reports, written
// next to the log:
//
//     MoonlitOut.txt   <- responses appended here (output only)
//     MoonlitNBT.log   <- the full log
//
// It exists because the game's chat is not reachable for 1.26.63.01 (the
// `displayClientMessage` string does not exist and Horion's ClientInstance
// signatures return 0 hits), so the on-screen banner is the only feedback the
// player gets and this file is how a test can read the same messages back.
//
#include <string>
#include <string_view>

namespace mc::diagout {

    // Opens the output file next to the log and truncates it.
    void init();

    // Appends one line. Thread-safe; never throws.
    void write(std::string_view line);

    [[nodiscard]] const std::wstring& path();

} // namespace mc::diagout
