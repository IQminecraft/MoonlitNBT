//
// guard_test.cpp - proves the VEH memory guard actually works.
//
// This is the regression test for the crash that killed Minecraft: the live
// heap probe dereferenced memory that VirtualQuery claimed was readable. The
// guard must turn such a fault into a skipped read instead of a dead process.
//
#include "../src/core/heap.hpp"
#include "../src/core/log.hpp"
#include "../src/core/memory.hpp"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace {
    int g_pass = 0;
    int g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }
}

int main() {
    std::printf("== memory guard / safe read tests ==\n\n");

    mc::mem::installGuard();

    // ---------------------------------------------------------------- 1
    std::printf("[1] safeRead on obviously bad addresses must return false\n");
    {
        void* bad[] = {
            nullptr,
            reinterpret_cast<void*>(0x1),
            reinterpret_cast<void*>(0xDEADBEEF),
            reinterpret_cast<void*>(0x7FFFFFFFFFFF),
        };
        std::uint8_t buf[64]{};
        for (void* p : bad) {
            const bool ok = mc::mem::safeRead(p, buf, sizeof(buf));
            check(!ok, "bad pointer rejected without crashing");
        }
    }

    // ---------------------------------------------------------------- 2
    std::printf("\n[2] safeRead on a good address must succeed\n");
    {
        std::uint64_t value = 0x1122334455667788ull;
        std::uint64_t out = 0;
        const bool ok = mc::mem::safeRead(&value, &out, sizeof(out));
        check(ok, "stack read succeeded");
        check(out == value, "stack read returned the right value");
    }

    // ---------------------------------------------------------------- 3
    std::printf("\n[3] safeRead across a region boundary must not fault\n");
    {
        // Allocate one page, then read from the end of it past the end.
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        const SIZE_T page = si.dwPageSize;

        auto* p = static_cast<std::uint8_t*>(
            VirtualAlloc(nullptr, page, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        check(p != nullptr, "VirtualAlloc succeeded");
        if (p) {
            std::memset(p, 0xAB, page);
            std::uint8_t buf[page];
            // Ask for 2 pages starting at the last byte => must fail, safely.
            const bool ok = mc::mem::safeRead(p + page - 1, buf, page * 2);
            check(!ok, "cross-boundary read rejected without crashing");
            VirtualFree(p, 0, MEM_RELEASE);
        }
    }

    // Sections [4]-[7] tested the heap vtable scan / hexDump, removed
    // in v1.1.0 along with the scan itself.

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
