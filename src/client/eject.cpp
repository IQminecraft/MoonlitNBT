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
#include <tlhelp32.h>

#include <atomic>
#include <cstdint>
#include <vector>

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
        // Disables every MinHook hook (registered by client.cpp;
        // eject.cpp itself must not link MinHook because the
        // command-layer tests link it alone).
        void            (*g_disableHooks)(){};

        // 0 = not started, 1 = teardown running, 2 = teardown done.
        // Guards the three entry points that can tear down: the eject
        // unload thread, an external FreeLibrary (DLL_PROCESS_DETACH),
        // and the detach that FreeLibraryAndExitThread itself raises
        // after a normal eject (which must be a no-op).
        std::atomic<int>  g_teardownState{0};

        // ------------------------------------------------------- quiesce
        //
        // Disabling a hook stops NEW detour entries, but a game thread
        // that is already inside a detour (the render detour can run
        // for seconds while it enumerates items) keeps executing DLL
        // code and will call the original through the trampoline on
        // its way out. Removing hooks / freeing the module under it
        // crashes the game. So after disabling, wait until no other
        // thread's RIP or live stack points into this module.
        void selfImageRange(std::uintptr_t& lo, std::uintptr_t& hi) {
            lo = reinterpret_cast<std::uintptr_t>(g_self);
            hi = lo;
            if (!g_self) return;
            const auto* dos = static_cast<const IMAGE_DOS_HEADER*>(
                static_cast<const void*>(g_self));
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
                reinterpret_cast<const std::uint8_t*>(g_self) +
                dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return;
            hi = lo + nt->OptionalHeader.SizeOfImage;
        }

        bool anyThreadInSelf() {
            std::uintptr_t lo = 0, hi = 0;
            selfImageRange(lo, hi);
            if (hi <= lo) return false;
            const auto inSelf = [&](std::uintptr_t v) {
                return v >= lo && v < hi;
            };

            const DWORD selfTid = GetCurrentThreadId();
            const DWORD pid = GetCurrentProcessId();
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            if (snap == INVALID_HANDLE_VALUE) return false;

            bool found = false;
            THREADENTRY32 te{};
            te.dwSize = sizeof(te);
            if (Thread32First(snap, &te)) {
                do {
                    if (found) break;
                    if (te.th32OwnerProcessID != pid ||
                        te.th32ThreadID == selfTid) {
                        continue;
                    }
                    HANDLE h = OpenThread(
                        THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                            THREAD_QUERY_INFORMATION,
                        FALSE, te.th32ThreadID);
                    if (!h) continue;
                    if (SuspendThread(h) == static_cast<DWORD>(-1)) {
                        CloseHandle(h);
                        continue;
                    }
                    CONTEXT ctx{};
                    ctx.ContextFlags = CONTEXT_CONTROL;
                    if (GetThreadContext(h, &ctx)) {
                        if (inSelf(static_cast<std::uintptr_t>(ctx.Rip))) {
                            found = true;
                        } else {
                            // Live stack only (from RSP up): a return
                            // address into this module means a detour
                            // frame is still on the stack even though
                            // RIP is currently in game code it called.
                            std::uintptr_t words[512]{};
                            SIZE_T got = 0;
                            if (ReadProcessMemory(
                                    GetCurrentProcess(),
                                    reinterpret_cast<const void*>(ctx.Rsp),
                                    words, sizeof(words), &got)) {
                                const std::size_t n =
                                    got / sizeof(std::uintptr_t);
                                for (std::size_t i = 0; i < n; ++i) {
                                    if (inSelf(words[i])) {
                                        found = true;
                                        break;
                                    }
                                }
                            }
                        }
                    }
                    ResumeThread(h);
                    CloseHandle(h);
                } while (Thread32Next(snap, &te));
            }
            CloseHandle(snap);
            return found;
        }

        // True when no other thread is executing / returning into
        // this module. Bounded: the caller leaks the module rather
        // than freeing it under a stuck thread.
        bool quiesce(DWORD timeoutMs) {
            const ULONGLONG deadline = GetTickCount64() + timeoutMs;
            for (;;) {
                if (!anyThreadInSelf()) return true;
                if (GetTickCount64() >= deadline) return false;
                Sleep(50);
            }
        }

        // Shared teardown for the eject thread and for an external
        // FreeLibrary detach. Returns false when in-flight detours
        // did not drain in time (caller must not free the module).
        bool teardown() {
            int expected = 0;
            if (!g_teardownState.compare_exchange_strong(expected, 1)) {
                // Another path is tearing down (or already did):
                // wait briefly for it so static destructors after a
                // detach see cleared registries.
                const ULONGLONG deadline = GetTickCount64() + 5000;
                while (g_teardownState.load() == 1 &&
                       GetTickCount64() < deadline) {
                    Sleep(10);
                }
                return g_teardownState.load() == 2;
            }

            // 1. Stop new detour entries: disable every MinHook hook
            //    (trampolines stay mapped) and restore the raw
            //    inline-hook prologues (their trampolines are leaked
            //    on purpose, see InlineHook::remove).
            if (g_disableHooks) g_disableHooks();
            hook::HookManager::get().removeAll();

            // 2. Let in-flight detours drain before anything they
            //    touch (module objects, draw queue, trampolines) is
            //    destroyed or removed.
            const bool drained = quiesce(5000);
            if (!drained) {
                log::error("eject: detours did not drain in 5s; "
                           "continuing teardown but the module will "
                           "not be freed");
            }

            // 3. Render bridge + module manager state (draw queue,
            //    module objects, CodeBuilder WebView/companion).
            if (g_preUnload) g_preUnload();

            // 4. Keyboard/mouse hooks, chat scanner thread, overlay
            //    window thread, VEH guard: every callback/thread
            //    that lives in this module.
            inputhook::remove();
            chatinput::shutdown();
            ui::shutdown();
            mem::removeGuard();

            g_teardownState.store(2);
            return drained;
        }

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
                    log::error("eject: workers did not finish in 20s "
                               "({} left); leaking the DLL instead "
                               "of freeing it",
                               g_threadsRemaining.load());
                    return 1;
                }
            }

            const bool drained = teardown();

            // Final check immediately before unmapping: anything
            // still executing or returning into this module would
            // jump into freed memory.
            if (!drained || !quiesce(3000)) {
                log::error("eject: threads still inside the DLL; "
                           "leaking the module instead of freeing it");
                return 1;
            }

            log::info("eject: unloading Moonlit NBT Client");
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
        log::info("eject: unload requested");

        HANDLE t = CreateThread(nullptr, 0, &unloadThread, nullptr, 0, nullptr);
        if (!t) {
            log::error("eject: could not create the unload thread ({})",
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
        void setDisableHooks(void (*fn)()) { g_disableHooks = fn; }

        // Each DLL thread calls this exactly once, on its way out.
        void signalWorkersDone() {
            if (g_threadsRemaining.fetch_sub(1) <= 1) {
                // The last one out releases the unload.
                if (g_workersDone) SetEvent(g_workersDone);
            }
        }

        // External FreeLibrary (injector/launcher eject button):
        // DllMain detach arrives with the worker/render threads
        // still live and, if we do nothing, CRT static destructors
        // tear hooks/modules down in construction order while game
        // threads are inside detours and joinable std::thread
        // objects (overlay/scanner) are destroyed -- the
        // 2026-12-20 eject crash. Run the same teardown as the
        // eject path here, synchronously, before returning: after
        // this the static registries are already cleared, so their
        // destructors are no-ops. Bounded waits only; this runs
        // under the loader lock.
        void onProcessDetach() {
            if (g_teardownState.load() == 2) return;
            g_ejectRequested.store(true);
            if (g_workersDone) {
                (void)WaitForSingleObject(g_workersDone, 5000);
            }
            (void)teardown();
        }
    } // namespace detail

} // namespace mc::client
