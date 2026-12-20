//
// Moonlit NBT Client - DLL entry point
//
// A Minecraft Bedrock Edition client DLL that implements only the NBT
// functionality of Horion/Borion's `.nbt` command.
//
// Target builds: Minecraft.Windows.exe 1.26.63.01 / 1.26.70.03 /
// Preview 1.27.0.22 / Education 1.26.34.0.
//
// Inject with any standard DLL injector.
//
#include "client/client.hpp"
#include "client/eject.hpp"

#include <windows.h>

#include <process.h>

namespace {

    // The worker thread runs initialize(), then parks until the module is
    // asked to unload. Everything the DLL owns is created and destroyed here so
    // DllMain never blocks on loader-lock-sensitive work.
    //
    // It must ALSO leave when an eject is requested: `FreeLibraryAndExitThread`
    // runs on another thread, and unmapping the module while this thread is still
    // executing inside it would jump into freed code. `unload` waits for this
    // loop to end before freeing anything.
    unsigned __stdcall WorkerMain(void* param) {
        const auto self = static_cast<HMODULE>(param);

        if (!mc::client::initialize(self)) {
            // Initialization failed. Leave the module resident so the log is
            // readable, but do no work.
        }

        // Stay alive; the host unloads us, the process exits, or the player ejects.
        while (mc::client::running && !mc::client::ejectRequested()) {
            Sleep(50);
        }

        if (mc::client::ejectRequested()) {
            // On eject, `unloadThread` owns the teardown and the FreeLibrary call.
            // Returning here is what releases its wait, so nothing else may run
            // against the DLL after this point.
            mc::client::detail::signalWorkersDone();
            return 0;
        }

        mc::client::shutdown();
        return 0;
    }

} // namespace

// ---------------------------------------------------------------------------
// Eject support (the only export)
// ---------------------------------------------------------------------------
//
// Unloading cannot be done from outside: every inline hook, the overlay window
// and the exception handler all live in this module, so the module must tear
// itself down before it can be freed. This export only REQUESTS that; the
// client's own thread performs the sequence and then calls
// `FreeLibraryAndExitThread` (see src/client/eject.cpp).
//
// `inject.exe eject` calls this by computing its remote address as
// `remote module base + (local export address - local module base)`, which is
// exact because an export's RVA is the same in every process.
//
// It must return promptly: the caller waits on the thread, and the thread is
// executing inside the very module that is about to be unmapped.
extern "C" __declspec(dllexport) void __stdcall MoonlitEject() {
    mc::client::requestEject(/*wait=*/false);
}

BOOL APIENTRY DllMain(HMODULE instance, DWORD reason, LPVOID reserved) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(instance);

        // Never do real work under the loader lock: spawn a worker instead.
        const uintptr_t h = _beginthreadex(nullptr, 0, &WorkerMain, instance, 0, nullptr);
        if (h == 0) return FALSE;
        CloseHandle(reinterpret_cast<HANDLE>(h));
        return TRUE;
    }

    case DLL_PROCESS_DETACH:
        mc::client::running = false;
        // External FreeLibrary (reserved == nullptr): tear down
        // hooks/threads/modules NOW, in eject order. Doing nothing
        // here let CRT static destructors do it in construction
        // order under live detours, which crashed the game on
        // eject (2026-12-20). Process exit (reserved != nullptr)
        // must not run this: threads are already being killed.
        if (reserved == nullptr) {
            mc::client::detail::onProcessDetach();
        }
        break;

    default:
        break;
    }
    return TRUE;
}
