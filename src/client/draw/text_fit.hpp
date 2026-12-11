#pragma once
//
// Moonlit Client - UTF-8 safe length clamping for game strings
// -----------------------------------------------------------
// The text a module hands to the game's TextItem is byte-oriented (MSVC
// std::string), so a cut in the middle of a multi-byte character produces a
// replacement glyph -- exactly the "日本語が化ける" symptom the report has to
// eliminate. The old backend cut every string at 15 bytes (the SSO limit), which
// split Japanese mid-character and truncated most `minecraft:` item names.
//
// Long strings are now supported (allocated with the game's own allocator), so
// clamping only exists as a defensive ceiling. It is kept in its own header so it
// can be unit-tested without the game.
//
#include <cstddef>
#include <string_view>

namespace mc::draw::detail {

    // Returns the largest prefix of `s` that is at most `limit` bytes long AND
    // ends on a UTF-8 character boundary. Never returns a dangling continuation
    // byte, and never grows the input.
    [[nodiscard]] inline std::size_t utf8ClampLength(std::string_view s,
                                                     std::size_t limit) noexcept {
        if (s.size() <= limit) return s.size();
        std::size_t n = limit;
        // Walk back while the byte AT `n` is a continuation byte: the character
        // that starts before `n` would be split by cutting there.
        while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
        return n;
    }

} // namespace mc::draw::detail
