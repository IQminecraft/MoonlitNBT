#pragma once
//
// Moonlit Client - one table of byte signatures (SlimMem / IDA style)
// -------------------------------------------------------------------
// Every game function this client needs is located by scanning
// "Minecraft.Windows.exe" for a byte pattern. `??` is a one-byte wildcard.
//
//   * the table below is the ONLY place a game address is described;
//   * a scan failure logs `Signature dead: <name>` and the dependent feature
//     stays disabled - there is no hardcoded RVA fallback;
//   * following a game update means replacing this table, nothing else.
//
// Resolved addresses are runtime VAs (module base + RVA), so ASLR is handled.
//
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mc::sig {

    struct Entry {
        std::string_view name;
        std::string_view pattern;
        bool             required{true};   // a dead required signature disables the UI
        bool             uniqueOnly{true}; // refuse an ambiguous match
    };

    // The signature table. Add new functions here; never paste an RVA.
    [[nodiscard]] const std::vector<Entry>& table();

    struct Resolved {
        std::string      name;
        std::uint8_t*    address{};
        std::size_t      hits{};
        bool             ok{false};
        std::string      detail;
    };

    // Scans every entry and logs the result. Returns false when a REQUIRED
    // entry did not resolve uniquely. Safe to call once at startup (the scan
    // reads the already loaded module; it does not touch game state).
    bool initialize();

    // The resolved result for `name` (never null; check `.ok`).
    [[nodiscard]] const Resolved* find(std::string_view name);

    // Convenience: the address, or nullptr when dead/ambiguous.
    [[nodiscard]] void* address(std::string_view name);

    [[nodiscard]] std::string report();

    // ------------------------------------------------------- derived anchors
    //
    // Some globals are only reachable through the code that uses them. These
    // helpers decode the RIP-relative displacement inside a resolved function,
    // so the global is still signature-derived rather than hardcoded.
    //
    // The TLS slot index that leads to the game's service context (and from it
    // the ItemRegistry). It is the dword read by the exact 3-instruction TLS
    // prologue that appears at the start of InGamePlayScreen::render.
    [[nodiscard]] void* tlsSlotDword();

    // ItemRegistry map offsets decoded from the registry's find function:
    //   +0x98 sentinel, +0xa8 buckets, +0xc0 mask. `size` is not referenced by
    //   find, so it is returned as 0 (callers use the documented +0xa0).
    struct ItemMapOffsets {
        std::ptrdiff_t head{0};
        std::ptrdiff_t buckets{0};
        std::ptrdiff_t mask{0};
    };
    [[nodiscard]] ItemMapOffsets itemMapOffsets();

    // ------------------------------------------------- game input globals
    //
    // Resolved from the instructions that write them (offline analysis notes).
    // They are .data globals in the game, i.e. the game's OWN
    // input path: no GetAsyncKeyState / GetCursorPos is involved.
    //
    //   keys   : uint32_t[256], 1 = down
    //   cursor : int16 x at +0, int16 y at +2 (CLIENT PIXELS)
    //   lmb    : uint8, 1 = left button down
    [[nodiscard]] void* inputKeyState();
    [[nodiscard]] void* inputCursor();
    [[nodiscard]] void* inputLeftButton();

    // --------------------------------------------------- chat send function
    //
    // The chat SEND function is not reachable by a prologue signature (it shares
    // its prologue with siblings). It is resolved from a CALL SITE: a unique
    // 46-byte sequence that contains `call rel32` to it:
    //
    //   0x1661323  E8 rel32 ...           ; target = hit + 5 + rel32
    //   -> target 0x15EA060  (1.26.70.3, function range 0x15EA060..0x15EBB72)
    //
    // ABI: `bool sendChat(void* this, std::string& message)`.
    //
    // Returns the function address, or nullptr when the call site did not match.
    // Logs both the hit RVA and the target RVA, and whether they match the
    // expected values above -- a different build must not be hooked blindly.
    [[nodiscard]] void* chatSendTarget();

    void shutdown();

} // namespace mc::sig
