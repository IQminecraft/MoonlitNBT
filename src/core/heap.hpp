#pragma once
//
// Moonlit NBT Client - guarded memory reads
//
// The heap vtable scan that used to live here (findObjectsWithVtable &
// friends, ~2.2 GB walks) was removed in v1.1.0; every consumer now
// resolves objects through canonical pointer chains or event capture.
// What remains is the guarded read primitive everything relies on:
//
//   * a Vectored Exception Handler turns any access violation inside
//     our own reading code into a skipped read instead of a process
//     death (faults from game code pass through untouched)
//   * safeRead copies page-by-page with ReadProcessMemory, so a page
//     unmapped between VirtualQuery and the copy cannot fault us
//
#include <cstddef>

namespace mc::mem {

    // A guarded read primitive: never faults the process.
    bool safeRead(const void* src, void* dst, std::size_t size) noexcept;

    // Installs the exception handler (idempotent; safeRead calls it).
    void installGuard();
    void removeGuard();

} // namespace mc::mem
