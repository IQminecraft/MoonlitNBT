//
// Moonlit NBT Client - reader for the game's LIVE NBT objects
//
#include "gamenbt.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "game.hpp"

#include <cstring>
#include <format>
#include <type_traits>
#include <vector>

namespace mc::gamenbt {
    namespace {

        // ---------------------------------------------------- guarded loads
        std::uint8_t* loadPtr(const std::uint8_t* p) noexcept {
            std::uint8_t* v = nullptr;
            if (!mem::safeRead(p, &v, sizeof(v))) return nullptr;
            return v;
        }

        bool loadU64(const std::uint8_t* p, std::uint64_t& out) noexcept {
            return mem::safeRead(p, &out, sizeof(out));
        }

        bool loadU32(const std::uint8_t* p, std::uint32_t& out) noexcept {
            return mem::safeRead(p, &out, sizeof(out));
        }

        bool loadI8(const std::uint8_t* p, std::int8_t& out) noexcept {
            return mem::safeRead(p, &out, 1);
        }

        bool loadI16(const std::uint8_t* p, std::int16_t& out) noexcept {
            return mem::safeRead(p, &out, sizeof(out));
        }

        bool loadI32(const std::uint8_t* p, std::int32_t& out) noexcept {
            return mem::safeRead(p, &out, sizeof(out));
        }

        bool loadI64(const std::uint8_t* p, std::int64_t& out) noexcept {
            return mem::safeRead(p, &out, sizeof(out));
        }

        bool loadF32(const std::uint8_t* p, float& out) noexcept {
            return mem::safeRead(p, &out, sizeof(out));
        }

        bool loadF64(const std::uint8_t* p, double& out) noexcept {
            return mem::safeRead(p, &out, sizeof(out));
        }

        nbt::TagPtr convert(const void* tag, const ReadLimits& L, int depth);

        // Resolves the child Tag that a map node holds at +0x40.
        //
        // This was the single most damaging bug in the reader. The node's value
        // area is where the child Tag OBJECT begins, so the qword there is the
        // child's VTABLE -- not a pointer to the child. Dereferencing it (the
        // original behaviour) fed a vtable address to the converter, which then
        // read slot 5 of a code pointer and rejected every child. Keys still
        // read correctly because they come from the tree structure, so the
        // failure looked like "the SNBT writer is broken" rather than "the
        // layout is misread", and every synthetic test passed because the
        // fixtures encoded the same wrong assumption.
        //
        // Live proof: for the tagged item, node+0x40 held 0x...da73f60 (IntTag's
        // vtable) for key "Damage" and 0x...d9cf120 (ListTag's vtable) for key
        // "ench" -- exactly the right types, but as vtables.
        //
        // Both interpretations are tried so the reader is correct either way:
        // a build that really uses `Tag*` still works.
        const void* resolveNodeValue(const std::uint8_t* node) {
            const std::uint8_t* slot = node + game::P().nodeValue;

            // (a) pointer form: the qword is a Tag*.
            std::uint8_t* asPtr = nullptr;
            if (mem::safeRead(slot, &asPtr, sizeof(asPtr)) && asPtr) {
                if (game::tagIdOf(asPtr) >= 1) return asPtr;
            }

            // (b) inline form: the Tag object starts right here.
            if (game::tagIdOf(slot) >= 1) return slot;

            return nullptr;
        }

        // Walks the RB tree in order, calling fn(key, tag) for each entry.
        // `tag` is the RESOLVED child Tag pointer. Returns false when the header
        // itself could not be read.
        template <typename Fn>
        bool walkTree(const std::uint8_t* header, Fn&& fn, std::size_t maxEntries) {
            if (!header) return false;

            std::uint8_t* root = nullptr;
            if (!mem::safeRead(header + game::P().mapHeaderRoot, &root, sizeof(root))) return false;
            if (!root) return true;   // empty map

            // Iterative in-order traversal using an explicit stack.
            std::vector<const std::uint8_t*> stack;
            const std::uint8_t* cur = root;
            std::size_t emitted = 0;
            std::size_t guard = 0;
            constexpr std::size_t kMaxNodes = 100000;   // cycle guard

            while ((cur || !stack.empty()) && emitted < maxEntries) {
                if (++guard > kMaxNodes) break;

                while (cur && !nodeIsNil(cur)) {
                    stack.push_back(cur);
                    std::uint8_t* left = nullptr;
                    if (!mem::safeRead(cur + game::P().nodeLeft, &left, sizeof(left))) { cur = nullptr; break; }
                    cur = left;
                }
                if (stack.empty()) break;

                const std::uint8_t* node = stack.back();
                stack.pop_back();

                std::string key;
                if (readNodeKey(node, key, 4096)) {
                    if (const void* value = resolveNodeValue(node)) {
                        fn(key, value);
                        ++emitted;
                    }
                }

                std::uint8_t* right = nullptr;
                if (!mem::safeRead(node + game::P().nodeRight, &right, sizeof(right))) break;
                cur = right;
            }
            return true;
        }

        // ------------------------------------------------------- conversion
        nbt::TagPtr convertCompound(const void* tag, const ReadLimits& L, int depth,
                                    std::size_t* unconvertible = nullptr) {
            const auto* c = static_cast<const std::uint8_t*>(tag);

            // The map header pointer itself must be readable; a stale object can
            // hold a plausible-looking but unmapped pointer here.
            const std::uint8_t* header = loadPtr(c + game::P().compoundMapHeader);
            if (!header) return nullptr;
            if (!mem::isReadable(header + game::P().mapHeaderRoot, sizeof(void*))) {
                return nullptr;
            }

            auto out = std::make_unique<nbt::CompoundTag>();
            std::size_t skipped = 0;

            if (!walkTree(header, [&](const std::string& key, const void* value) {
                    if (!value) { ++skipped; return; }
                    auto child = convert(value, L, depth + 1);
                    if (child) {
                        out->put(key, std::move(child));
                    } else {
                        // One unconvertible child must NOT discard the whole
                        // compound. Fireworks, books and container items all
                        // carry array tags, and bailing out on the first of
                        // those made every SNBT render fail.
                        ++skipped;
                    }
                }, L.maxElements)) {
                // The tree claimed entries but could not be walked.
                return nullptr;
            }

            if (unconvertible) *unconvertible = skipped;
            return out;
        }

        // Converts a live ListTag.
        //
        // The first/last offsets differ between the two NBT library copies in
        // this binary (offline analysis notes measured +0x28/+0x30, but that
        // came from the DEAD copy). Rather than trust one pair, both known
        // layouts are probed and the one yielding more valid elements wins.
        //
        // Live observation that motivated this: `ench` resolved to a ListTag
        // (id5=9) whose raw bytes were
        //     +0x00 vtable, +0x08 0x...28C0, +0x10 0x...28C8
        // i.e. a first/last pair at +0x08/+0x10 -- the live copy -- while the
        // documented pair produced an empty list and rendered as `ench:[]`
        // even though the sword really had Sharpness 5.
        nbt::TagPtr convertList(const void* tag, const ReadLimits& L, int depth) {
            const auto* l = static_cast<const std::uint8_t*>(tag);

            std::uint32_t elemType = 0;
            if (!loadU32(l + game::P().listElemType, elemType)) elemType = 0;

            const auto kind = nbt::isKnownType(static_cast<std::uint8_t>(elemType))
                                  ? static_cast<nbt::Type>(elemType)
                                  : nbt::Type::End;

            // Candidate (first, last) field offsets, live copy first.
            // Candidate (first, last) field offsets, live copy first. The dead
            // duplicate of the NBT library in the image keeps its vector at
            // +0x28/+0x30, so that pair stays as a fallback.
            struct Layout { std::ptrdiff_t first; std::ptrdiff_t last; };
            const Layout layouts[] = {
                {game::P().listFirst, game::P().listEnd},   // live copy
                {0x28, 0x30},                               // dead copy A
            };

            nbt::TagPtr best;
            std::size_t bestCount = 0;

            for (const auto& lay : layouts) {
                std::uint8_t* first = nullptr;
                std::uint8_t* last = nullptr;
                if (!mem::safeRead(l + lay.first, &first, sizeof(first))) continue;
                if (!mem::safeRead(l + lay.last, &last, sizeof(last))) continue;
                if (!first || !last || last <= first) continue;

                const auto bytes = static_cast<std::size_t>(last - first);
                if (bytes % 8 != 0 || bytes > L.maxElements * 8) continue;

                auto out = std::make_unique<nbt::ListTag>(kind);
                const std::size_t n = std::min(bytes / 8, L.maxElements);

                for (std::size_t i = 0; i < n; ++i) {
                    std::uint8_t* elem = nullptr;
                    if (!mem::safeRead(first + i * 8, &elem, sizeof(elem))) break;
                    if (!elem) continue;

                    // Elements are Tag*; a few builds inline them. Accept both.
                    const void* resolved = elem;
                    if (game::tagIdOf(elem) < 1) {
                        if (game::tagIdOf(first + i * 8) >= 1) resolved = first + i * 8;
                    }
                    auto child = convert(resolved, L, depth + 1);
                    if (child) out->items().push_back(std::move(child));
                }

                // Prefer the layout that actually produced elements.
                if (out->items().size() > bestCount) {
                    bestCount = out->items().size();
                    best = std::move(out);
                } else if (!best && n == 0) {
                    best = std::move(out);   // genuinely empty list
                }
            }

            if (!best) best = std::make_unique<nbt::ListTag>(kind);
            return best;
        }

        // ByteArrayTag / IntArrayTag.
        //
        // Layout measured from live objects: the vtable at +0x00 followed by a
        // std::vector at +0x08 ( _Myfirst, _Mylast, _Myend ), which is the
        // standard MSVC vector. ByteArray stores 1-byte elements, IntArray
        // 4-byte ones.
        template <typename T>
        nbt::TagPtr convertArray(const void* tag, const ReadLimits& L) {
            const auto* a = static_cast<const std::uint8_t*>(tag);

            const std::uint8_t* first = nullptr;
            const std::uint8_t* last = nullptr;
            if (!mem::safeRead(a + 0x08, &first, sizeof(first))) return nullptr;
            if (!mem::safeRead(a + 0x10, &last, sizeof(last))) return nullptr;

            std::vector<T> values;
            if (first && last && last > first) {
                const auto bytes = static_cast<std::size_t>(last - first);
                const std::size_t n = bytes / sizeof(T);
                const std::size_t take = std::min(n, L.maxElements);
                if (take > 0 && mem::isReadable(first, take * sizeof(T))) {
                    values.resize(take);
                    std::memcpy(values.data(), first, take * sizeof(T));
                }
            }
            if constexpr (std::is_same_v<T, std::int8_t>) {
                return std::make_unique<nbt::ByteArrayTag>(std::move(values));
            } else if constexpr (std::is_same_v<T, std::int32_t>) {
                return std::make_unique<nbt::IntArrayTag>(std::move(values));
            } else {
                return std::make_unique<nbt::LongArrayTag>(std::move(values));
            }
        }

        nbt::TagPtr convert(const void* tag, const ReadLimits& L, int depth) {
            if (!tag) return nullptr;
            if (depth > L.maxDepth) return nullptr;

            const auto* t = static_cast<const std::uint8_t*>(tag);
            const int id = tagTypeId(tag);
            const std::uint8_t* payload = t + game::P().tagPayload;

            switch (id) {
            case 1: { std::int8_t v{};  if (!loadI8(payload, v))  return nullptr; return std::make_unique<nbt::ByteTag>(v); }
            case 2: { std::int16_t v{}; if (!loadI16(payload, v)) return nullptr; return std::make_unique<nbt::ShortTag>(v); }
            case 3: { std::int32_t v{}; if (!loadI32(payload, v)) return nullptr; return std::make_unique<nbt::IntTag>(v); }
            case 4: { std::int64_t v{}; if (!loadI64(payload, v)) return nullptr; return std::make_unique<nbt::LongTag>(v); }
            case 5: { float v{};        if (!loadF32(payload, v)) return nullptr; return std::make_unique<nbt::FloatTag>(v); }
            case 6: { double v{};       if (!loadF64(payload, v)) return nullptr; return std::make_unique<nbt::DoubleTag>(v); }
            case 8: {
                std::string s;
                if (!readStdString(payload, s, L.maxString)) return nullptr;
                return std::make_unique<nbt::StringTag>(std::move(s));
            }
            case 9:  return convertList(tag, L, depth);
            case 10: return convertCompound(tag, L, depth);
            case 7:  return convertArray<std::int8_t>(tag, L);    // ByteArrayTag
            case 11: return convertArray<std::int32_t>(tag, L);   // IntArrayTag
            case 12: return convertArray<std::int64_t>(tag, L);   // LongArrayTag
            default:
                return nullptr;
            }
        }

    } // namespace

    // --------------------------------------------------------- public
    int tagTypeId(const void* tag) noexcept {
        return game::tagIdOf(tag);
    }

    bool nodeIsNil(const void* node) noexcept {
        if (!node) return true;
        std::uint8_t color = 0xFF;
        if (!mem::safeRead(static_cast<const std::uint8_t*>(node) + game::P().nodeColor,
                           &color, 1)) {
            return true;
        }
        return color != 0;
    }

    bool readStdString(const void* at, std::string& out, std::size_t maxLen) {
        if (!at) return false;
        const auto* p = static_cast<const std::uint8_t*>(at);

        // MSVC std::string: 16-byte SSO buffer, size at +0x10, capacity at +0x18.
        std::uint64_t len = 0;
        std::uint64_t cap = 0;
        if (!loadU64(p + 0x10, len)) return false;
        if (!loadU64(p + 0x18, cap)) return false;

        if (len == 0 || len > maxLen) return false;
        if (cap < len || cap > maxLen) return false;

        const std::uint8_t* data = p;
        if (cap > 15) {
            const std::uint8_t* heap = loadPtr(p);
            if (!heap) return false;
            data = heap;
        }
        if (!mem::isReadable(data, len)) return false;

        out.assign(reinterpret_cast<const char*>(data), static_cast<std::size_t>(len));
        // Tag keys and string values must be printable.
        for (char ch : out) {
            const auto u = static_cast<unsigned char>(ch);
            if (u < 0x20 || u == 0x7F) return false;
        }
        return true;
    }

    bool readNodeKey(const void* node, std::string& out, std::size_t maxLen) {
        if (!node) return false;
        return readStdString(static_cast<const std::uint8_t*>(node) + game::P().nodeKey,
                             out, maxLen);
    }

    nbt::TagPtr readTag(const void* tag, const ReadLimits& limits) {
        return convert(tag, limits, 0);
    }

    nbt::TagPtr readCompound(const void* compound, const ReadLimits& limits) {
        if (!compound) return nullptr;
        if (tagTypeId(compound) != 10) return nullptr;
        return convertCompound(compound, limits, 0);
    }

    std::optional<std::string> tagToSnbt(const void* tag, const ReadLimits& limits) {
        if (!tag) return std::nullopt;
        auto t = convert(tag, limits, 0);
        if (!t) return std::nullopt;
        return t->toSnbt();
    }

    bool firstEnchantmentOf(const void* tag, int* outId, int* outLvl) {
        if (!tag || !outId || !outLvl) return false;
        // { ench: [ { id: <short>, lvl: <short> }, ... ] }
        const void* ench = nullptr;
        forEachEntryImpl(
            tag,
            [&ench](const std::string& key, const void* value) {
                if (key == "ench") ench = value;
            },
            64);
        if (!ench) return false;
        // ListTag: a vector<Tag*> at [listFirst, listEnd).
        const auto* list = static_cast<const std::uint8_t*>(ench);
        const void* first = loadPtr(list + game::P().listFirst);
        if (!first) return false;
        int id = 0;
        int lvl = 0;
        bool haveId = false;
        bool haveLvl = false;
        forEachEntryImpl(
            first,
            [&](const std::string& key, const void* value) {
                if (!value) return;
                std::int16_t shortValue = 0;
                if (!mem::safeRead(static_cast<const std::uint8_t*>(value) +
                                       game::P().tagPayload,
                                   &shortValue, sizeof(shortValue))) {
                    return;
                }
                if (key == "id") {
                    id = shortValue;
                    haveId = true;
                } else if (key == "lvl") {
                    lvl = shortValue;
                    haveLvl = true;
                }
            },
            64);
        if (!haveId && !haveLvl) return false;
        *outId = id;
        *outLvl = lvl;
        return true;
    }

    void forEachEntryImpl(const void* compound,
                          const std::function<void(const std::string&, const void*)>& fn,
                          std::size_t maxEntries) {
        if (!compound || tagTypeId(compound) != 10) return;
        const auto* c = static_cast<const std::uint8_t*>(compound);
        const std::uint8_t* header = loadPtr(c + game::P().compoundMapHeader);
        if (!header) return;

        walkTree(header, [&](const std::string& key, const void* value) {
            fn(key, static_cast<const void*>(value));
        }, maxEntries);
    }

    std::size_t entryCount(const void* compound) noexcept {
        if (!compound) return 0;
        if (tagTypeId(compound) != 10) return 0;

        const auto* c = static_cast<const std::uint8_t*>(compound);

        // Fast path: CompoundTag is (vtable, std::map) and the map's size sits
        // at +0x10 -- see docs/compound_layout.md. `std::map::_Mysize` is the
        // entry count, so no traversal is needed.
        std::uint64_t size = 0;
        if (mem::safeRead(c + 0x10, &size, sizeof(size)) && size <= 1000000) {
            return static_cast<std::size_t>(size);
        }

        // Fallback for a layout surprise: actually count the tree.
        std::size_t n = 0;
        forEachEntryImpl(compound, [&](const std::string&, const void*) { ++n; }, 1000000);
        return n;
    }

    std::string describeChildren(const void* compound, int maxChildren) {
        std::string out;
        if (!compound) return "(null)";
        if (tagTypeId(compound) != 10) return "(not a compound)";

        const auto* c = static_cast<const std::uint8_t*>(compound);
        const std::uint8_t* header = loadPtr(c + game::P().compoundMapHeader);
        if (!header) return "(unreadable map header)";

        int n = 0;
        walkTree(header, [&](const std::string& key, const void* value) {
            if (n >= maxChildren) return;
            ++n;

            out += std::format("\n  [{}] key='{}' tag={:p}", n, key,
                               static_cast<const void*>(value));
            if (!value) {
                out += "  (unresolved)";
                return;
            }

            // `value` is already the RESOLVED child Tag: walkTree tries the
            // pointer form first and falls back to the inline form at +0x40.
            //
            // The raw bytes and BOTH getId slots are reported so a rejection can
            // be diagnosed from the log alone: `id5` is the live library's slot,
            // `id25` the dead copy's. If neither decodes, the object is not a
            // Tag at all and the value offset is wrong.
            std::uint8_t raw[24]{};
            std::string hex;
            if (mem::safeRead(value, raw, sizeof(raw))) {
                for (std::size_t i = 0; i < sizeof(raw); i += 8) {
                    hex += std::format("{:016X} ", *reinterpret_cast<const std::uint64_t*>(raw + i));
                }
            }

            const int id5  = game::tagIdAtSlot(value, game::P().tagSlotGetId);
            const int id25 = game::tagIdAtSlot(value, game::P().tagSlotGetIdAlt);

            out += std::format(" id5={} id25={} raw[{}]",
                               id5, id25, hex);
        }, 256);

        if (n == 0) out += "  (no children walked)";
        return out;
    }

    std::string describeCompound(const void* compound) {
        if (!compound) return "(null)";
        const int id = tagTypeId(compound);
        std::string out = std::format("tag id={} ", id);
        if (id != 10) return out + "(not a compound)";

        const auto* c = static_cast<const std::uint8_t*>(compound);
        const std::uint8_t* header = loadPtr(c + game::P().compoundMapHeader);
        if (!header) return out + "(unreadable map header at +0x08)";

        std::uint8_t* root = nullptr;
        mem::safeRead(header + game::P().mapHeaderRoot, &root, sizeof(root));

        std::size_t n = 0;
        std::string keys;
        walkTree(header, [&](const std::string& key, const void*) {
            if (n < 12) {
                if (n) keys += ", ";
                keys += key;
            }
            ++n;
        }, 4096);

        out += std::format("entries={} root={:p}", n, static_cast<void*>(root));
        if (!keys.empty()) out += "  keys: " + keys;
        return out;
    }

} // namespace mc::gamenbt
