//
// Moonlit NBT Client - eject (unload) support. See eject.hpp for the ordering
// rules and why each step is mandatory.
//
#include "eject.hpp"

#include "../core/heap.hpp"
#include "../core/hooks.hpp"
#include "../core/log.hpp"
#include "chatinput.hpp"
#include "inputhook.hpp"
#include "overlay.hpp"

#include <windows.h>

#include <atomic>

namespace mc::client {
    namespace {

        std::atomic<bool> g_ejectRequested{false};
        HMODULE           g_self{};

        // Set once EVERY DLL thread has reported that it has stopped running DLL
        // code. `unloadThread` waits on this before calling FreeLibrary: unmapping
        // while a thread is still inside the DLL is the crash this design exists
        // to prevent.
        HANDLE            g_workersDone{};
        std::atomic<int>  g_threadsRemaining{0};
        void            (*g_preUnload)(){};

        // The thread that performs the unload. It must be a SEPARATE thread
        // because the code that requests an eject (the worker loop) is itself
        // about to exit -- it cannot free the module it is running in.
        DWORD WINAPI unloadThread(LPVOID) {
            // Wait for the worker loops, with a bound so a stuck loop cannot hang
            // the game forever. If it times out the module is deliberately leaked
            // rather than freed: a leak is harmless, a crash is not.
            if (g_workersDone) {
                const DWORD r = WaitForSingleObject(g_workersDone, 20000);
                if (r == WAIT_TIMEOUT) {
                    // Say HOW MANY threads are still running, not just that one is:
                    // the count distinguishes "a worker is stuck in a long scan" from
                    // "a worker already died without reporting", and only the second
                    // is a bug in the shutdown design.
                    log::error("eject: ワーカースレッドが 20 秒以内に終了しませんでした "
                               "(残り {} スレッド)。安全のため DLL を解放せず残します",
                               g_threadsRemaining.load());
                    return 1;
                }
            }

            // Every hook must already be gone: a detour pointing into an unmapped
            // module would crash the moment the game calls it again.
            hook::HookManager::get().removeAll();

            // State owned by the render bridge and the module manager (the draw
            // queue, the module objects and their strings) also lives in this
            // DLL and used to be destroyed only on the in-process
            // `client::shutdown()` path -- an F10 eject leaked it and left
            // dangling objects. The teardown is installed as a callback by
            // client.cpp, so this file keeps no dependency on the UI layer.
            if (g_preUnload) g_preUnload();

            // The keyboard hook is the same hazard: it is a callback INTO this
            // module, so it must be unhooked before the module is freed.
            inputhook::remove();

            // The chat-box scanner runs this module's code on its own thread. It must
            // be joined here, before the module can be freed -- and its in-flight heap
            // walk aborts at the next chunk, so this does not stall the unload.
            chatinput::shutdown();

            // The overlay window's wndproc lives in this DLL, so it must be
            // destroyed before the code disappears. (The old corner logo thread
            // was the same hazard and is gone with brand.cpp: the watermark is
            // now drawn by the game's own UI renderer.)
            ui::shutdown();

            // The guard's exception handler is also our code.
            mem::removeGuard();

            log::info("eject: Moonlit NBT Client をアンロードします");
            log::shutdown();

            // From here the DLL may be unmapped at any moment, so nothing below
            // may touch this module's data or code.
            HMODULE self = g_self;
            if (self) FreeLibraryAndExitThread(self, 0);
            return 0;
        }

    } // namespace

    bool ejectRequested() noexcept { return g_ejectRequested.load(); }

    void requestEject(bool wait) {
        if (g_ejectRequested.exchange(true)) return;   // already going

        // Stop the worker loops: they check ejectRequested() and return, which is
        // what signals `g_workersDone`.
        log::info("eject: アンロードを要求しました");

        HANDLE t = CreateThread(nullptr, 0, &unloadThread, nullptr, 0, nullptr);
        if (!t) {
            log::error("eject: アンロードスレッドを作成できませんでした ({})",
                       GetLastError());
            g_ejectRequested.store(false);
            return;
        }

        if (wait) {
            WaitForSingleObject(t, 10000);
        }
        CloseHandle(t);
    }

    void handleEjectHotkey() {
        // Called from the worker loop, i.e. from inside this DLL. It only records
        // the request; the actual unload happens on its own thread so this loop
        // can return and be joined.
        requestEject(/*wait=*/false);
    }

    namespace detail {
        // Called by the client at startup so eject can do its job.
        void setSelfModule(void* self) { g_self = static_cast<HMODULE>(self); }

        void setThreadCount(int n) {
            g_threadsRemaining.store(n);
            if (!g_workersDone) {
                g_workersDone = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            }
        }

        void setPreUnload(void (*fn)()) { g_preUnload = fn; }

        // Each DLL thread calls this exactly once, on its way out.
        void signalWorkersDone() {
            if (g_threadsRemaining.fetch_sub(1) <= 1) {
                // The last one out releases the unload.
                if (g_workersDone) SetEvent(g_workersDone);
            }
        }
    } // namespace detail

} // namespace mc::client
