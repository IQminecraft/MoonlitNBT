//
// Moonlit NBT Client - guarded memory reads (see heap.hpp)
// The heap vtable scan was removed in v1.1.0.

#include "heap.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <windows.h>

#include <cstring>

namespace mc::mem {
    namespace {

        PVOID   g_handler = nullptr;
        HMODULE g_self = nullptr;
        bool readableProtect(std::uint32_t p) noexcept {
            if (p & (PAGE_NOACCESS | PAGE_GUARD)) return false;
            const std::uint32_t ok = PAGE_READONLY | PAGE_READWRITE |
                                     PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                     PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
            return (p & ok) != 0;
        }

        // True when `p` lies inside this DLL's own image.
        bool inSelfModule(const void* p) noexcept {
            if (!g_self || !p) return false;
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(p, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
            return mbi.AllocationBase == g_self;
        }


        // Vectored handler: converts an access violation raised by OUR reading
        // code into a skipped read. Faults anywhere else are passed through, so
        // we never mask a genuine game crash.
        LONG CALLBACK guardHandler(EXCEPTION_POINTERS* info) {
            const DWORD code = info->ExceptionRecord->ExceptionCode;
            if (code != EXCEPTION_ACCESS_VIOLATION &&
                code != EXCEPTION_IN_PAGE_ERROR &&
                code != EXCEPTION_GUARD_PAGE &&
                code != EXCEPTION_STACK_OVERFLOW) {
                return EXCEPTION_CONTINUE_SEARCH;
            }

            const auto rip = reinterpret_cast<const void*>(info->ContextRecord->Rip);
            if (!inSelfModule(rip)) {
                // The fault came from game code: let it crash normally rather
                // than hiding a real bug.
                return EXCEPTION_CONTINUE_SEARCH;
            }

            // Skip the faulting instruction and continue.
            info->ContextRecord->Rip += 1;
            return EXCEPTION_CONTINUE_EXECUTION;
        }

    } // namespace

    void installGuard() {
        if (g_handler) return;

        // Remember our own module so the handler knows what is "ours".
        GetModuleHandleExW(
            GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&installGuard), &g_self);

        g_handler = AddVectoredExceptionHandler(1, &guardHandler);
        log::info("メモリガード {} (self={:p})",
                  g_handler ? "設置" : "設置失敗", static_cast<void*>(g_self));
    }

    void removeGuard() {
        if (!g_handler) return;
        RemoveVectoredExceptionHandler(g_handler);
        g_handler = nullptr;
    }

    bool safeRead(const void* src, void* dst, std::size_t size) noexcept {
        if (!src || !dst || size == 0) return false;

        // Page-by-page, because a single VirtualQuery only describes the first
        // region and a range can span several.
        auto* d = static_cast<std::uint8_t*>(dst);
        auto* s = static_cast<const std::uint8_t*>(src);
        std::size_t left = size;

        installGuard();

        while (left > 0) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(s, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
            if (mbi.State != MEM_COMMIT || !readableProtect(mbi.Protect)) return false;

            const auto* regionEnd = static_cast<const std::uint8_t*>(mbi.BaseAddress) +
                                    mbi.RegionSize;
            if (regionEnd <= s) return false;

            const std::size_t avail = static_cast<std::size_t>(regionEnd - s);
            const std::size_t n = (avail < left) ? avail : left;

            // Copy with ReadProcessMemory, NOT memcpy.
            //
            // The page walk above is a snapshot: the game keeps allocating and
            // freeing while we scan, so a page can become unmapped between the
            // VirtualQuery and the copy. A memcpy then raises an access violation
            // INSIDE the CRT (ucrtbase!memcpy), where the vectored guard cannot
            // recognise it as ours -- the guard only accepts faults whose RIP is
            // in this module -- and the whole game dies.
            //
            // That is exactly how 1.26.70.03 crashed on 2026-12-09 (dump:
            // ucrtbase+0x511eb, `rep movsb`, called from safeRead). RPM reports
            // the failure as a return value and never faults, so the race is gone.
            SIZE_T got = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), s, d, n, &got) || got != n) {
                return false;
            }

            d += n;
            s += n;
            left -= n;
        }
        return true;
    }

} // namespace mc::mem
