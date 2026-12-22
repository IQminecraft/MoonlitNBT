#pragma once
//
// Moonlit Client - shared current-value NBT tree rows (NbtKeys /
// BlockNbtKeys), Toolbox-style NBT-editor look (2026-12-21 request):
// a Root row on top, one-letter type badges in a square frame
// (R Root / > Compound / [ List / T String / I Int / B Byte /
// S Short / L Long / F Float / D Double, lowercase b/i/l for the
// arrays), the key and the value each in an underlined field, an
// expand arrow and indent guides per depth level. Clicking a
// scalar value field edits it in place (Enter commits, Esc
// cancels); the "+" at the right of a Compound/List/Root row adds
// a tag (type "key:Type=value", e.g. foo:Int=3, bar:String=hi,
// baz:Compound; in a List just ":Int=3").
//
// Flattens a compound into display rows honouring the caller's
// expanded-path set: Compound/List (and array) values can be
// expanded recursively, everything else is a leaf. Only values that
// are actually present are shown -- no dictionary / template rows.
//
#include "../../nbt/tag.hpp"
#include "../draw/draw.hpp"

#include <algorithm>
#include <cstddef>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <format>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mc::modules::nbttree {

    // Row geometry shared by both panels: indent per depth level,
    // the expand/collapse arrow zone, and the type-badge square.
    inline constexpr float kIndent  = 13.0f;
    inline constexpr float kToggleW = 12.0f;
    inline constexpr float kBadgeW  = 12.0f;
    inline constexpr std::size_t kMaxRows = 4000;
    // Root is expanded unless this sentinel sits in the expanded
    // set (inverted, so a fresh panel / item change starts open;
    // clicking the Root arrow inserts it = collapse).
    inline constexpr const char* kRootPath = "\x1e" "root";

    struct Row {
        std::string key;    // entry key, "[i]" for list/array elements,
                            // "Root", or the whole text for a note row
        std::string type;   // "Root", "Compound", "List", "Int", ...
        std::string badge;  // one-letter type badge ("R", ">", "T", ...)
        std::string value;  // display value (summary when expandable)
        std::string snbt;   // clipboard SNBT, "" = note row, not clickable
        std::string path;   // expanded-set key (unit-separator joined)
        int         depth{0};
        bool        expandable{false};
        bool        expanded{false};
        bool        note{false};
        bool        editable{false};  // scalar value field
        bool        canAdd{false};    // Compound/List/Root: "+" adds a tag
    };

    [[nodiscard]] inline Row noteRow(std::string text) {
        Row row;
        row.key = std::move(text);
        row.note = true;
        return row;
    }

    // Toolbox badge letters: T for String (Text), > for Compound,
    // [ for List; arrays take the lowercase scalar letter.
    [[nodiscard]] inline const char* badgeFor(const std::string& type) {
        if (type == "Root") return "R";
        if (type == "Compound") return ">";
        if (type == "List") return "[";
        if (type == "String") return "T";
        if (type == "Byte") return "B";
        if (type == "Short") return "S";
        if (type == "Int") return "I";
        if (type == "Long") return "L";
        if (type == "Float") return "F";
        if (type == "Double") return "D";
        if (type == "ByteArray") return "b";
        if (type == "IntArray") return "i";
        if (type == "LongArray") return "l";
        return "?";
    }

    [[nodiscard]] inline draw::Color badgeColor(const std::string& type) {
        using draw::Color;
        if (type == "Root") return Color::rgba(0x6FCF97FF);
        if (type == "Compound") return Color::rgba(0xFFB74DFF);
        if (type == "List") return Color::rgba(0xBA68C8FF);
        if (type == "String") return Color::rgba(0xFFD54FFF);
        if (type == "Byte" || type == "ByteArray")
            return Color::rgba(0x4FC3F7FF);
        if (type == "Short") return Color::rgba(0x4DD0E1FF);
        if (type == "Int" || type == "IntArray")
            return Color::rgba(0x64B5F6FF);
        if (type == "Long" || type == "LongArray")
            return Color::rgba(0x7986CBFF);
        if (type == "Float") return Color::rgba(0x81C784FF);
        if (type == "Double") return Color::rgba(0xAED581FF);
        return Color::rgba(0x98A2B4FF);
    }

    // Right edge of the expand/collapse click zone (arrow + badge)
    // for a row whose list starts at listX. Clicks right of this
    // copy the row's SNBT instead.
    [[nodiscard]] inline float toggleRight(float listX, const Row& row) {
        return listX + 4.0f + static_cast<float>(row.depth) * kIndent +
               kToggleW + kBadgeW + 4.0f;
    }

    namespace detail {
        [[nodiscard]] inline std::string truncate(std::string s,
                                                  std::size_t maxChars) {
            if (s.size() > maxChars) {
                s.resize(maxChars);
                s += "...";
            }
            return s;
        }

        // Plain field value, Toolbox-input style: no SNBT quotes or
        // b/s/l/f/d suffixes (the badge already says the type).
        [[nodiscard]] inline std::string plainValue(const nbt::Tag* tag,
                                                    const std::string& snbt) {
            if (const auto* t = tag->as<nbt::StringTag>())
                return truncate(t->value, 160);
            if (const auto* t = tag->as<nbt::ByteTag>())
                return std::to_string(static_cast<int>(t->value));
            if (const auto* t = tag->as<nbt::ShortTag>())
                return std::to_string(t->value);
            if (const auto* t = tag->as<nbt::IntTag>())
                return std::to_string(t->value);
            if (const auto* t = tag->as<nbt::LongTag>())
                return std::to_string(t->value);
            std::string v = truncate(snbt, 160);
            if (!v.empty() && (v.back() == 'f' || v.back() == 'd'))
                v.pop_back();
            return v;
        }

        inline void append(std::vector<Row>& out, const std::string& label,
                           const nbt::Tag* tag, int depth,
                           const std::string& path, bool copyAsKey,
                           const std::unordered_set<std::string>& expanded) {
            if (!tag || out.size() >= kMaxRows || depth > 64) return;
            Row row;
            row.key = label;
            row.type = std::string(nbt::typeName(tag->type()));
            // typeName() returns "TAG_Byte" etc.; badgeFor/badgeColor
            // key on the bare name (this mismatch made every badge "?").
            if (row.type.starts_with("TAG_")) row.type.erase(0, 4);
            row.badge = badgeFor(row.type);
            row.path = path;
            row.depth = depth;
            const std::string snbt = tag->toSnbt();
            row.snbt = copyAsKey ? "{" + label + ":" + snbt + "}" : snbt;

            std::size_t childCount = 0;
            if (const auto* c = tag->as<nbt::CompoundTag>()) {
                childCount = c->size();
                row.value = childCount ? std::format("{{}} {} items", childCount)
                                       : "{} (empty)";
            } else if (const auto* l = tag->as<nbt::ListTag>()) {
                childCount = l->size();
                row.value = childCount ? std::format("[] {} items", childCount)
                                       : "[] (empty)";
            } else if (const auto* a = tag->as<nbt::ByteArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[B;] {} items", childCount)
                                : "[B;] (empty)";
            } else if (const auto* a = tag->as<nbt::IntArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[I;] {} items", childCount)
                                : "[I;] (empty)";
            } else if (const auto* a = tag->as<nbt::LongArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[L;] {} items", childCount)
                                : "[L;] (empty)";
            } else {
                row.value = plainValue(tag, snbt);
            }
            row.canAdd = tag->isCompound() || tag->isList();
            row.editable = !tag->isCompound() && !tag->isList() &&
                           !tag->isArray();
            // Empty containers expand too, so their "+" is reachable
            // and a just-added first tag is visible.
            row.expandable = tag->isCompound() || tag->isList() ||
                             (childCount > 0 && tag->isArray());
            row.expanded = row.expandable && expanded.contains(path);
            const bool descend = row.expanded;
            out.push_back(std::move(row));
            if (!descend) return;

            const auto childPath = [&](const std::string& seg) {
                return path + '\x1f' + seg;
            };
            if (const auto* c = tag->as<nbt::CompoundTag>()) {
                for (const auto& [k, v] : c->entries()) {
                    append(out, k, v.get(), depth + 1, childPath(k), true,
                           expanded);
                }
            } else if (const auto* l = tag->as<nbt::ListTag>()) {
                for (std::size_t i = 0; i < l->size(); ++i) {
                    append(out, std::format("[{}]", i), l->at(i), depth + 1,
                           childPath(std::to_string(i)), false, expanded);
                }
            } else if (const auto* a = tag->as<nbt::ByteArrayTag>()) {
                for (std::size_t i = 0; i < a->value.size(); ++i) {
                    const nbt::ByteTag elem(a->value[i]);
                    append(out, std::format("[{}]", i), &elem, depth + 1,
                           childPath(std::to_string(i)), false, expanded);
                }
            } else if (const auto* a = tag->as<nbt::IntArrayTag>()) {
                for (std::size_t i = 0; i < a->value.size(); ++i) {
                    const nbt::IntTag elem(a->value[i]);
                    append(out, std::format("[{}]", i), &elem, depth + 1,
                           childPath(std::to_string(i)), false, expanded);
                }
            } else if (const auto* a = tag->as<nbt::LongArrayTag>()) {
                for (std::size_t i = 0; i < a->value.size(); ++i) {
                    const nbt::LongTag elem(a->value[i]);
                    append(out, std::format("[{}]", i), &elem, depth + 1,
                           childPath(std::to_string(i)), false, expanded);
                }
            }
        }
    } // namespace detail

    // Root row (depth 0, expanded by default) plus, while it is
    // expanded, the root compound's entries at depth 1.
    [[nodiscard]] inline std::vector<Row>
    flatten(const nbt::Tag* root,
            const std::unordered_set<std::string>& expanded) {
        std::vector<Row> out;
        const auto* compound =
            root ? root->as<nbt::CompoundTag>() : nullptr;
        if (!compound) return out;
        Row rootRow;
        rootRow.key = "Root";
        rootRow.type = "Root";
        rootRow.badge = badgeFor(rootRow.type);
        rootRow.value = compound->empty()
                            ? "{} (empty)"
                            : std::format("{{}} {} items", compound->size());
        rootRow.snbt = root->toSnbt();
        rootRow.path = kRootPath;
        rootRow.depth = 0;
        rootRow.expandable = true;
        rootRow.canAdd = true;
        rootRow.expanded =
            rootRow.expandable && !expanded.contains(kRootPath);
        const bool descend = rootRow.expanded;
        out.push_back(std::move(rootRow));
        if (descend) {
            for (const auto& [k, v] : compound->entries()) {
                detail::append(out, k, v.get(), 1, k, true, expanded);
            }
        }
        if (out.size() >= kMaxRows) {
            out.push_back(noteRow("... (truncated)"));
        }
        return out;
    }


    // ------------------------------------------------------------ editing
    // Path segments of a row (Root = {}). Compound children are keyed
    // by name, List/array elements by decimal index.
    [[nodiscard]] inline std::vector<std::string>
    segments(const Row& row) {
        std::vector<std::string> out;
        if (row.path == kRootPath || row.path.empty()) return out;
        std::size_t start = 0;
        while (start <= row.path.size()) {
            const std::size_t sep = row.path.find('\x1f', start);
            out.push_back(row.path.substr(
                start, sep == std::string::npos ? sep : sep - start));
            if (sep == std::string::npos) break;
            start = sep + 1;
        }
        return out;
    }

    [[nodiscard]] inline nbt::Tag*
    findTag(nbt::Tag* root, const std::vector<std::string>& segs) {
        nbt::Tag* cur = root;
        for (const std::string& seg : segs) {
            if (!cur) return nullptr;
            if (auto* c = cur->as<nbt::CompoundTag>()) {
                cur = c->get(seg);
            } else if (auto* l = cur->as<nbt::ListTag>()) {
                std::size_t i = 0;
                const auto r = std::from_chars(seg.data(),
                                               seg.data() + seg.size(), i);
                if (r.ec != std::errc{} || i >= l->size()) return nullptr;
                cur = l->at(i);
            } else {
                return nullptr;
            }
        }
        return cur;
    }

    // Spec text is typed by hand on a JIS keyboard, where ':' and
    // '_' were the two characters that silently went missing
    // (2026-12-22): accept the near-misses instead of rejecting
    // every add -- ';' for the colon separator, lowercase / alias /
    // TAG_-prefixed type names, surrounding spaces, SNBT numeric
    // suffixes (100b, 1.0f), and a bare "key=value" (type inferred).
    [[nodiscard]] inline std::string trimSpec(const std::string& t) {
        std::size_t b = 0, e = t.size();
        while (b < e && std::isspace(static_cast<unsigned char>(t[b])))
            ++b;
        while (e > b &&
               std::isspace(static_cast<unsigned char>(t[e - 1])))
            --e;
        return t.substr(b, e - b);
    }

    [[nodiscard]] inline std::string canonType(std::string type) {
        type = trimSpec(type);
        for (char& c : type)
            c = static_cast<char>(
                std::tolower(static_cast<unsigned char>(c)));
        if (type.rfind("tag_", 0) == 0) type = type.substr(4);
        if (type == "byte" || type == "b") return "Byte";
        if (type == "short" || type == "s") return "Short";
        if (type == "int" || type == "i" || type == "integer")
            return "Int";
        if (type == "long" || type == "l") return "Long";
        if (type == "float" || type == "f") return "Float";
        if (type == "double" || type == "d") return "Double";
        if (type == "string" || type == "str" || type == "t")
            return "String";
        if (type == "compound" || type == "comp") return "Compound";
        if (type == "list") return "List";
        return type;
    }

    // Parse a scalar field by type name ("Byte".."String", any
    // case / alias). Numbers are range-checked; String is taken
    // verbatim (only surrounding spaces are trimmed by callers
    // that split a spec, never here).
    [[nodiscard]] inline nbt::TagPtr parseScalar(const std::string& typeIn,
                                                 const std::string& textIn) {
        const std::string type = canonType(typeIn);
        std::string text = trimSpec(textIn);
        if (type == "String")
            return std::make_unique<nbt::StringTag>(textIn);
        if (text.empty()) return nullptr;
        // SNBT suffix: 100b / 3s / 5l / 1.0f / 2.0d.
        if (text.size() > 1) {
            const char last = static_cast<char>(
                std::tolower(static_cast<unsigned char>(text.back())));
            const bool suffix =
                (type == "Byte" && last == 'b') ||
                (type == "Short" && last == 's') ||
                (type == "Long" && last == 'l') ||
                (type == "Float" && last == 'f') ||
                (type == "Double" && last == 'd');
            if (suffix) text.pop_back();
        }
        auto num = [&](auto& out) {
            const char* b = text.data();
            const char* e = b + text.size();
            const auto r = std::from_chars(b, e, out);
            return r.ec == std::errc{} && r.ptr == e;
        };
        if (type == "Byte") {
            int v = 0;
            if (!num(v) || v < -128 || v > 127) return nullptr;
            return std::make_unique<nbt::ByteTag>(static_cast<std::int8_t>(v));
        }
        if (type == "Short") {
            int v = 0;
            if (!num(v) || v < -32768 || v > 32767) return nullptr;
            return std::make_unique<nbt::ShortTag>(
                static_cast<std::int16_t>(v));
        }
        if (type == "Int") {
            std::int32_t v = 0;
            if (!num(v)) return nullptr;
            return std::make_unique<nbt::IntTag>(v);
        }
        if (type == "Long") {
            std::int64_t v = 0;
            if (!num(v)) return nullptr;
            return std::make_unique<nbt::LongTag>(v);
        }
        if (type == "Float" || type == "Double") {
            char* end = nullptr;
            const double v = std::strtod(text.c_str(), &end);
            if (!end || *end != '\0' || !std::isfinite(v)) return nullptr;
            if (type == "Float")
                return std::make_unique<nbt::FloatTag>(
                    static_cast<float>(v));
            return std::make_unique<nbt::DoubleTag>(v);
        }
        return nullptr;
    }

    // Replace the scalar at `segs` with parseScalar(type, text).
    inline bool setScalar(nbt::Tag* root,
                          const std::vector<std::string>& segs,
                          const std::string& type,
                          const std::string& text, std::string* err) {
        nbt::TagPtr value = parseScalar(type, text);
        if (!value) {
            if (err) *err = "bad " + type + " value: " + text;
            return false;
        }
        if (segs.empty()) {
            if (err) *err = "cannot edit Root";
            return false;
        }
        std::vector<std::string> parentSegs(segs.begin(), segs.end() - 1);
        nbt::Tag* parent = findTag(root, parentSegs);
        if (auto* c = parent ? parent->as<nbt::CompoundTag>() : nullptr) {
            c->put(segs.back(), std::move(value));
            return true;
        }
        if (auto* l = parent ? parent->as<nbt::ListTag>() : nullptr) {
            std::size_t i = 0;
            const std::string& seg = segs.back();
            const auto r =
                std::from_chars(seg.data(), seg.data() + seg.size(), i);
            if (r.ec != std::errc{} || i >= l->size()) {
                if (err) *err = "list index out of range";
                return false;
            }
            if (l->elementType() != nbt::Type::End &&
                value->type() != l->elementType()) {
                if (err) *err = "list element type mismatch";
                return false;
            }
            l->items()[i] = std::move(value);
            return true;
        }
        if (err) *err = "parent is not Compound/List";
        return false;
    }

    // Add a tag under the Compound/List at `parentSegs` from a spec
    // "key:Type=value" (Compound/List take no "=value"; in a List the
    // key is ignored, ":Int=3"). Types: Byte Short Int Long Float
    // Double String Compound List (any case). Forgiving forms:
    // "key;Type=value" (';' is what the JIS colon key produced
    // before the layout fix), "key=value" (Int/Double/String
    // inferred), spaces around the separators.
    inline bool addFromSpec(nbt::Tag* root,
                            const std::vector<std::string>& parentSegs,
                            const std::string& specIn, std::string* err) {
        std::string spec = trimSpec(specIn);
        // Full-width colon from an IME left on.
        if (const std::size_t fw = spec.find("\xEF\xBC\x9A");
            fw != std::string::npos)
            spec.replace(fw, 3, ":");
        std::size_t colon = spec.find(':');
        if (colon == std::string::npos) colon = spec.find(';');
        std::string key;
        std::string rest;
        std::string valueText;
        bool hasValue = false;
        if (colon == std::string::npos) {
            const std::size_t eq = spec.find('=');
            if (eq == std::string::npos) {
                if (err)
                    *err = "use key:Type=value (e.g. foo:Int=3), got: " +
                           spec;
                return false;
            }
            key = trimSpec(spec.substr(0, eq));
            valueText = spec.substr(eq + 1);
            hasValue = true;
            // Infer: integer -> Int, decimal -> Double, else String.
            rest = "String";
            if (parseScalar("Int", valueText)) rest = "Int";
            else if (parseScalar("Double", valueText)) rest = "Double";
        } else {
            key = trimSpec(spec.substr(0, colon));
            rest = spec.substr(colon + 1);
            if (const std::size_t eq = rest.find('=');
                eq != std::string::npos) {
                valueText = rest.substr(eq + 1);
                rest = rest.substr(0, eq);
                hasValue = true;
            }
            rest = canonType(rest);
        }
        nbt::TagPtr value;
        if (rest == "Compound") {
            value = std::make_unique<nbt::CompoundTag>();
        } else if (rest == "List") {
            value = std::make_unique<nbt::ListTag>();
        } else {
            value = parseScalar(rest, hasValue ? valueText : "0");
            if (!value) {
                if (err) *err = "bad type/value: " + spec;
                return false;
            }
        }
        nbt::Tag* parent = findTag(root, parentSegs);
        if (auto* c = parent ? parent->as<nbt::CompoundTag>() : nullptr) {
            if (key.empty()) {
                if (err) *err = "key is empty";
                return false;
            }
            c->put(key, std::move(value));
            return true;
        }
        if (auto* l = parent ? parent->as<nbt::ListTag>() : nullptr) {
            if (!l->add(std::move(value))) {
                if (err) *err = "list element type mismatch";
                return false;
            }
            return true;
        }
        if (err) *err = "parent is not Compound/List";
        return false;
    }

    // Value-field and "+" geometry for click handling; mirrors
    // drawRow's layout.
    struct RowGeom {
        draw::Rect value;
        draw::Rect plus;
        bool       hasValue{false};
    };
    [[nodiscard]] inline RowGeom rowGeom(const Row& row,
                                         const draw::Rect& rect,
                                         float textSize) {
        RowGeom g;
        const float indentX =
            rect.x + 4.0f + static_cast<float>(row.depth) * kIndent;
        const float badgeX = indentX + kToggleW + 2.0f;
        const float keyX = badgeX + kBadgeW + 5.0f;
        const float avail = rect.right() - 6.0f - keyX;
        g.plus = draw::Rect{rect.right() - 20.0f, rect.y, 16.0f, rect.h};
        if (avail < 40.0f) return g;
        const float keyW = std::clamp(
            draw::measureText(row.key, textSize) + 8.0f, 34.0f,
            std::max(34.0f, avail * 0.55f));
        const float valueX = keyX + keyW + 8.0f;
        const float valueW = rect.right() - 26.0f - valueX;
        if (valueW > 12.0f) {
            g.value = draw::Rect{valueX, rect.y, valueW, rect.h};
            g.hasValue = true;
        }
        return g;
    }

    // One Toolbox-style row inside `rect` (the full list width).
    // `hover` is the caller's mouse test; the row background itself
    // is the caller's fill. Key field width follows the measured
    // key text (cached measure), clamped so the value field keeps
    // at least ~40% of the row.
    inline void drawRow(const Row& row, const draw::Rect& rect, bool hover,
                        float textSize,
                        const std::string* editText = nullptr) {
        using namespace draw;
        constexpr Color kText   = Color::rgba(0xE8ECF4FF);
        constexpr Color kDim    = Color::rgba(0x98A2B4FF);
        constexpr Color kAccent = Color::rgba(0x6FCF97FF);
        constexpr Color kHover  = Color::rgba(0x26313EF0);
        constexpr Color kGuide  = Color::rgba(0x3E5C4866);
        constexpr Color kLine   = Color::rgba(0x4A5A6AFF);

        if (hover && (!row.snbt.empty() || row.expandable))
            fillRoundedRect(rect, kHover, 5.0f);

        const float indentX =
            rect.x + 4.0f + static_cast<float>(row.depth) * kIndent;
        // Indent guides: one faint vertical per ancestor level,
        // under that level's arrow centre. Each row draws only its
        // own segment, so a guide stops at its subtree's last row.
        for (int d = 1; d <= row.depth && d <= 8; ++d) {
            const float gx = rect.x + 4.0f +
                             static_cast<float>(d - 1) * kIndent +
                             kToggleW * 0.5f;
            fillRect(Rect{gx, rect.y, 1.0f, rect.h}, kGuide);
        }
        if (row.expandable) {
            text(Rect{indentX, rect.y, kToggleW, rect.h},
                 row.expanded ? "v" : ">", kAccent, textSize,
                 Align::Center, false);
        }
        const float badgeX = indentX + kToggleW + 2.0f;
        if (row.note) {
            text(Rect{badgeX, rect.y, rect.right() - badgeX - 4.0f, rect.h},
                 row.key, kDim, textSize, Align::Left, false);
            return;
        }
        // Type badge: square frame + one letter, type-coloured.
        const float badgeY = rect.y + (rect.h - kBadgeW) * 0.5f - 1.0f;
        const Rect badge{badgeX, badgeY, kBadgeW, kBadgeW};
        const Color bc = badgeColor(row.type);
        fillRect(badge, bc.withAlpha(0.16f));
        strokeRect(badge, bc.withAlpha(0.85f), 1.0f);
        text(badge, row.badge, bc, textSize - 1.0f, Align::Center, false);

        // Key field (underlined) + value field (underlined, fills
        // the rest of the row), Toolbox input look, display only.
        const float keyX = badge.right() + 5.0f;
        const float avail = rect.right() - 6.0f - keyX;
        if (avail < 40.0f) return;
        const float keyW = std::clamp(measureText(row.key, textSize) + 8.0f,
                                      34.0f, std::max(34.0f, avail * 0.55f));
        const float valueX = keyX + keyW + 8.0f;
        const float valueW = rect.right() - 26.0f - valueX;
        const float lineY = rect.bottom() - 2.5f;
        const Color line = hover ? kAccent : kLine;
        fillRect(Rect{keyX, lineY, keyW, 1.0f}, line);
        if (valueW > 12.0f) fillRect(Rect{valueX, lineY, valueW, 1.0f}, line);
        const Rect keyRect{keyX + 2.0f, rect.y - 1.0f, keyW - 2.0f, rect.h};
        text(keyRect, row.key, row.type == "Root" ? kAccent : kText,
             textSize, Align::Left, false);
        if (valueW > 12.0f) {
            const bool editing = editText != nullptr;
            if (editing)
                fillRect(Rect{valueX, rect.y + 1.0f, valueW, rect.h - 3.0f},
                         Color::rgba(0x2B4A3AFF));
            text(Rect{valueX + 2.0f, rect.y - 1.0f, valueW - 2.0f, rect.h},
                 editing ? *editText + "_" : row.value,
                 editing ? kAccent
                         : (row.expandable ? kDim : kText),
                 textSize, Align::Left, false);
        }
        if (row.canAdd) {
            text(Rect{rect.right() - 20.0f, rect.y, 16.0f, rect.h}, "+",
                 hover ? kAccent : kDim, textSize + 2.0f, Align::Center,
                 false);
        }
    }

} // namespace mc::modules::nbttree

