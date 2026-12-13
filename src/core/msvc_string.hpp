#pragma once
//
// Moonlit NBT Client - the MSVC std::string layout in game memory
//
// WHY THIS EXISTS (C-07)
// ----------------------
// Three files used to carry their own copy of the 32-byte layout and their own
// reader/writer: chatinput.cpp (read + clear), gamechat.cpp (write through the
// game's allocator) and the message builder's field offsets. A layout that is
// wrong in one place corrupts a game string; having one copy makes that
// impossible. This is that copy.
//
// LAYOUT (MSVC x64, 32 bytes)
//     +0x00  union { char buf[16]; char* ptr; }
//     +0x10  size_t size
//     +0x18  size_t capacity      (15 for the inline form; >= 16 for heap)
//
// The heap form MUST be allocated with the GAME's allocator: the game frees it
// with its own sized delete, and mixing this DLL's CRT heap into it corrupts the
// process (the same trap tagbuild documents). `write()` therefore takes the
// allocator as a callback instead of using new[].
//
// Header-only so the small test executables and the DLL share it without a new
// object file (and without touching build.ps1).
//
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

#include "../core/memory.hpp"

namespace mc::msvc {

    struct String {
        char          buf[16];
        std::uint64_t size;
        std::uint64_t capacity;
    };
    static_assert(sizeof(String) == 32);

    // Reads the string at `object`. `strict` requires the REAL MSVC invariants
    // (inline form: capacity exactly 15 and size <= 15; heap form: capacity
    // >= 16, size < capacity + 1, buffer outside the header). Loose mode only
    // requires readable bytes with a plausible size -- used for text already
    // committed to, where a small layout difference should degrade, not fail.
    [[nodiscard]] inline bool read(const void* object, std::string* out,
                                   bool strict = false) {
        if (!object || !out || !mem::isReadable(object, sizeof(String))) return false;
        String s{};
        std::memcpy(&s, object, sizeof(s));
        // A chat line is at most a few hundred characters; 8 KiB is the old
        // reader's limit and is generous enough that a long command line is
        // still read (a 4 KiB cap here silently made long commands unreadable,
        // which the send detour would then have forwarded -- P1-5).
        if (s.size > 8192) return false;
        if (s.size > s.capacity) return false;
        out->clear();
        if (s.size == 0) {
            // An empty string is legal in both forms; the capacity still has to
            // be one of the two legal shapes.
            if (strict && s.capacity != 15 && s.capacity < 16) return false;
            return true;
        }
        if (s.capacity >= 0x10) {
            std::uint64_t ptr = 0;
            std::memcpy(&ptr, s.buf, sizeof(ptr));
            if (ptr < 0x10000 || ptr >= 0x7FFFFFFFFFFF) return false;
            if (!mem::isReadable(reinterpret_cast<void*>(ptr), s.size)) return false;
            if (strict) {
                if (s.size >= s.capacity + 1) return false;
                const auto lo = reinterpret_cast<std::uint64_t>(object);
                if (ptr >= lo && ptr < lo + sizeof(String)) return false;
            }
            out->resize(static_cast<std::size_t>(s.size));
            std::memcpy(out->data(), reinterpret_cast<void*>(ptr), s.size);
        } else {
            if (strict && (s.capacity != 15 || s.size > 15)) return false;
            const std::size_t n = s.size < sizeof(s.buf)
                                      ? static_cast<std::size_t>(s.size)
                                      : sizeof(s.buf);
            out->assign(s.buf, n);
        }
        return true;
    }

    // Empties the string IN PLACE (size = 0, first byte NUL). The allocation is
    // left alone so the game's own destructor still frees it correctly.
    //
    // size is written LAST: while size is non-zero the buffer must be readable,
    // so the order matters if the game thread reads it in between.
    inline bool clear(void* object) {
        if (!object || !mem::isReadable(object, sizeof(String))) return false;
        String s{};
        std::memcpy(&s, object, sizeof(s));
        if (s.capacity >= 0x10) {
            std::uint64_t ptr = 0;
            std::memcpy(&ptr, s.buf, sizeof(ptr));
            if (ptr < 0x10000) return false;
            auto* dst = reinterpret_cast<char*>(ptr);
            if (!mem::isReadable(dst, 1)) return false;
            *dst = '\0';
        } else {
            static_cast<char*>(object)[0] = '\0';
        }
        const std::uint64_t zero = 0;
        std::memcpy(static_cast<std::uint8_t*>(object) + 16, &zero, sizeof(zero));
        return true;
    }

    // Writes `value` into `object`. `alloc` is called when the value does not
    // fit inline (size > 15) and MUST return memory from the game's allocator.
    // Returns false, leaving the object untouched, when the allocation fails.
    template <typename Allocator>
    bool write(void* object, std::string_view value, Allocator&& alloc) {
        if (!object || !mem::isReadable(object, sizeof(String))) return false;
        String s{};
        std::memset(&s, 0, sizeof(s));
        s.size = value.size();
        if (value.size() <= sizeof(s.buf) - 1) {
            std::memcpy(s.buf, value.data(), value.size());
            s.capacity = 15;
            std::memcpy(object, &s, sizeof(s));
            return true;
        }
        void* mem = alloc(value.size() + 1);
        if (!mem) return false;
        std::memcpy(mem, value.data(), value.size());
        static_cast<char*>(mem)[value.size()] = '\0';
        std::memcpy(s.buf, &mem, sizeof(void*));
        s.capacity = value.size();   // MSVC allocates capacity + 1
        std::memcpy(object, &s, sizeof(s));
        return true;
    }

} // namespace mc::msvc
