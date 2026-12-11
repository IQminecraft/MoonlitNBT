#pragma once
//
// Moonlit NBT Client - Mojangson (SNBT) parser
//
// Reads the Minecraft "Mojangson" text form used by commands such as
//   {display:{Name:"{\"text\":\"hi\"}"},Count:1b}
// and turns it into an mc::nbt tag tree.
//
// The grammar accepted here is a superset of Bedrock's, because real-world
// `.nbt write` payloads are often malformed in specific, recoverable ways:
//   * whitespace anywhere
//   * single-quoted strings
//   * bare (unquoted) string values:  {Name:hello}
//   * trailing commas:                {a:1b,}
//   * missing final `}`:              {a:1b
//   * lowercase / uppercase type suffixes
//   * `[B;..] [I;..] [L;..]` typed arrays and plain `[..]` lists
//   * leading `{` with trailing junk is an error unless junk is whitespace
//
// Strictness is exposed via Options so callers can require well-formed input.
//
#include <cstddef>
#include <string>
#include <string_view>

#include "tag.hpp"

namespace mc::nbt {

    struct ParseOptions {
        // Append a missing closing `}` / `]` instead of failing.
        bool autoClose = true;
        // Accept `{a:1b,}`.
        bool allowTrailingCommas = true;
        // Accept `{Name:hello}` (unquoted, non-numeric value).
        bool allowBareStrings = true;
        // Accept `'...'` in addition to `"..."`.
        bool allowSingleQuotes = true;
        // Accept `true` / `false` as byte tags.
        bool allowBooleans = true;
        // Accept `1.0` (no suffix) as a double instead of an int.
        bool dotImpliesDouble = true;
        // Cap on nesting depth, guards against stack exhaustion on hostile input.
        int maxDepth = 512;
        // Cap on the number of elements/tags produced.
        std::size_t maxElements = 1u << 22;
    };

    struct ParseError {
        std::string message;   // human readable, Japanese-friendly
        std::size_t offset{};  // byte offset into the input
        bool        ok{true};

        explicit operator bool() const noexcept { return ok; }
    };

    struct ParseResult {
        TagPtr     tag;    // null on failure
        ParseError error;  // .ok == true on success

        [[nodiscard]] bool good() const noexcept { return tag != nullptr; }
    };

    // Parses one tag from the front of `text`. Trailing whitespace is allowed;
    // any other trailing content is reported as an error unless `allowTrailing`
    // is set.
    ParseResult parse(std::string_view text,
                      const ParseOptions& opts = {},
                      bool allowTrailing = false);

    // Parses and requires the whole input to be a single compound tag.
    ParseResult parseCompound(std::string_view text, const ParseOptions& opts = {});

    // True when `text` starts with `{` and ends with `}` (after trimming
    // whitespace) - the cheap gate Horion's `.nbt write` used.
    [[nodiscard]] bool looksLikeCompound(std::string_view text) noexcept;

    // Trims ASCII whitespace from both ends.
    [[nodiscard]] std::string_view trim(std::string_view s) noexcept;

} // namespace mc::nbt
