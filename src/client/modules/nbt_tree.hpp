#pragma once
//
// Moonlit Client - shared current-value NBT tree rows (NbtKeys /
// BlockNbtKeys), Toolbox-style NBT-editor look (2026-12-21 request):
// a Root row on top, one-letter type badges in a square frame
// (R Root / > Compound / [ List / T String / I Int / B Byte /
// S Short / L Long / F Float / D Double, lowercase b/i/l for the
// arrays), the key and the value each in an underlined field, an
// expand arrow and indent guides per depth level. Display only --
// the underlined fields look like Toolbox's inputs but value
// editing is NOT implemented yet (row click still copies SNBT).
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
            row.badge = badgeFor(row.type);
            row.path = path;
            row.depth = depth;
            const std::string snbt = tag->toSnbt();
            row.snbt = copyAsKey ? "{" + label + ":" + snbt + "}" : snbt;

            std::size_t childCount = 0;
            if (const auto* c = tag->as<nbt::CompoundTag>()) {
                childCount = c->size();
                row.value = childCount ? std::format("{{}} {}件", childCount)
                                       : "{} (空)";
            } else if (const auto* l = tag->as<nbt::ListTag>()) {
                childCount = l->size();
                row.value = childCount ? std::format("[] {}件", childCount)
                                       : "[] (空)";
            } else if (const auto* a = tag->as<nbt::ByteArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[B;] {}件", childCount)
                                : "[B;] (空)";
            } else if (const auto* a = tag->as<nbt::IntArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[I;] {}件", childCount)
                                : "[I;] (空)";
            } else if (const auto* a = tag->as<nbt::LongArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[L;] {}件", childCount)
                                : "[L;] (空)";
            } else {
                row.value = plainValue(tag, snbt);
            }
            row.expandable = childCount > 0 &&
                             (tag->isCompound() || tag->isList() ||
                              tag->isArray());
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
                            ? "{} (空)"
                            : std::format("{{}} {}件", compound->size());
        rootRow.snbt = root->toSnbt();
        rootRow.path = kRootPath;
        rootRow.depth = 0;
        rootRow.expandable = !compound->empty();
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
            out.push_back(noteRow("... (行数が多いため省略)"));
        }
        return out;
    }

    // One Toolbox-style row inside `rect` (the full list width).
    // `hover` is the caller's mouse test; the row background itself
    // is the caller's fill. Key field width follows the measured
    // key text (cached measure), clamped so the value field keeps
    // at least ~40% of the row.
    inline void drawRow(const Row& row, const draw::Rect& rect, bool hover,
                        float textSize) {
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
        const float valueW = rect.right() - 6.0f - valueX;
        const float lineY = rect.bottom() - 2.5f;
        const Color line = hover ? kAccent : kLine;
        fillRect(Rect{keyX, lineY, keyW, 1.0f}, line);
        if (valueW > 12.0f) fillRect(Rect{valueX, lineY, valueW, 1.0f}, line);
        const Rect keyRect{keyX + 2.0f, rect.y - 1.0f, keyW - 2.0f, rect.h};
        text(keyRect, row.key, row.type == "Root" ? kAccent : kText,
             textSize, Align::Left, false);
        if (valueW > 12.0f) {
            text(Rect{valueX + 2.0f, rect.y - 1.0f, valueW - 2.0f, rect.h},
                 row.value, row.expandable ? kDim : kText, textSize,
                 Align::Left, false);
        }
    }

} // namespace mc::modules::nbttree
