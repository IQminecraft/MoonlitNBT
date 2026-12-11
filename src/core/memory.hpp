#pragma once
//
// Moonlit NBT Client - PE image introspection and signature scanning
//
// Everything here works on the *already loaded* game module, so it is robust to
// ASLR. All absolute addresses handed out are runtime VAs (base + RVA).
//
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mc::mem {

    // ------------------------------------------------------------- module
    struct ModuleInfo {
        std::uint8_t* base{};
        std::size_t   size{};
        std::wstring  path;
        std::string   name;

        [[nodiscard]] std::uint8_t* begin() const noexcept { return base; }
        [[nodiscard]] std::uint8_t* end() const noexcept { return base + size; }
        [[nodiscard]] bool valid() const noexcept { return base != nullptr && size != 0; }
    };

    // The main executable (Minecraft.Windows.exe).
    [[nodiscard]] const ModuleInfo& mainModule();
    // A loaded module by base name, e.g. L"ucrtbase.dll". Empty when absent.
    [[nodiscard]] ModuleInfo findModule(std::wstring_view name);

    // ------------------------------------------------------------- ranges
    struct Section {
        std::string   name;      // ".text", ".rdata", ...
        std::uint8_t* start{};
        std::size_t   size{};
        std::uint32_t characteristics{};
        [[nodiscard]] bool executable() const noexcept;
        [[nodiscard]] bool readable() const noexcept;
    };

    // Sections of the main module, in file order.
    [[nodiscard]] const std::vector<Section>& sections();
    [[nodiscard]] std::optional<Section> findSection(std::string_view name);
    // The concatenation of all executable sections.
    [[nodiscard]] const std::vector<Section>& executableSections();

    [[nodiscard]] constexpr bool isExecutableProtection(std::uint32_t c) noexcept {
        return (c & 0x20000000u) != 0;  // IMAGE_SCN_MEM_EXECUTE
    }
    [[nodiscard]] constexpr bool isReadableProtection(std::uint32_t c) noexcept {
        return (c & 0x40000000u) != 0;  // IMAGE_SCN_MEM_READ
    }

    // ---------------------------------------------------------- patterns
    // A signature is an IDA-style byte pattern: hex pairs separated by spaces,
    // with `?` or `??` as a single-byte wildcard, e.g.
    //     "48 89 5C 24 ?? 57 48 83 EC 20"
    // `*` is accepted as a shorthand for an arbitrary run of bytes only when it
    // is the sole separator form (see parsePattern's `allowStar`).
    class Pattern {
    public:
        [[nodiscard]] static std::optional<Pattern> parse(std::string_view text,
                                                          std::string* error = nullptr);

        [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
        [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }
        [[nodiscard]] const std::string& text() const noexcept { return text_; }

        // True when the pattern matches at `at`.
        [[nodiscard]] bool matchesAt(const std::uint8_t* at) const noexcept;

        // Literal anchor used to accelerate scanning (longest wildcard-free run).
        [[nodiscard]] std::size_t   anchorOffset() const noexcept { return anchorOffset_; }
        [[nodiscard]] const std::string& anchor() const noexcept { return anchor_; }

    private:
        struct Byte {
            std::uint8_t value{};
            bool         wildcard{};
        };
        std::string       text_;
        std::vector<Byte> bytes_;
        // Longest prefix/suffix that contains no wildcard, used to speed up the
        // scan by first searching for a literal anchor.
        std::size_t anchorOffset_{0};
        std::string anchor_;
    };

    struct ScanResult {
        std::uint8_t* address{};
        // Total matches found (may exceed the scan cap). It STARTS AT ZERO: the
        // old initialiser was 1, so a scan that found nothing still reported
        // `unique()`, and a null address could look like a verified unique hit.
        // Every signature in the table depends on this being right.
        std::size_t   count{0};
        bool          unique() const noexcept { return count == 1; }
    };

    struct ScanOptions {
        // Stop after this many matches. Scans are usually `uniqueOnly` so the
        // default of 8 keeps the cost negligible while still detecting
        // ambiguity.
        std::size_t maxMatches{8};
        // Restrict to these ranges; empty means all executable sections.
        const std::vector<Section>* ranges{nullptr};
    };

    // Scans the main module's executable sections.
    [[nodiscard]] ScanResult scan(const Pattern& p, const ScanOptions& opts = {});
    [[nodiscard]] ScanResult scan(std::string_view patternText, const ScanOptions& opts = {});

    // Convenience: resolve a pattern to a single address, logging when the
    // match is missing or ambiguous. Returns nullptr on failure.
    [[nodiscard]] std::uint8_t* resolve(std::string_view name,
                                        std::string_view patternText,
                                        bool required = true,
                                        std::string* diagnostic = nullptr);

    // ----------------------------------------------------------- helpers
    // Reads a RIP-relative displacement at `at` (the displacement itself) and
    // returns the target address for an instruction ending at `at + 4`.
    [[nodiscard]] std::uint8_t* ripTarget(const std::uint8_t* instrEnd,
                                          const std::uint8_t* dispAt) noexcept;

    // Follows a `lea reg, [rip+disp]` style reference and returns the pointed-to
    // address, or nullptr when it lands outside the module.
    [[nodiscard]] std::uint8_t* resolveRip(const std::uint8_t* dispAt) noexcept;

    [[nodiscard]] bool inMainModule(const void* p) noexcept;

    // True when [p, p+n) is committed and readable. Uses VirtualQuery, so it is
    // safe to call with arbitrary pointers (MinGW has no SEH).
    [[nodiscard]] bool isReadable(const void* p, std::size_t n) noexcept;

    // True when [p, p+n) is committed and executable. Used to refuse hooking an
    // address that is not actually code (which would corrupt memory).
    [[nodiscard]] bool isExecutable(const void* p, std::size_t n = 1) noexcept;

    // True when [p, p+n) is committed and writable.
    [[nodiscard]] bool isWritable(const void* p, std::size_t n) noexcept;

    // Copies into game memory only after proving the destination is writable.
    // Returns false instead of faulting.
    bool safeWrite(void* dst, const void* src, std::size_t n) noexcept;

    // Safe primitive reads. Return std::nullopt instead of faulting.
    template <typename T>
    [[nodiscard]] std::optional<T> tryRead(const void* p) noexcept {
        if (!isReadable(p, sizeof(T))) return std::nullopt;
        T out{};
        std::memcpy(&out, p, sizeof(T));
        return out;
    }

    // Follows a chain of pointer dereferences with the given byte offsets, e.g.
    // `follow(obj, 0x8, 0x10)` reads `*(void**)(*(uint8_t**)obj + 0x8) + 0x10`.
    [[nodiscard]] void* follow(const void* base, std::initializer_list<std::ptrdiff_t> offsets) noexcept;

    // UTF-16 -> UTF-8.
    [[nodiscard]] std::string narrow(std::wstring_view w);

    // ------------------------------------------------------- vtable utils
    // Index of `fn` inside the MSVC vtable that owns it. Returns -1 on failure.
    [[nodiscard]] int vtableIndexOf(void* object, void* fn);

    // MSVC RTTI: returns the decorated type name (e.g. ".?AVCompoundTag@@")
    // for an object, or "" when RTTI is unavailable.
    [[nodiscard]] std::string rttiNameOf(void* object);

    // Resolves a vtable from a decorated RTTI name such as ".?AVItemStack@@",
    // searching the module's data sections for the COL -> vtable link.
    // Returns the vtable address (i.e. the address of the first function slot).
    [[nodiscard]] std::uint8_t* vtableByName(std::string_view decoratedName);

    // ------------------------------------------------------------ console
    // Enables a debug console (useful for development builds).
    void attachConsole();
    void detachConsole();

} // namespace mc::mem
