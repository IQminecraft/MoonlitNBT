#pragma once
//
// Moonlit NBT Client - game-side descriptors
//
// The version-dependent address/offset table lives in game_profile.hpp; this
// header holds the helpers that turn a FILE VA into a live pointer and the
// pure-read validators for Tag objects.
//
// `game::initialize()` selects the profile for the running module
// (`game::selectProfile()`), validates it, and reports what failed so init can
// abort cleanly instead of calling a wrong address.
//
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../core/memory.hpp"
#include "game_profile.hpp"

namespace mc::game {

    // Converts a file VA (preferred ImageBase 0x140000000) to a runtime pointer
    // in the loaded module. ASLR-safe.
    [[nodiscard]] void* va(std::uintptr_t fileVa) noexcept;

    template <typename T> [[nodiscard]] T* ptr(std::uintptr_t fileVa) noexcept {
        return static_cast<T*>(va(fileVa));
    }

    // Shortcut for the active profile.
    [[nodiscard]] inline const Profile& P() noexcept { return profile(); }

    // ------------------------------------------------------------- results
    struct Resolved {
        bool ok{false};
        std::string summary;
        std::vector<std::string> failures;
    };

    // Selects the version profile, validates it against the live module, and
    // logs a report. Returns what failed.
    [[nodiscard]] const Resolved& initialize();

    // Human-readable report of the resolved table.
    [[nodiscard]] std::string report();

    // --------------------------------------------------------- tag helpers
    // True when `p` looks like a live Tag object (vtable inside the module and
    // the getId slot's thunk returning a plausible TagType).
    [[nodiscard]] bool looksLikeTag(const void* p) noexcept;

    // Reads TagType from a live tag, or -1.
    [[nodiscard]] int tagIdOf(const void* tag) noexcept;

    // Reads the TagType that the `getId` thunk at `slot` of `tag`'s vtable would
    // return, or -1 when that slot is not a `mov al, imm8; ret` thunk.
    [[nodiscard]] int tagIdAtSlot(const void* tag, int slot) noexcept;

    // Calls the virtual at `slot` on a game object.
    template <typename Ret, typename... Args>
    Ret callVirtual(void* object, int slot, Args... args) {
        auto** vtbl = *reinterpret_cast<void***>(object);
        using Fn = Ret (*)(void*, Args...);
        return reinterpret_cast<Fn>(vtbl[slot])(object, args...);
    }

} // namespace mc::game
