#pragma once
//
// Embedded copy of the Education crack resource pack (Adon.mcpack).
//
#include <cstddef>
#include <cstdint>

namespace mc::edu::pack {

    struct File {
        const char*          path;
        const unsigned char* data;
        std::size_t          size;
    };

    extern const File        kFiles[];
    extern const std::size_t kFileCount;

    // Header UUID/version from manifest.json. `global_resource_packs.json`
    // refers to the header UUID (not the resources module UUID).
    inline constexpr char kPackId[] = "11100a22-bbbb-aa99-9901-00002908861e";
    inline constexpr int  kPackVersion[3] = {1, 0, 0};

    // Folder under com.mojang/resource_packs.
    inline constexpr char kPackFolder[] = "EducationCrackAddon";

} // namespace mc::edu::pack
