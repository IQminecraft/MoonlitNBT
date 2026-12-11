//
// Moonlit NBT Client - PE image introspection and signature scanning
//
#include "memory.hpp"
#include "log.hpp"
#include "perf.hpp"

#include <windows.h>
#include <psapi.h>

#include <algorithm>
#include <cstring>

namespace mc::mem {
    namespace {

        ModuleInfo     g_main{};
        std::vector<Section> g_sections;
        std::vector<Section> g_execSections;
        bool           g_initialized = false;

        // IMAGE_SCN_MEM_* bits.
        constexpr std::uint32_t SCN_MEM_EXECUTE = 0x20000000u;
        constexpr std::uint32_t SCN_MEM_READ    = 0x40000000u;

        void enumerateMainModule() {
            if (g_initialized) return;
            g_initialized = true;

            const HMODULE h = GetModuleHandleW(nullptr);
            if (!h) return;

            g_main.base = reinterpret_cast<std::uint8_t*>(h);

            MODULEINFO mi{};
            if (GetModuleInformation(GetCurrentProcess(), h, &mi, sizeof(mi))) {
                g_main.size = mi.SizeOfImage;
            }

            wchar_t path[MAX_PATH]{};
            if (GetModuleFileNameW(h, path, MAX_PATH)) {
                g_main.path = path;
                const auto slash = g_main.path.find_last_of(L"\\/");
                g_main.name = narrow(g_main.path.substr(
                    slash == std::wstring::npos ? 0 : slash + 1));
            }

            if (!g_main.valid()) return;

            // ---- PE section table
            const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_main.base);
            if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
            const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_main.base + dos->e_lfanew);
            if (nt->Signature != IMAGE_NT_SIGNATURE) return;

            const auto* sec = IMAGE_FIRST_SECTION(nt);
            for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
                Section s;
                char name[9]{};
                std::memcpy(name, sec->Name, 8);
                s.name = name;
                s.start = g_main.base + sec->VirtualAddress;
                s.size = sec->Misc.VirtualSize ? sec->Misc.VirtualSize : sec->SizeOfRawData;
                s.characteristics = sec->Characteristics;

                if (s.size == 0 || !s.readable()) continue;
                g_sections.push_back(s);
                if (s.executable()) g_execSections.push_back(s);
            }

            log::info("module {} base={:p} size=0x{:X} sections={} exec={}",
                      g_main.name, static_cast<void*>(g_main.base), g_main.size,
                      g_sections.size(), g_execSections.size());
        }

        std::string toNarrow(std::wstring_view w) {
            if (w.empty()) return {};
            const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                              nullptr, 0, nullptr, nullptr);
            std::string out(static_cast<std::size_t>(n), '\0');
            WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                                out.data(), n, nullptr, nullptr);
            return out;
        }

    } // namespace

    std::string narrow(std::wstring_view w) { return toNarrow(w); }

    bool Section::executable() const noexcept { return isExecutableProtection(characteristics); }
    bool Section::readable() const noexcept { return isReadableProtection(characteristics); }

    const ModuleInfo& mainModule() {
        enumerateMainModule();
        return g_main;
    }

    ModuleInfo findModule(std::wstring_view name) {
        ModuleInfo out;
        const HMODULE h = GetModuleHandleW(name.empty() ? nullptr : std::wstring(name).c_str());
        if (!h) return out;
        out.base = reinterpret_cast<std::uint8_t*>(h);
        MODULEINFO mi{};
        if (GetModuleInformation(GetCurrentProcess(), h, &mi, sizeof(mi))) {
            out.size = mi.SizeOfImage;
        }
        out.name = toNarrow(name);
        return out;
    }

    const std::vector<Section>& sections() {
        enumerateMainModule();
        return g_sections;
    }

    const std::vector<Section>& executableSections() {
        enumerateMainModule();
        return g_execSections;
    }

    std::optional<Section> findSection(std::string_view name) {
        for (const auto& s : sections()) {
            if (s.name == name) return s;
        }
        return std::nullopt;
    }

    // ------------------------------------------------------------ Pattern
    namespace {

        int hexVal(char c) noexcept {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        }

        bool isSpaceChar(char c) noexcept { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

    } // namespace

    std::optional<Pattern> Pattern::parse(std::string_view text, std::string* error) {
        auto setErr = [&](std::string msg) -> std::optional<Pattern> {
            if (error) *error = std::move(msg);
            return std::nullopt;
        };

        Pattern p;
        p.text_ = std::string(text);

        std::size_t i = 0;
        while (i < text.size()) {
            while (i < text.size() && isSpaceChar(text[i])) ++i;
            if (i >= text.size()) break;

            const char c = text[i];

            if (c == '?') {
                // "?" or "??"
                ++i;
                if (i < text.size() && text[i] == '?') ++i;
                p.bytes_.push_back({0, true});
                continue;
            }

            if (c == '*') {
                return setErr("'*' ワイルドカードは未対応です (use '?' per byte)");
            }

            const int hi = hexVal(c);
            if (hi < 0) {
                return setErr(std::string("16進数ではない文字: '") + c + "'");
            }
            if (i + 1 >= text.size()) {
                return setErr("16進数が 1 桁で終わっています (odd hex digit)");
            }
            const int lo = hexVal(text[i + 1]);
            if (lo < 0) {
                return setErr(std::string("16進数ではない文字: '") + text[i + 1] + "'");
            }
            p.bytes_.push_back({static_cast<std::uint8_t>((hi << 4) | lo), false});
            i += 2;
        }

        if (p.bytes_.empty()) return setErr("空のパターンです (empty pattern)");

        // Pick the longest literal run as the scan anchor.
        std::size_t bestLen = 0, bestOff = 0;
        std::size_t runStart = 0, runLen = 0;
        for (std::size_t k = 0; k < p.bytes_.size(); ++k) {
            if (!p.bytes_[k].wildcard) {
                if (runLen == 0) runStart = k;
                ++runLen;
                if (runLen > bestLen) { bestLen = runLen; bestOff = runStart; }
            } else {
                runLen = 0;
            }
        }
        p.anchorOffset_ = bestOff;
        p.anchor_.reserve(bestLen);
        for (std::size_t k = 0; k < bestLen; ++k) {
            p.anchor_.push_back(static_cast<char>(p.bytes_[bestOff + k].value));
        }
        return p;
    }

    bool Pattern::matchesAt(const std::uint8_t* at) const noexcept {
        for (std::size_t i = 0; i < bytes_.size(); ++i) {
            if (bytes_[i].wildcard) continue;
            if (at[i] != bytes_[i].value) return false;
        }
        return true;
    }

    // --------------------------------------------------------- scanning
    ScanResult scan(const Pattern& p, const ScanOptions& opts) {
        ScanResult res;
        if (p.empty()) return res;

        const auto& ranges = opts.ranges ? *opts.ranges : executableSections();
        const std::size_t plen = p.size();
        if (plen == 0) return res;

        const std::size_t anchorOff = p.anchorOffset();
        const std::string& anchor = p.anchor();

        for (const auto& s : ranges) {
            if (!s.start || s.size < plen) continue;

            const std::size_t limit = s.size - plen;
            for (std::size_t off = 0; off <= limit;) {
                if (anchor.empty()) {
                    if (p.matchesAt(s.start + off)) {
                        if (!res.address) res.address = s.start + off;
                        if (++res.count >= opts.maxMatches) return res;
                    }
                    ++off;
                    continue;
                }

                if (anchorOff > limit - off) break;

                // Search for the anchor's first byte, then verify the whole run.
                const void* hit = std::memchr(s.start + off + anchorOff,
                                              static_cast<unsigned char>(anchor[0]),
                                              limit - off - anchorOff + 1);
                if (!hit) break;

                const auto* cand = static_cast<const std::uint8_t*>(hit) - anchorOff;
                if (std::memcmp(cand + anchorOff, anchor.data(), anchor.size()) == 0 &&
                    p.matchesAt(cand)) {
                    if (!res.address) res.address = const_cast<std::uint8_t*>(cand);
                    if (++res.count >= opts.maxMatches) return res;
                }
                off = static_cast<std::size_t>(cand - s.start) + 1;
            }
        }
        return res;
    }

    ScanResult scan(std::string_view patternText, const ScanOptions& opts) {
        std::string err;
        const auto p = Pattern::parse(patternText, &err);
        if (!p) {
            log::error("不正なシグネチャ '{}': {}", patternText, err);
            return {};
        }
        return scan(*p, opts);
    }

    std::uint8_t* resolve(std::string_view name, std::string_view patternText,
                          bool required, std::string* diagnostic) {
        const auto r = scan(patternText, ScanOptions{8, nullptr});

        if (r.count == 0) {
            const std::string msg = std::format("シグネチャ '{}' が見つかりません ({})",
                                                name, patternText);
            if (diagnostic) *diagnostic = msg;
            if (required) log::error("{}", msg);
            else          log::warn("{}", msg);
            return nullptr;
        }
        if (r.count > 1) {
            const std::string msg = std::format(
                "シグネチャ '{}' が {} 箇所に一致しました (一意ではありません)",
                name, r.count);
            if (diagnostic) *diagnostic = msg;
            log::warn("{}", msg);
            // Still return the first match: for these call sites a duplicate is
            // reported loudly but the primary match is nearly always correct.
        }
        log::info("解決 {} -> {:p}", name, static_cast<void*>(r.address));
        return r.address;
    }

    std::uint8_t* ripTarget(const std::uint8_t* instrEnd, const std::uint8_t* dispAt) noexcept {
        std::int32_t disp{};
        std::memcpy(&disp, dispAt, sizeof(disp));
        return const_cast<std::uint8_t*>(instrEnd) + disp;
    }

    std::uint8_t* resolveRip(const std::uint8_t* dispAt) noexcept {
        std::int32_t disp{};
        std::memcpy(&disp, dispAt, sizeof(disp));
        auto* target = const_cast<std::uint8_t*>(dispAt + 4) + disp;
        return inMainModule(target) ? target : nullptr;
    }

    bool inMainModule(const void* p) noexcept {
        const auto& m = mainModule();
        if (!m.valid()) return false;
        const auto* b = static_cast<const std::uint8_t*>(p);
        return b >= m.begin() && b < m.end();
    }

    // ------------------------------------------------------- safe reads
    //
    // MinGW-w64 has no MSVC __try/__except, so instead of catching faults we
    // prove readability up front with VirtualQuery. This is the standard
    // technique and is safe for arbitrary (possibly wild) pointers.
    namespace {

        bool rangeReadable(const void* p, std::size_t n) noexcept {
            if (!p || n == 0) return false;
            const auto* cur = static_cast<const std::uint8_t*>(p);
            std::size_t left = n;

            while (left > 0) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (VirtualQuery(cur, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;

                if (mbi.State != MEM_COMMIT) return false;
                if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
                const DWORD readable = PAGE_READONLY | PAGE_READWRITE |
                                       PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                       PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
                if ((mbi.Protect & readable) == 0) return false;

                const auto* regionEnd = static_cast<const std::uint8_t*>(mbi.BaseAddress) +
                                        mbi.RegionSize;
                if (regionEnd <= cur) return false;
                const std::size_t avail = static_cast<std::size_t>(regionEnd - cur);
                if (avail >= left) return true;
                left -= avail;
                cur = regionEnd;
            }
            return true;
        }

    } // namespace

    bool isReadable(const void* p, std::size_t n) noexcept { return rangeReadable(p, n); }

    namespace {

        // Shared page walk. `accept` decides whether a page protection is usable.
        template <typename Accept>
        bool walkPages(const void* p, std::size_t n, Accept accept) noexcept {
            if (!p || n == 0) return false;
            mc::perf::vq();   // one VirtualQuery-backed check (perf flag decides)
            const auto* cur = static_cast<const std::uint8_t*>(p);
            std::size_t left = n;
            while (left > 0) {
                MEMORY_BASIC_INFORMATION mbi{};
                if (VirtualQuery(cur, &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
                if (mbi.State != MEM_COMMIT) return false;
                if (!accept(mbi.Protect)) return false;
                const auto* end = static_cast<const std::uint8_t*>(mbi.BaseAddress) +
                                  mbi.RegionSize;
                if (end <= cur) return false;
                const std::size_t avail = static_cast<std::size_t>(end - cur);
                const std::size_t step = (avail < left) ? avail : left;
                cur += step;
                left -= step;
            }
            return true;
        }

        bool pageExecutable(DWORD prot) noexcept {
            // VirtualQuery yields PAGE_* constants here, NOT IMAGE_SCN_* section
            // flags. Comparing against the section flag 0x20000000 always
            // failed, which made every real code page look non-executable and
            // broke ItemStack hook installation in the live game.
            if (prot & (PAGE_GUARD | PAGE_NOACCESS)) return false;
            const DWORD basic = prot & 0xFF;
            return basic == PAGE_EXECUTE || basic == PAGE_EXECUTE_READ ||
                   basic == PAGE_EXECUTE_READWRITE || basic == PAGE_EXECUTE_WRITECOPY;
        }

        bool pageWritable(DWORD prot) noexcept {
            if (prot & (PAGE_GUARD | PAGE_NOACCESS)) return false;
            const DWORD basic = prot & 0xFF;
            return basic == PAGE_READWRITE || basic == PAGE_WRITECOPY ||
                   basic == PAGE_EXECUTE_READWRITE || basic == PAGE_EXECUTE_WRITECOPY;
        }

    } // namespace

    bool isExecutable(const void* p, std::size_t n) noexcept {
        return walkPages(p, n, &pageExecutable);
    }

    bool isWritable(const void* p, std::size_t n) noexcept {
        return walkPages(p, n, &pageWritable);
    }

    bool safeWrite(void* dst, const void* src, std::size_t n) noexcept {
        if (!dst || !src || n == 0) return false;
        if (!isWritable(dst, n)) return false;
        // Same reasoning as safeRead (see core/heap.cpp): the game can free the
        // page between the check and the copy, and a fault raised inside the
        // CRT's memcpy escapes the vectored guard because its RIP is not in this
        // module. WriteProcessMemory on our own process reports the failure
        // instead of raising it.
        SIZE_T written = 0;
        if (!WriteProcessMemory(GetCurrentProcess(), dst, src, n, &written) ||
            written != n) {
            return false;
        }
        return true;
    }

    void* follow(const void* base, std::initializer_list<std::ptrdiff_t> offsets) noexcept {
        const auto* cur = static_cast<const std::uint8_t*>(base);
        for (const std::ptrdiff_t off : offsets) {
            if (!cur || !rangeReadable(cur + off, sizeof(void*))) return nullptr;
            cur = *reinterpret_cast<const std::uint8_t* const*>(cur + off);
        }
        return const_cast<std::uint8_t*>(cur);
    }

    // ------------------------------------------------------------ RTTI
    //
    // MSVC layout:
    //   vtable[-1] -> _RTTICompleteObjectLocator*
    //   COL + 0x0C (x64) -> TypeDescriptor* (RVA, relative to the image base)
    //   TypeDescriptor + 0x10 -> char name[]  (".?AVFoo@@")
    //
    namespace {

        struct RTTICompleteObjectLocator {
            std::uint32_t signature;
            std::uint32_t offset;
            std::uint32_t cdOffset;
            std::uint32_t pTypeDescriptor;      // RVA
            std::uint32_t pClassDescriptor;     // RVA
            std::uint32_t pSelf;                // RVA (only when signature==1)
        };

        struct TypeDescriptor {
            std::uint32_t vfptr;
            std::uint32_t spare;
            char          name[1];
        };

    } // namespace

    std::string rttiNameOf(void* object) {
        if (!object || !rangeReadable(object, sizeof(void*))) return {};

        const auto* vtbl = *reinterpret_cast<std::uintptr_t* const*>(object);
        if (!vtbl || !rangeReadable(vtbl - 1, sizeof(std::uintptr_t))) return {};

        const auto colRva = static_cast<std::uint32_t>(vtbl[-1]);
        if (colRva == 0) return {};

        const auto& m = mainModule();
        if (!m.valid() || colRva >= m.size) return {};

        const auto* col = reinterpret_cast<const RTTICompleteObjectLocator*>(m.base + colRva);
        if (!rangeReadable(col, sizeof(*col))) return {};
        if (col->signature != 0 && col->signature != 1) return {};
        if (col->pTypeDescriptor == 0 || col->pTypeDescriptor >= m.size) return {};

        const auto* td = reinterpret_cast<const TypeDescriptor*>(m.base + col->pTypeDescriptor);
        if (!rangeReadable(td, 24)) return {};
        // Sanity: the name must start with the MSVC prefix.
        if (td->name[0] != '.' || td->name[1] != '?') return {};

        // Bound the scan for the terminator.
        const std::size_t maxName = 512;
        std::size_t len = 0;
        while (len < maxName && rangeReadable(td->name + len, 1) && td->name[len] != '\0') ++len;
        if (len == 0 || len >= maxName) return {};
        return std::string(td->name, len);
    }

    int vtableIndexOf(void* object, void* fn) {
        if (!object || !fn) return -1;

        const auto* vtbl = *reinterpret_cast<std::uintptr_t* const*>(object);
        if (!vtbl) return -1;

        for (int i = 0; i < 512; ++i) {
            if (!rangeReadable(vtbl + i, sizeof(std::uintptr_t))) break;
            const std::uintptr_t slot = vtbl[i];
            if (slot == 0) break;
            if (reinterpret_cast<void*>(slot) == fn) return i;
        }
        return -1;
    }

    std::uint8_t* vtableByName(std::string_view decoratedName) {
        const auto& m = mainModule();
        if (!m.valid()) return nullptr;

        // 1. Locate the TypeDescriptor whose name matches.
        std::vector<std::uint32_t> tdRvas;
        for (const auto& s : sections()) {
            if (s.size < decoratedName.size() + 17) continue;
            const char* begin = reinterpret_cast<const char*>(s.start);
            const char* end = begin + s.size - decoratedName.size();
            for (const char* q = begin; q <= end; ++q) {
                if (q[0] != '.' || q[1] != '?') continue;
                if (std::memcmp(q, decoratedName.data(), decoratedName.size()) != 0) continue;
                // Must be the start of the TypeDescriptor name (preceded by the
                // 8-byte descriptor header, and terminated by NUL).
                const std::uint32_t tdRva = static_cast<std::uint32_t>(
                    reinterpret_cast<const std::uint8_t*>(q) - m.base);
                if (tdRva < 16) continue;
                if (q[decoratedName.size()] != '\0') continue;
                tdRvas.push_back(tdRva - 16);
            }
        }
        if (tdRvas.empty()) {
            log::warn("RTTI '{}' の TypeDescriptor が見つかりません", decoratedName);
            return nullptr;
        }

        // 2. Walk .rdata for a COL referencing one of those descriptors.
        const auto colRange = findSection(".rdata");
        std::vector<std::uint32_t> vtableRvas;

        auto scanCols = [&](const Section& sec) {
            if (sec.size < sizeof(RTTICompleteObjectLocator)) return;
            const std::size_t n = sec.size - sizeof(RTTICompleteObjectLocator);
            for (std::size_t off = 0; off <= n; off += 4) {
                const auto* col = reinterpret_cast<const RTTICompleteObjectLocator*>(sec.start + off);
                if (col->signature != 1) continue;
                if (!std::ranges::contains(tdRvas, col->pTypeDescriptor)) continue;

                // COL RVA, used to find the vtable that points back at it.
                const std::uint32_t colRva = static_cast<std::uint32_t>(
                    reinterpret_cast<const std::uint8_t*>(col) - m.base);

                // Find a pointer to this COL anywhere in the data sections; the
                // vtable starts 8 bytes later (slot 0 follows the COL pointer).
                for (const auto& ds : sections()) {
                    if (ds.size < 8) continue;
                    const std::uint32_t* p = reinterpret_cast<const std::uint32_t*>(ds.start);
                    const std::size_t count = ds.size / 4;
                    for (std::size_t i = 0; i + 1 < count; ++i) {
                        if (p[i] != colRva) continue;
                        // MSVC x64 stores the COL as a 4-byte RVA followed by
                        // the first virtual function pointer.
                        const std::uint32_t vtableRva = static_cast<std::uint32_t>(
                            reinterpret_cast<const std::uint8_t*>(&p[i]) - m.base + 4);
                        if (vtableRva < m.size) vtableRvas.push_back(vtableRva);
                    }
                }
            }
        };

        if (colRange) scanCols(*colRange);
        for (const auto& s : sections()) {
            if (s.name == ".rdata") continue;
            if (s.name == ".text" || s.name == ".pdata") continue;
            scanCols(s);
        }

        if (vtableRvas.empty()) {
            log::warn("RTTI '{}' の vtable が見つかりません", decoratedName);
            return nullptr;
        }
        std::ranges::sort(vtableRvas);
        vtableRvas.erase(std::unique(vtableRvas.begin(), vtableRvas.end()), vtableRvas.end());

        log::info("RTTI {} -> vtable {:p} (候補 {} 件)", decoratedName,
                  static_cast<void*>(m.base + vtableRvas.front()), vtableRvas.size());
        return m.base + vtableRvas.front();
    }

    // ----------------------------------------------------------- console
    namespace {
        bool g_console = false;
    }

    void attachConsole() {
        if (g_console) return;
        if (AllocConsole()) {
            FILE* f = nullptr;
            freopen_s(&f, "CONOUT$", "w", stdout);
            freopen_s(&f, "CONOUT$", "w", stderr);
            SetConsoleTitleW(L"Moonlit NBT Client - debug console");
            g_console = true;
        }
    }

    void detachConsole() {
        if (!g_console) return;
        FreeConsole();
        g_console = false;
    }

} // namespace mc::mem
