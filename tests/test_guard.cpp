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

    // ---------------------------------------------------------------- 4
    std::printf("\n[4] heapRegions must not fault and must be sane\n");
    {
        const auto regions = mc::mem::heapRegions(0x1000);
        std::size_t total = 0;
        for (const auto& r : regions) {
            total += r.size;
            if (r.base == nullptr || r.size < 0x1000) {
                check(false, "region has sane base/size");
                break;
            }
        }
        check(!regions.empty(), "found at least one private heap region");
        std::printf("        %zu regions, %.1f MB total\n",
                    regions.size(), static_cast<double>(total) / 1048576.0);
    }

    // ---------------------------------------------------------------- 5
    std::printf("\n[5] findObjectsWithVtable on a bogus vtable must not crash\n");
    {
        mc::mem::ScanBudget budget;
        budget.maxBytes = 8ull * 1024 * 1024;   // keep the test quick
        budget.maxHits = 4;
        const auto hits = mc::mem::findObjectsWithVtable(0xDEADBEEF0000ull, budget);
        std::printf("        hits=%zu\n", hits.size());
        for (std::size_t i = 0; i < hits.size() && i < 4; ++i) {
            std::printf("          @%p -> vtable=%p\n",
                        static_cast<void*>(hits[i].address),
                        static_cast<void*>(hits[i].vtable));
        }
        // The real requirement is "did not crash". A hit means that exact qword
        // genuinely exists somewhere in the heap, which is possible for poison
        // constants but should be rare.
        check(hits.size() <= budget.maxHits, "scan honoured its hit budget");
    }

    // ---------------------------------------------------------------- 6
    std::printf("\n[6] hexDump on an unreadable pointer must not crash\n");
    {
        const std::string s = mc::mem::hexDump(reinterpret_cast<void*>(0x1), 0x40);
        check(!s.empty(), "hexDump returned a message");
    }

    // ---------------------------------------------------------------- 7
    std::printf("\n[7] a range scan returns hits for the WHOLE range\n");
    {
        // Two distinct vtable-shaped values live in one page. The old
        // implementation kept only hits equal to `lo`, so the second value was
        // silently lost (and a wide range was enumerated for nothing).
        auto* page = static_cast<std::uintptr_t*>(
            VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!page) {
            check(false, "VirtualAlloc for the range-scan page");
        } else {
            constexpr std::uintptr_t lo = 0x7A5F00001234ull;
            constexpr std::uintptr_t hi = lo + 2;
            page[0] = lo;
            page[1] = lo + 1;
            page[2] = 0;

            mc::mem::ScanBudget budget;
            budget.maxBytes = 64ull * 1024 * 1024;   // the page is examined early
            budget.maxHits = 32;
            const auto hits = mc::mem::findObjectsWithVtableIn(lo, hi, budget);

            bool sawLo = false;
            bool sawHi = false;
            for (const auto& h : hits) {
                if (h.address < reinterpret_cast<void*>(page) ||
                    h.address >= reinterpret_cast<void*>(page + 0x1000 / sizeof(*page))) {
                    continue;
                }
                const auto v = reinterpret_cast<std::uintptr_t>(h.vtable);
                if (v == lo) sawLo = true;
                if (v == lo + 1) sawHi = true;
            }
            check(sawLo, "the lo end of the range is reported");
            check(sawHi, "the hi-1 end of the range is reported (was dropped)");
            VirtualFree(page, 0, MEM_RELEASE);
        }
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
