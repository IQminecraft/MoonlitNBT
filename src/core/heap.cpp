//
// Moonlit NBT Client - live heap inspection
//
#include "heap.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <format>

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

    std::vector<HeapRegion> heapRegions(std::size_t minSize) {
        std::vector<HeapRegion> out;

        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        auto* addr = static_cast<std::uint8_t*>(si.lpMinimumApplicationAddress);
        const auto* maxAddr = static_cast<const std::uint8_t*>(si.lpMaximumApplicationAddress);

        const auto& m = mainModule();

        while (addr < maxAddr) {
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(addr, &mbi, sizeof(mbi)) != sizeof(mbi)) {
                addr += 0x10000;
                continue;
            }

            const auto* regionBase = static_cast<std::uint8_t*>(mbi.BaseAddress);
            const auto* regionEnd = regionBase + mbi.RegionSize;

            if (mbi.State == MEM_COMMIT &&
                mbi.RegionSize >= minSize &&
                readableProtect(mbi.Protect) &&
                mbi.Type == MEM_PRIVATE) {

                // Skip the game image: we want the heap, not .rdata. Note .data
                // is MEM_IMAGE, so this also excludes it.
                const bool insideImage = m.valid() &&
                                         regionBase < m.end() && regionEnd > m.begin();

                if (!insideImage) {
                    HeapRegion r;
                    r.base = const_cast<std::uint8_t*>(regionBase);
                    r.size = mbi.RegionSize;
                    r.protect = mbi.Protect;
                    r.type = mbi.Type;
                    out.push_back(r);
                }
            }

            const auto* next = regionBase + mbi.RegionSize;
            if (next <= addr) break;
            addr = const_cast<std::uint8_t*>(next);
        }

        return out;
    }

    std::vector<VtableHit> findObjectsWithAnyVtable(
        const std::vector<std::uintptr_t>& vtableVas, const ScanBudget& budget) {

        std::vector<VtableHit> out;
        if (vtableVas.empty()) return out;

        // Sorted vector for binary search during the hot loop.
        auto sortedVts = vtableVas;
        std::sort(sortedVts.begin(), sortedVts.end());
        sortedVts.erase(std::unique(sortedVts.begin(), sortedVts.end()), sortedVts.end());

        installGuard();

        auto regions = heapRegions(0x1000);

        // Region-size filtering is optional: Bedrock pools objects inside large
        // arenas, so excluding them can miss real objects.
        const auto before = regions.size();
        if (budget.hasRegionLimit()) {
            std::erase_if(regions, [&](const HeapRegion& r) {
                return r.size > budget.maxRegionSize;
            });
        }

        std::size_t totalSize = 0;
        for (const auto& r : regions) totalSize += r.size;

        log::info("ヒープ走査: {}/{} リージョン / {:.0f} MB{}",
                  regions.size(), before,
                  static_cast<double>(totalSize) / 1048576.0,
                  budget.hasByteLimit()
                      ? std::format(" (予算 {:.0f} MB)",
                                    static_cast<double>(budget.maxBytes) / 1048576.0)
                      : std::string{});

        // Smallest-first: ordinary heap regions are cheap, so this maximises
        // hits per byte when a budget is in force.
        std::sort(regions.begin(), regions.end(),
                  [](const HeapRegion& a, const HeapRegion& b) { return a.size < b.size; });

        std::vector<std::uint8_t> buffer(budget.chunkSize);
        std::size_t examined = 0;

        for (const auto& r : regions) {
            if (budget.hasByteLimit() && examined >= budget.maxBytes) break;
            if (budget.cancelled()) {
                log::info("ヒープ走査を中断しました ({} MB 検査済み)", examined / 1048576);
                return out;
            }

            std::size_t off = 0;
            while (off < r.size &&
                   (!budget.hasByteLimit() || examined < budget.maxBytes)) {
                const std::size_t n = std::min(budget.chunkSize, r.size - off);
                const std::size_t want = budget.hasByteLimit()
                    ? std::min(n, budget.maxBytes - examined)
                    : n;

                if (!safeRead(r.base + off, buffer.data(), want)) {
                    off += want;
                    examined += want;
                    continue;
                }

                const auto baseAddr = reinterpret_cast<std::uintptr_t>(r.base + off);
                std::size_t i = (baseAddr % 8 == 0) ? 0 : (8 - (baseAddr % 8));
                for (; i + 8 <= want; i += 8) {
                    std::uintptr_t v = 0;
                    std::memcpy(&v, buffer.data() + i, 8);

                    if (!std::binary_search(sortedVts.begin(), sortedVts.end(), v)) {
                        continue;
                    }

                    VtableHit h;
                    h.address = r.base + off + i;
                    h.object = h.address;
                    h.vtable = reinterpret_cast<std::uint8_t*>(v);
                    out.push_back(h);

                    if (out.size() >= budget.maxHits) {
                        log::info("ヒット上限 {} に到達しました", budget.maxHits);
                        return out;
                    }
                }

                off += want;
                examined += want;
            }
        }

        log::info("ヒープ走査完了: {} MB を検査, {} ヒット",
                  examined / 1048576, out.size());
        return out;
    }

    std::vector<VtableHit> findObjectsWithVtableIn(std::uintptr_t lo, std::uintptr_t hi,
                                                   const ScanBudget& budget) {
        std::vector<VtableHit> out;
        if (lo >= hi) return out;

        // A range scan is for finding objects of several related classes at
        // once. Enumerating the range is only sane for a small vtable span: the
        // old loop built (hi - lo) entries and then kept only hits whose vtable
        // EQUALED lo, so every hit inside the range was silently dropped, and a
        // wide range allocated for nothing.
        constexpr std::uintptr_t kMaxSpan = 1u << 16;
        if (hi - lo > kMaxSpan) {
            log::warn("vtable 範囲走査: 範囲が広すぎます ({:#x}..{:#x}, 上限 {})", lo, hi,
                      kMaxSpan);
            return out;
        }

        std::vector<std::uintptr_t> vts;
        vts.reserve(static_cast<std::size_t>(hi - lo));
        for (std::uintptr_t v = lo; v < hi; ++v) vts.push_back(v);

        auto all = findObjectsWithAnyVtable(vts, budget);
        for (auto& h : all) {
            const auto v = reinterpret_cast<std::uintptr_t>(h.vtable);
            if (v >= lo && v < hi) out.push_back(h);
        }
        return out;
    }

    std::vector<VtableHit> findObjectsWithVtable(std::uintptr_t vtableVa,
                                                 const ScanBudget& budget) {
        return findObjectsWithVtableIn(vtableVa, vtableVa + 1, budget);
    }

    std::string hexDump(const void* p, std::size_t len) {
        if (!p || len == 0) return {};
        if (!isReadable(p, len)) {
            return std::format("(読み取り不可 {:p} len={})\n", p, len);
        }

        const auto* b = static_cast<const std::uint8_t*>(p);
        std::string out;
        out.reserve((len / 16 + 1) * 80);

        for (std::size_t i = 0; i < len; i += 16) {
            out += std::format("  +{:04X}  ", i);
            for (std::size_t j = 0; j < 16; ++j) {
                if (i + j < len) out += std::format("{:02X} ", b[i + j]);
                else             out += "   ";
                if (j == 7) out += ' ';
            }
            out += " |";
            for (std::size_t j = 0; j < 16 && i + j < len; ++j) {
                const unsigned char c = b[i + j];
                out += (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '.';
            }
            out += "|\n";
        }
        return out;
    }

    std::string heapReport() {
        const auto regions = heapRegions(0x1000);
        std::size_t total = 0;
        for (const auto& r : regions) total += r.size;

        std::string out = std::format("heap regions: {}  total {:.1f} MB\n",
                                      regions.size(),
                                      static_cast<double>(total) / (1024.0 * 1024.0));
        auto sorted = regions;
        std::sort(sorted.begin(), sorted.end(),
                  [](const HeapRegion& a, const HeapRegion& b) { return a.size > b.size; });
        for (std::size_t i = 0; i < sorted.size() && i < 10; ++i) {
            out += std::format("  {:p}  {:>8.2f} MB  protect=0x{:08X}\n",
                               static_cast<void*>(sorted[i].base),
                               static_cast<double>(sorted[i].size) / (1024.0 * 1024.0),
                               sorted[i].protect);
        }
        return out;
    }

} // namespace mc::mem
