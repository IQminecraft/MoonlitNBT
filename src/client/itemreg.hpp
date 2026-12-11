#pragma once
//
// Moonlit NBT Client - enumerate the game's item registry (item list browser)
//
// The item browser needs the AUTHORITATIVE list of what this build actually has,
// with the identifier the game itself resolves (`minecraft:apple`, ...).  That
// list lives in the game's `ItemRegistry`, an MSVC `std::unordered_map` from
// identifier to `WeakPtr<Item>`.
//
// Reaching it (offline analysis notes §5, measured on 1.26.70.03):
//
//     gs:[0x58]                      thread TLS slot array
//       [slot]                       module TLS block for this thread
//         +0x28F8                    SharedPtr<ItemRegistry> (object part)
//     or, when that thread has none,
//       <profile.defaultRegistry>    the game's own fallback SharedPtr in .data
//
//     registry + 0x98                _Myhead (the sentinel list node)
//       node + 0x00                  _Next          (walk until back at _Myhead)
//       node + 0x18                  std::string identifier
//       node + 0x48                  WeakPtr<Item>  (holder first, Item* inside)
//
// THE `node + 0x48` VALUE IS NOT AN `Item*`. Measured live (2026-12-11): the
// first qword there points at a heap HOLDER, and the holder's first qword is the
// real `Item*` whose first qword is the game's vtable:
//
//     node+0x48 -> holder -> Item -> vtable      (the ItemStack's own `item`
//                                                 field at +0x08 has the same
//                                                 two-level shape, which is what
//                                                 drawItemWrapper dereferences)
//
// Passing the holder where an `Item const&` is expected crashed the game once
// (the constructor reads fields at +0x188/+0x17e), so `enumerate()` resolves the
// second level itself and `Entry::item` is always the real `Item*`.
//
// Everything is read through the guarded accessors, so a stale registry is an
// empty list rather than a crash.  Nothing here calls game code.
//
#include <cstddef>
#include <string>
#include <vector>

namespace mc::itemreg {

    struct Entry {
        std::string name;     // "minecraft:diamond_sword"
        void*       item{};   // the game's Item* (may be null when unreadable)
    };

    // True when the active profile pins the item registry. The item list is
    // unavailable otherwise (1.26.63.01 is not pinned yet).
    [[nodiscard]] bool available();

    // Enumerates every registered item, sorted by name. Costs one walk of the
    // map (~1200 nodes) and never calls game code; safe from any thread.
    [[nodiscard]] std::vector<Entry> enumerate();

    // The resolved registry object, or null. Cached; `invalidate()` on a world
    // change.
    [[nodiscard]] void* registry();

    // Resolves the registry ON A GAME THREAD. Must be called from any thread
    // OTHER than the game thread (it blocks on the ItemStack hooks). This is the
    // reliable entry point: the service context the registry lives in is
    // per-thread, and a worker thread's is empty.
    bool primeFromGameThread();
    void invalidate();

    // How the registry was reached ("tls" / "default"), for the log.
    [[nodiscard]] const char* lastResolution();

    // Number of items the last enumerate() returned (0 before the first call).
    [[nodiscard]] std::size_t lastCount();

} // namespace mc::itemreg
