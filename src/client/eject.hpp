#pragma once
//
// Moonlit NBT Client - eject (unload) support
//
// WHY THIS EXISTS
// ---------------
// A DLL can only be injected into a process ONCE: `LoadLibraryW` on an
// already-loaded module returns the existing handle and does NOT re-run DllMain.
// Re-injecting therefore keeps the OLD code running, which produced convincing
// but meaningless test results (the log looked "stale" because the resident DLL
// still held a handle to a deleted file).
//
// The way out is to leave the process: eject the client, then inject the new
// build. Without this, every test iteration needs a full game restart.
//
// EJECTING SAFELY IS DELICATE
// ---------------------------
// `FreeLibrary` unmaps the DLL's code immediately. Anything still executing
// inside it -- or any thread whose entry point lives in it -- jumps into freed
// memory and takes the game down. So the sequence must be:
//
//   1. remove every inline/vtable hook, so no detour can fire into our code
//   2. destroy the overlay window (its wndproc lives in this DLL)
//   3. signal the worker loops to exit, and WAIT for them to actually finish
//   4. hand the unload to a SEPARATE thread (the caller is often one of the
//      threads that must exit), then FreeLibraryAndExitThread from there
//
// Only step 4 runs after the DLL's own threads have stopped.
//
#include <cstdint>

namespace mc::client {

    // True when an eject has been requested. The worker loops check this and
    // return, which is what lets `unload` wait for them.
    [[nodiscard]] bool ejectRequested() noexcept;

    // Requests an eject. Returns immediately; the caller keeps running briefly.
    //
    // MUST NOT be called from inside a hooked game function: the hooks are
    // removed as part of the sequence, and returning into a detour whose code is
    // being unmapped is exactly the crash this avoids. A hotkey handler runs on
    // our own worker thread, which is safe.
    //
    // `wait` makes the call block until the module is unloaded -- only usable
    // from a thread that is NOT ours (e.g. a host tool), because the worker
    // threads must be allowed to exit first.
    void requestEject(bool wait = false);

    // Implementation of the hotkey. Runs on the client worker thread.
    void handleEjectHotkey();

    namespace detail {
        // Registered by the client at startup so eject can do its job:
        //   * the module handle, for `FreeLibraryAndExitThread`
        //   * how many threads currently run code inside this DLL
        //
        // The count matters because there are TWO: the hotkey worker loop and the
        // `WorkerMain` parking thread. Freeing the module while either is still
        // executing inside it jumps into unmapped memory, so the unload waits for
        // all of them to report in.
        void setSelfModule(void* self);
        void setThreadCount(int n);

        // Called by each DLL thread just before it stops running DLL code.
        // Signals the unload once the last one has reported.
        void signalWorkersDone();

        // Installed by client.cpp on the eject path: tears down state that lives
        // in this DLL (render bridge + module manager) BEFORE the module is freed.
        // It is a callback here so that eject.cpp stays free of the UI layer (it is
        // linked into the command-layer tests).
        void setPreUnload(void (*fn)());
        void setDisableHooks(void (*fn)());

        // DLL_PROCESS_DETACH from an external FreeLibrary (not
        // process exit): runs the eject teardown synchronously so
        // static destructors cannot tear down under live threads.
        void onProcessDetach();
    } // namespace detail

} // namespace mc::client
