#pragma once
//
// Moonlit Client - product name and version
// -----------------------------------------
// The repository had no version constant at all (the inject banner used to
// print a hardcoded "11 vtables OK" instead). Both strings live here so the
// watermark, the log header and any future about-box cannot drift apart.
//
// Bump `kVersion` when the shipped behaviour changes; it is the string the
// watermark shows.
//
#include <string_view>

namespace mc {
    inline constexpr std::string_view kClientName{"MOONLITNBT"};
    inline constexpr std::string_view kClientVersion{"1.0.1"};
} // namespace mc
