#pragma once
//
// Moonlit Client - shared current-value NBT tree rows (NbtKeys /
// BlockNbtKeys). Flattens a compound into display rows honouring the
// caller's expanded-path set: Compound/List (and array) values can be
// expanded recursively, everything else is a leaf. Only values that
// are actually present are shown -- no dictionary / template rows.
//
#include "../../nbt/tag.hpp"

#include <cstddef>
#include <format>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace mc::modules::nbttree {

    // Row geometry shared by both panels: indent per depth level and
    // the width of the expand/collapse click zone at the row's left.
    inline constexpr float kIndent  = 14.0f;
    inline constexpr float kToggleW = 16.0f;
    inline constexpr std::size_t kMaxRows = 4000;

    struct Row {
        std::string key;    // entry key, "[i]" for list/array elements,
                            // or the whole text for a note row
        std::string type;   // "Compound", "List", "Int", ...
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

    namespace detail {
        [[nodiscard]] inline std::string truncate(std::string s,
                                                  std::size_t maxChars) {
            if (s.size() > maxChars) {
                s.resize(maxChars);
                s += "...";
            }
            return s;
        }

        inline void append(std::vector<Row>& out, const std::string& label,
                           const nbt::Tag* tag, int depth,
                           const std::string& path, bool copyAsKey,
                           const std::unordered_set<std::string>& expanded) {
            if (!tag || out.size() >= kMaxRows || depth > 64) return;
            Row row;
            row.key = label;
            row.type = std::string(nbt::typeName(tag->type()));
            row.path = path;
            row.depth = depth;
            const std::string snbt = tag->toSnbt();
            row.snbt = copyAsKey ? "{" + label + ":" + snbt + "}" : snbt;

            std::size_t childCount = 0;
            if (const auto* c = tag->as<nbt::CompoundTag>()) {
                childCount = c->size();
                row.value = childCount ? std::format("{{...}} {}件", childCount)
                                       : "{} (空)";
            } else if (const auto* l = tag->as<nbt::ListTag>()) {
                childCount = l->size();
                row.value = childCount ? std::format("[...] {}件", childCount)
                                       : "[] (空)";
            } else if (const auto* a = tag->as<nbt::ByteArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[B;...] {}件", childCount)
                                : truncate(snbt, 160);
            } else if (const auto* a = tag->as<nbt::IntArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[I;...] {}件", childCount)
                                : truncate(snbt, 160);
            } else if (const auto* a = tag->as<nbt::LongArrayTag>()) {
                childCount = a->value.size();
                row.value = childCount
                                ? std::format("[L;...] {}件", childCount)
                                : truncate(snbt, 160);
            } else {
                row.value = truncate(snbt, 160);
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

    // Top-level rows are the root compound's entries (depth 0).
    [[nodiscard]] inline std::vector<Row>
    flatten(const nbt::Tag* root,
            const std::unordered_set<std::string>& expanded) {
        std::vector<Row> out;
        const auto* compound =
            root ? root->as<nbt::CompoundTag>() : nullptr;
        if (!compound) return out;
        for (const auto& [k, v] : compound->entries()) {
            detail::append(out, k, v.get(), 0, k, true, expanded);
        }
        if (out.size() >= kMaxRows) {
            out.push_back(noteRow("... (行数が多いため省略)"));
        }
        return out;
    }

} // namespace mc::modules::nbttree
