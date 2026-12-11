#pragma once
//
// Moonlit NBT Client - live heap inspection
//
// 1.26.63.01 strips MSVC RTTI from the SDK classes, but a live object's vtable
// pointer is still a reliable anchor: we know the Tag-family vtable addresses,
// so scanning the heap for those pointers finds real tags.
//
// SAFETY
// ------
// A first version of this crashed the game. Reading memory that VirtualQuery
// reports as readable is not always enough, and scanning gigabytes of a UWP
// process is risky. Two defences are now always in place:
//
//   * a Vectored Exception Handler turns any access violation inside a guarded
//     read into a skipped region instead of a process death
//   * scanning is private-heap only, budgeted, and reports progress
//
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mc::mem {

    struct HeapRegion {
        std::uint8_t* base{};
        std::size_t   size{};
        std::uint32_t protect{};
        std::uint32_t type{};
    };

    // Committed, readable, PRIVATE regions only (Tag objects are heap-allocated;
    // MEM_MAPPED holds D3D/shared heaps we have no business touching).
    [[nodiscard]] std::vector<HeapRegion> heapRegions(std::size_t minSize = 0x1000);

    // A guarded read primitive: never faults the process.
    bool safeRead(const void* src, void* dst, std::size_t size) noexcept;

    // One hit: an address holding a pointer to `vtable`.
    struct VtableHit {
        std::uint8_t* address{};
        std::uint8_t* object{};
        std::uint8_t* vtable{};
    };

    struct ScanBudget {
        std::size_t maxBytes{0};                      // 0 = no limit
        std::size_t maxHits{8192};
        std::size_t chunkSize{4ull * 1024 * 1024};
        // 0 = scan every private region. Bedrock pools objects in large
        // arenas, so excluding them can miss real objects; the default is now
        // to scan everything and rely on the byte budget instead.
        std::size_t maxRegionSize{0};
        bool        verbose{false};

        // Optional abort flag, polled once per chunk (4 MB).
        //
        // A full walk is ~2.3 GB and several seconds. A caller that may need to
        // stop early -- an unload, an eject, a window that no longer needs the
        // answer -- sets this and the scan returns what it has. Without it the
        // only way to abandon a walk is to wait it out.
        const std::atomic<bool>* cancel{nullptr};

        [[nodiscard]] bool hasByteLimit() const noexcept { return maxBytes != 0; }
        [[nodiscard]] bool hasRegionLimit() const noexcept { return maxRegionSize != 0; }
        [[nodiscard]] bool cancelled() const noexcept {
            return cancel && cancel->load(std::memory_order_relaxed);
        }
    };

    // One pass over the heap looking for ANY of many vtable addresses.
    // This is ~N times faster than one scan per vtable and is what the probe
    // uses. Returns {vtable_va: [hit, ...]}.
    [[nodiscard]] std::vector<VtableHit> findObjectsWithAnyVtable(
        const std::vector<std::uintptr_t>& vtableVas, const ScanBudget& budget = {});

    // Scans for qwords whose value lies in [lo, hi).
    [[nodiscard]] std::vector<VtableHit> findObjectsWithVtableIn(
        std::uintptr_t lo, std::uintptr_t hi, const ScanBudget& budget = {});

    // Scans for qwords exactly equal to one vtable address.
    [[nodiscard]] std::vector<VtableHit> findObjectsWithVtable(
        std::uintptr_t vtableVa, const ScanBudget& budget = {});

    // Hex dump of [p, p+len); returns a message when unreadable.
    [[nodiscard]] std::string hexDump(const void* p, std::size_t len);

    // Summary of every heap region.
    [[nodiscard]] std::string heapReport();

    // Installs the exception handler. Must be called before any scanning.
    void installGuard();
    void removeGuard();

} // namespace mc::mem
