#pragma once
//
// Moonlit Client - module registration
//
#include <string>

namespace mc::modules {

    // Constructs and registers every module (ClickGui, HUD, ItemList), applies
    // the default enabled state, and logs the module table. Safe to call once.
    bool initialize();

    // Destroys all modules. Called on eject AFTER the render hook is removed.
    void shutdown();

    [[nodiscard]] std::string report();

} // namespace mc::modules
