#pragma once
//
// Moonlit NBT Client - client lifecycle
//
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace mc::client {

    // Called on a worker thread after DllMain(PROCESS_ATTACH). Resolves the
    // game, installs hooks, and starts the command loop.
    bool initialize(HMODULE self);

    // Tears everything down. Safe to call more than once.
    void shutdown();

    // True once initialize() finished successfully.
    bool ready() noexcept;

    // Set to false to end the main loop.
    extern volatile bool running;

} // namespace mc::client
