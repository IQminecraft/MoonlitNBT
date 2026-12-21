#pragma once
//
// Moonlit Client - persistent module config
// ------------------------------------------
// Module enabled states and setting values are stored in
// MoonlitConfig.txt next to the DLL (the same place MoonlitFlags.txt
// lives), so they survive a game restart / re-inject like other
// clients. The file is a plain INI-like text:
//
//   [FlatLayers]
//   enabled=1
//   Biome=1
//   Keybind=0
//   Layers=minecraft:bedrock*1;minecraft:dirt*2
//
// Enum settings are stored by name, numbers as plain numbers, bools
// as 1/0. Loading is forgiving: a missing file means defaults, and
// unknown modules/settings or unparseable values are skipped, so a
// corrupt or hand-edited file can never break inject. Saving happens
// on every module toggle / setting change (see module.cpp) and is
// suppressed while loading so a restore cannot rewrite the file
// half-applied. Modules whose enabled state is an action rather than
// a state (Eject) or a transient UI (ClickGui) opt out through
// IModule::setPersistEnabled(false); their settings/keybind are
// still saved.
//
#include <string>

namespace mc::modules::config {

    // Full path of the config file (DLL directory + MoonlitConfig.txt),
    // or empty when the DLL directory cannot be determined.
    [[nodiscard]] std::string path();

    // Applies the saved state to every registered module: settings
    // first, then enabled states, so onEnable already sees the
    // restored values. Call after registration and
    // after the built-in defaults, before the world is entered.
    void load();

    // Writes the current state of every registered module. No-op
    // while suppressed (during load) or before any module exists.
    void save();

    // True while load() is applying values; save() is a no-op then.
    [[nodiscard]] bool suppressed() noexcept;

} // namespace mc::modules::config
