//
// Moonlit Client - NbtKeys UI (held item: current NBT only)
//
#include "nbtkeys_module.hpp"

#include "../../core/log.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"
#include "../gamenbt.hpp"
#include "../item_finder.hpp"
#include "../player.hpp"
#include "../transfer.hpp"
#include "clickgui.hpp"
#include "ui_common.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "blocknbtkeys_module.hpp"
#include "itemlist_module.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <format>
#include <utility>

namespace mc::modules {
    namespace {
        constexpr float kTextSize  = 9.0f;
        constexpr float kTitleSize = 10.0f;
        constexpr float kTitleH    = 18.0f;
        constexpr float kHeaderH   = 48.0f;  // held id + NBT/ENCHANT tabs + hint
        constexpr float kRowH      = 19.0f;  // Toolbox-style badge + underlined fields
        constexpr float kPad       = 4.0f;
        constexpr float kSbW       = 6.0f;
        constexpr float kFooterH   = 15.0f;
        constexpr float kCloseW    = 18.0f;
        // Reading the live tag is expensive: current values are
        // re-read at most this often, and only on identity change.
        constexpr std::uint64_t kRefreshThrottleMs = 350;
        // nameOf() revalidation cadence for an unchanged stack pointer
        // (the game can refill the same stack object in place).
        constexpr std::uint64_t kIdCheckMs = 500;

        constexpr draw::Color kPanel  = draw::Color::rgba(0x101418FF);
        constexpr draw::Color kTitle  = draw::Color::rgba(0x1D2B22FF);
        constexpr draw::Color kBorder = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kRow    = draw::Color::rgba(0x1A2028FF);
        constexpr draw::Color kHover  = draw::Color::rgba(0x26313EFF);
        constexpr draw::Color kText   = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kDim    = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent = draw::Color::rgba(0x6FCF97FF);
        constexpr draw::Color kWarn   = draw::Color::rgba(0xFFB74DFF);

        NbtKeys* g_instance = nullptr;

        struct Layout {
            draw::Rect panel;
            draw::Rect title;
            draw::Rect close;
            draw::Rect header;
            draw::Rect list;
            draw::Rect footer;
            int        rows{1};
            bool       usable{false};
        };

        [[nodiscard]] Layout computeLayout(const draw::Size& vs) {
            Layout L;
            if (vs.w <= 1.0f || vs.h <= 1.0f) return L;
            L.usable = true;

            float w = std::min(vs.w * 0.74f, 620.0f);
            w = std::max(w, 260.0f);
            w = std::min(w, std::max(200.0f, vs.w - 8.0f));
            float h = std::min(vs.h * 0.86f, 430.0f);
            h = std::max(h, 180.0f);
            h = std::min(h, std::max(140.0f, vs.h - 12.0f));

            const float x = std::max(0.0f, (vs.w - w) * 0.5f);
            const float y = std::max(0.0f, (vs.h - h) * 0.5f);

            L.panel  = draw::Rect{x, y, w, h};
            L.title  = draw::Rect{x, y, w, kTitleH};
            L.close  = draw::Rect{x + w - kCloseW, y, kCloseW, kTitleH};
            L.header = draw::Rect{x + kPad, y + kTitleH + 2.0f,
                                  w - 2.0f * kPad, kHeaderH};
            const float listTop = L.header.bottom() + 3.0f;
            const float listBottom = y + h - kFooterH;
            const float listH = std::max(kRowH, listBottom - listTop);
            L.list = draw::Rect{x + kPad, listTop, w - 2.0f * kPad - kSbW, listH};
            L.rows = std::max(1, static_cast<int>(listH / kRowH));
            L.footer = draw::Rect{x + kPad, y + h - kFooterH + 1.0f,
                                  w - 2.0f * kPad, kFooterH - 2.0f};
            return L;
        }

        // "minecraft:diamond_sword" -> "diamond_sword"
        [[nodiscard]] std::string bareId(const std::string& id) {
            const std::size_t colon = id.rfind(':');
            return colon == std::string::npos ? id : id.substr(colon + 1);
        }

        [[nodiscard]] std::string truncate(std::string s, std::size_t maxChars) {
            if (s.size() > maxChars) {
                s.resize(maxChars);
                s += "...";
            }
            return s;
        }

    } // namespace

    NbtKeys::NbtKeys()
        : IModule("NbtKeys", Category::Visual,
                  "手持ちアイテムの現在NBTだけを表示します（辞書・雛形なし）。"
                  "Root/型バッジ付きツリー表示。矢印で展開、値クリックで書き換え、+でタグ追加（手持ち＋権威側へ反映）。上部ENCHANTタブ（Eキー）でエンチャント編集。") {
        // Same dispatcher gate as ItemList / EntityList: the request slot
        // is consumed in onRenderPost, which must run even while the
        // feature is off.
        setDispatchWhenDisabled(true);
        setRequiresWorld(true);
        // Button, not a toggle: no ON/OFF row, `enabled` is not persisted
        // (the window itself always starts closed).
        setPressToOpen(true);
        // Authoritative write-back needs the ServerPlayer capture:
        // immediate when injected before world entry (ctor), otherwise
        // captured on the first block placement / entity attack /
        // interact (no heap scan since v1.1.0).
        setPreWorldBadge("*INJECT BEFORE WORLD OR ACT ONCE");
        g_instance = this;
    }

    NbtKeys* NbtKeys::instance() { return g_instance; }

    // ------------------------------------------------------------- requests
    void NbtKeys::requestOpen() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Open;
    }

    void NbtKeys::requestClose() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Close;
    }

    void NbtKeys::requestToggle() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Toggle;
    }

    void NbtKeys::applyRequest() {
        Request req;
        {
            std::scoped_lock lock(requestMutex_);
            req = pending_;
            pending_ = Request{};
        }
        switch (req.kind) {
            case Request::Kind::None: break;
            case Request::Kind::Open:
                if (!enabled()) {
                    log::warn("NbtKeys: 機能が無効のため UI を開けません");
                    break;
                }
                openNow();
                break;
            case Request::Kind::Close: closeNow(); break;
            case Request::Kind::Toggle:
                if (open_) {
                    closeNow();
                } else if (!enabled()) {
                    log::warn("NbtKeys: 機能が無効のため UI を開けません");
                } else {
                    openNow();
                }
                break;
        }
    }

    void NbtKeys::onEnable() {
        log::info("NbtKeys: 機能を有効化 (ウィンドウは閉じたまま)");
    }

    void NbtKeys::onDisable() {
        if (open_) closeNow();
    }

    void NbtKeys::openNow() {
        draggingScrollbar_ = false;
        scroll_ = 0;
        cacheValid_ = false;  // force a fresh read of the held item
        // Mutually exclusive with the ClickGui / Items / Entities windows.
        if (auto* gui = ClickGui::instance(); gui && gui->isOpen()) {
            gui->setEnabled(false);
        }
        if (auto* items = ItemList::instance(); items && items->isOpen()) {
            items->requestClose();
        }
        if (auto* entities = EntityList::instance();
            entities && entities->isOpen()) {
            entities->requestClose();
        }
        if (auto* editor = HudEditor::instance(); editor && editor->isOpen()) {
            editor->setEnabled(false);
        }
        if (auto* block = BlockNbtKeys::instance(); block && block->isOpen()) {
            block->requestClose();
        }
        open_ = true;
        log::info("NbtKeys: UI を開きます");
    }

    void NbtKeys::closeNow() {
        if (!open_) return;
        open_ = false;
        enchantMode_ = false;
        editing_ = false;
        draggingScrollbar_ = false;
        log::info("NbtKeys: UI を閉じました");
    }

    // ------------------------------------------------------------- geometry
    int NbtKeys::visibleRows() const {
        return computeLayout(draw::virtualScreen()).rows;
    }

    int NbtKeys::maxScroll() const {
        const int total = enchantMode_ ? 42
                                       : static_cast<int>(rows_.size());
        return std::max(0, total - visibleRows());
    }

    int NbtKeys::indexAt(float mx, float my) const {
        const auto L = computeLayout(draw::virtualScreen());
        if (!L.list.contains(mx, my)) return -1;
        const int r = static_cast<int>((my - L.list.y) / kRowH);
        if (r < 0 || r >= L.rows) return -1;
        const int idx = scroll_ + r;
        const int total = enchantMode_ ? 42
                                       : static_cast<int>(rows_.size());
        if (idx < 0 || idx >= total) return -1;
        return idx;
    }

    // ----------------------------------------------------------------- data
    void NbtKeys::rebuildRows() {
        if (tree_) {
            rows_ = nbttree::flatten(tree_.get(), expanded_);
            if (rows_.empty()) rows_.push_back(nbttree::noteRow("NBTなし（空）"));
        } else if (!note_.empty()) {
            rows_ = {nbttree::noteRow(note_)};
        } else {
            rows_.clear();
        }
        scroll_ = std::clamp(scroll_, 0, maxScroll());
    }

    void NbtKeys::refreshHeld() {
        const std::uint64_t now = GetTickCount64();
        // Fresh fetch every frame; the pointer is used only inside this
        // call and never kept across frames (identity comparison only).
        void* item = player::selectedItem();
        const bool heap = item && player::isHeapItemStack(item);
        const int count = heap ? item::countOf(item) : 0;
        const int aux = heap ? item::auxOf(item) : 0;
        void* tag = heap ? item::tagOf(item) : nullptr;
        const std::size_t entries = tag ? gamenbt::entryCount(tag) : 0;

        const bool identityChanged =
            !cacheValid_ || item != cachedItem_ || tag != cachedTag_ ||
            count != heldCount_ || aux != heldAux_ ||
            entries != cachedEntries_;
        const bool idCheckDue = now - lastIdCheckMs_ >= kIdCheckMs;
        if (!identityChanged && !idCheckDue) return;
        // Throttle the expensive re-read; the pending change is picked
        // up on a later frame because the cache still differs.
        if (identityChanged && cacheValid_ &&
            now - lastRefreshMs_ < kRefreshThrottleMs) {
            return;
        }

        std::string id;
        if (heap && count > 0) id = item::nameOf(item);
        lastIdCheckMs_ = now;
        if (!identityChanged && id == heldId_) return;  // nothing moved

        lastRefreshMs_ = now;
        cachedItem_ = item;
        cachedTag_ = tag;
        cachedEntries_ = entries;
        cacheValid_ = true;
        heldCount_ = count;
        heldAux_ = aux;

        if (!heap || count <= 0 || id.empty() || bareId(id) == "air") {
            heldId_.clear();
            rows_.clear();
            tree_.reset();
            note_.clear();
            expanded_.clear();
            scroll_ = 0;
            status_ = item ? "手にアイテムを持っていません（空手）"
                           : "手持ちを取得できません（ワールド外？）";
            return;
        }
        status_.clear();

        // Current values only: one read of the live tag into our own
        // tree. This is the expensive part the throttle protects.
        if (id != heldId_) expanded_.clear();
        heldId_ = id;
        tree_.reset();
        note_.clear();
        if (!tag) {
            // Empty root, so "+" can add the first tag.
            tree_ = std::make_unique<nbt::CompoundTag>();
            note_ = "NBTなし（tag未設定）: + で追加できます";
        } else {
            tree_ = gamenbt::readCompound(tag);
            if (!tree_) {
                note_ = "NBTを読めませんでした";
            }
        }
        rebuildRows();
        log::info("NbtKeys: {} Count={} aux={} tagキー={} 行={}", id, count,
                  aux, entries, rows_.size());
    }

    // ---------------------------------------------------------------- input
    bool NbtKeys::handleChar(std::uint32_t codepoint) {
        if (!enabled() || !open_) return false;
        if (!editing_) return true;  // swallow, do not leak to game
        if (codepoint < 0x20 || codepoint == 0x7f) return true;
        if (editFresh_) { editText_.clear(); editFresh_ = false; }
        // Append as UTF-8.
        char buf[4];
        int n = 0;
        if (codepoint < 0x80) {
            buf[n++] = static_cast<char>(codepoint);
        } else if (codepoint < 0x800) {
            buf[n++] = static_cast<char>(0xc0 | (codepoint >> 6));
            buf[n++] = static_cast<char>(0x80 | (codepoint & 0x3f));
        } else if (codepoint < 0x10000) {
            buf[n++] = static_cast<char>(0xe0 | (codepoint >> 12));
            buf[n++] = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f));
            buf[n++] = static_cast<char>(0x80 | (codepoint & 0x3f));
        } else {
            buf[n++] = static_cast<char>(0xf0 | (codepoint >> 18));
            buf[n++] = static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f));
            buf[n++] = static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f));
            buf[n++] = static_cast<char>(0x80 | (codepoint & 0x3f));
        }
        if (editText_.size() < 512) editText_.append(buf, n);
        return true;
    }

    void NbtKeys::startEdit(const Row& row, bool add) {
        editing_ = true;
        editAdd_ = add;
        editFresh_ = !add;
        editPath_ = row.path;
        editType_ = row.type;
        editText_ = add ? std::string{} : row.value;
        flash_ = add ? "Add: key:Type=value  (foo:Int=3 / bar:String=hi / "
                       "baz:Compound)  Enter=OK Esc=cancel"
                     : "Edit " + row.key + " (" + row.type +
                           ")  Enter=OK Esc=cancel";
        flashUntil_ = GetTickCount64() + 6000;
    }

    void NbtKeys::commitEdit() {
        if (!editing_) return;
        editing_ = false;
        if (!tree_) return;
        // Find the row again for its segments (rows may have rebuilt).
        const Row* target = nullptr;
        for (const Row& r : rows_) {
            if (r.path == editPath_) { target = &r; break; }
        }
        if (!target) return;
        const auto segs = nbttree::segments(*target);
        std::string err;
        const bool ok = editAdd_
            ? nbttree::addFromSpec(tree_.get(), segs, editText_, &err)
            : nbttree::setScalar(tree_.get(), segs, editType_, editText_,
                                 &err);
        if (!ok) {
            flash_ = "x " + err;
            flashUntil_ = GetTickCount64() + 4000;
            log::warn("NbtKeys: edit failed: {}", err);
            return;
        }
        if (editAdd_) expanded_.insert(editPath_);
        if (!applyTree(&err)) {
            flash_ = "x write failed: " + err;
            flashUntil_ = GetTickCount64() + 4000;
            log::warn("NbtKeys: write failed: {}", err);
        } else {
            flash_ = "OK written";
            flashUntil_ = GetTickCount64() + 3000;
        }
        rebuildRows();
    }

    bool NbtKeys::handleKey(int vk) {
        if (!enabled() || !open_) return false;
        if (editing_) {
            if (vk == VK_RETURN) { commitEdit(); return true; }
            if (vk == VK_ESCAPE) { editing_ = false; return true; }
            if (vk == VK_BACK) {
                editFresh_ = false;
                while (!editText_.empty() &&
                       (static_cast<unsigned char>(editText_.back()) &
                        0xc0) == 0x80)
                    editText_.pop_back();
                if (!editText_.empty()) editText_.pop_back();
                return true;
            }
            if (vk == VK_DELETE) {
                editFresh_ = false;
                editText_.clear();
                return true;
            }
            return true;  // swallow while typing
        }
        if (vk == VK_INSERT) return false;  // ClickGui toggle closes us
        if (vk == 'E' || vk == VK_TAB) {
            if (enchantMode_) {
                enchantMode_ = false;
                scroll_ = 0;
            } else {
                enterEnchantMode();
            }
            return true;
        }
        if (vk == VK_ESCAPE) {
            closeNow();
            return true;
        }
        if (vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR ||
            vk == VK_NEXT) {
            int step = 1;
            if (vk == VK_PRIOR || vk == VK_NEXT) step = visibleRows();
            if (vk == VK_UP || vk == VK_PRIOR) step = -step;
            scroll_ = std::clamp(scroll_ + step, 0, maxScroll());
            return true;
        }
        return false;
    }

    void NbtKeys::handleRowClick(int idx, float mx) {
        if (editing_) commitEdit();
        const Row& row = rows_[static_cast<std::size_t>(idx)];
        const auto L = computeLayout(draw::virtualScreen());
        const float toggleRight = nbttree::toggleRight(L.list.x, row);
        const draw::Rect rect{L.list.x, 0.0f, L.list.w, kRowH};
        const auto geom = nbttree::rowGeom(row, rect, kTextSize);
        if (row.canAdd && mx >= geom.plus.x) {
            startEdit(row, true);
            return;
        }
        if (row.expandable && mx < toggleRight) {
            // Expand/collapse only; scroll_ is kept (clamped in
            // rebuildRows) so the view does not jump.
            if (!expanded_.erase(row.path)) expanded_.insert(row.path);
            rebuildRows();
            return;
        }
        if (row.editable && geom.hasValue && mx >= geom.value.x) {
            startEdit(row, false);
        }
    }


    bool NbtKeys::applyTree(std::string* err) {
        if (!tree_) {
            if (err) *err = "no tree";
            return false;
        }
        // Partial-tag merge path (.nbt load): {tag:{...}} overrides
        // the held user data key by key, keeping id/count/damage.
        // Applied to the display stack AND the authoritative
        // (ServerPlayer) stack, same as commands.cpp.
        const std::string snbt = "{tag:" + tree_->toSnbt() + "}";
        std::string note;
        bool ok = false;
        if (void* item = player::selectedItem()) {
            ok = transfer::loadFromSnbt(item, snbt, &note);
        }
        bool authOk = false;
        std::string authNote;
        if (void* auth = player::authoritativeSelectedItem()) {
            authOk = transfer::loadFromSnbt(auth, snbt, &authNote);
        }
        log::info("NbtKeys: write display={} ({}) authoritative={} ({})",
                  ok, note, authOk, authNote);
        if (!ok && !authOk) {
            if (err) *err = note.empty() ? authNote : note;
            return false;
        }
        // Force a re-read on the next frame.
        cacheValid_ = false;
        return true;
    }


    namespace {
        struct EnchantDef {
            const char* name;
            int         maxLevel;
            int         conflictGroup;  // 0 = none
        };
        // Bedrock numeric enchant ids (ench list {id,lvl}); lvl is
        // a ShortTag and the game applies no clamp on read, so
        // levels up to 32767 are allowed (findings-enchant-level-
        // limit.md). The editor clamps 0..32767: existing levels
        // in that range survive opening the editor and APPLY.
        constexpr EnchantDef kEnchants[42] = {
            {"protection", 4, 1},       {"fire_protection", 4, 1},
            {"feather_falling", 4, 0},  {"blast_protection", 4, 1},
            {"projectile_protection", 4, 1}, {"thorns", 3, 0},
            {"respiration", 3, 0},      {"depth_strider", 3, 2},
            {"aqua_affinity", 1, 0},    {"sharpness", 5, 3},
            {"smite", 5, 3},            {"bane_of_arthropods", 5, 3},
            {"knockback", 2, 0},        {"fire_aspect", 2, 0},
            {"looting", 3, 0},          {"efficiency", 5, 0},
            {"silk_touch", 1, 4},       {"unbreaking", 3, 0},
            {"fortune", 3, 4},          {"power", 5, 0},
            {"punch", 2, 0},            {"flame", 1, 0},
            {"infinity", 1, 5},         {"luck_of_the_sea", 3, 0},
            {"lure", 3, 0},             {"frost_walker", 2, 2},
            {"mending", 1, 5},          {"binding_curse", 1, 0},
            {"vanishing_curse", 1, 0},  {"impaling", 5, 3},
            {"riptide", 3, 6},          {"loyalty", 3, 6},
            {"channeling", 1, 6},       {"multishot", 1, 7},
            {"piercing", 4, 7},         {"quick_charge", 3, 0},
            {"soul_speed", 3, 0},       {"swift_sneak", 3, 0},
            {"wind_burst", 3, 0},       {"density", 5, 3},
            {"breach", 4, 3},           {"lunge", 3, 0},
        };
        constexpr int kEnchantCount = 42;
    } // namespace

    void NbtKeys::enterEnchantMode() {
        for (int& lvl : enchantLevels_) lvl = 0;
        if (tree_) {
            if (const auto* root = tree_->as<nbt::CompoundTag>()) {
                if (const auto* ench = root->getList("ench")) {
                    for (std::size_t i = 0; i < ench->size(); ++i) {
                        const auto* e =
                            ench->at(i)->as<nbt::CompoundTag>();
                        if (!e) continue;
                        const int id = e->getIntOr("id", -1);
                        // id/lvl are Short in the wild; getIntOr only
                        // matches Int, so read Short too.
                        int idv = id;
                        if (const auto* t = e->getShort("id")) idv = t->value;
                        int lvl = e->getIntOr("lvl", 0);
                        if (const auto* t = e->getShort("lvl")) lvl = t->value;
                        if (idv >= 0 && idv < kEnchantCount)
                            enchantLevels_[idv] = std::clamp(lvl, 0, 32767);
                    }
                }
            }
        }
        enchantMode_ = true;
        scroll_ = 0;
    }

    std::string NbtKeys::conflictWarning() const {
        std::string warn;
        for (int g = 1; g <= 7; ++g) {
            std::string names;
            int count = 0;
            for (int i = 0; i < kEnchantCount; ++i) {
                if (kEnchants[i].conflictGroup == g &&
                    enchantLevels_[i] > 0) {
                    if (count) names += "+";
                    names += kEnchants[i].name;
                    ++count;
                }
            }
            if (count > 1) {
                if (!warn.empty()) warn += "  ";
                warn += "CONFLICT: " + names;
            }
        }
        return warn;
    }

    void NbtKeys::drawEnchantPanel(const draw::Rect& list, float mx,
                                   float my) {
        using namespace draw;
        const auto L = computeLayout(virtualScreen());
        const int count = kEnchantCount;
        const int used = std::min(L.rows, count - scroll_);
        if (used > 0)
            fillRect(Rect{list.x, list.y, list.w,
                          static_cast<float>(used) * kRowH},
                     kRow);
        for (int r = 0; r < L.rows; ++r) {
            const int idx = scroll_ + r;
            if (idx >= count) break;
            const Rect rect{list.x,
                            list.y + static_cast<float>(r) * kRowH,
                            list.w, kRowH};
            const bool hover = rect.contains(mx, my);
            if (hover) fillRoundedRect(rect, kHover, 5.0f);
            const auto& def = kEnchants[idx];
            const int lvl = enchantLevels_[idx];
            text(Rect{rect.x + 6.0f, rect.y, 190.0f, rect.h},
                 std::format("{} ({})", def.name, idx),
                 lvl > 0 ? kAccent : kText, kTextSize, Align::Left,
                 false);
            text(Rect{rect.right() - 288.0f, rect.y, 92.0f, rect.h},
                 std::format("Lv {} / max {}", lvl, def.maxLevel),
                 lvl > def.maxLevel ? kWarn : kDim, kTextSize,
                 Align::Left, false);
            // Large steps + MAX so 32767 is reachable without
            // thousands of clicks (see enchantClick).
            const float bx = rect.right() - 193.0f;
            const char* labels[7] = {"-1k", "-100", "-", "+",
                                     "+100", "+1k", "MAX"};
            for (int b = 0; b < 7; ++b) {
                const Rect btn{bx + static_cast<float>(b) * 27.0f,
                               rect.y + 2.0f, 25.0f, rect.h - 4.0f};
                fillRoundedRect(btn, btn.contains(mx, my) ? kHover : kTitle,
                                4.0f);
                text(btn, labels[b], kText, kTextSize - 1.0f,
                     Align::Center, false);
            }
        }
    }

    bool NbtKeys::enchantClick(float mx, float my) {
        const auto L = computeLayout(draw::virtualScreen());
        // APPLY button in the footer right side.
        const draw::Rect apply{L.footer.right() - 92.0f, L.footer.y,
                               88.0f, L.footer.h};
        if (apply.contains(mx, my)) {
            if (!tree_) tree_ = std::make_unique<nbt::CompoundTag>();
            auto* root = tree_->as<nbt::CompoundTag>();
            if (!root) return true;
            auto list = std::make_unique<nbt::ListTag>(nbt::Type::Compound);
            for (int i = 0; i < kEnchantCount; ++i) {
                if (enchantLevels_[i] <= 0) continue;
                auto e = std::make_unique<nbt::CompoundTag>();
                e->put("id", std::make_unique<nbt::ShortTag>(
                                 static_cast<std::int16_t>(i)));
                e->put("lvl", std::make_unique<nbt::ShortTag>(
                                  static_cast<std::int16_t>(
                                      enchantLevels_[i])));
                list->add(std::move(e));
            }
            root->put("ench", std::move(list));
            std::string err;
            if (applyTree(&err)) {
                const std::string warn = conflictWarning();
                flash_ = warn.empty() ? "OK enchants applied"
                                      : "OK applied  " + warn;
            } else {
                flash_ = "x write failed: " + err;
            }
            flashUntil_ = GetTickCount64() + 5000;
            return true;
        }
        const int idx = indexAt(mx, my);
        if (idx < 0 || idx >= kEnchantCount) return false;
        const auto& def = kEnchants[idx];
        int& lvl = enchantLevels_[idx];
        const float bx = L.list.right() - 193.0f;
        if (mx >= bx) {
            const int b = std::clamp(
                static_cast<int>((mx - bx) / 27.0f), 0, 6);
            if (b == 6) {
                lvl = 32767;  // MAX (ShortTag lvl ceiling)
            } else {
                constexpr int kDeltas[6] = {-1000, -100, -1,
                                            1,     100,  1000};
                lvl = std::clamp(lvl + kDeltas[b], 0, 32767);
            }
        } else {
            lvl = lvl > 0 ? 0 : def.maxLevel;
        }
        return true;
    }

    // -------------------------------------------------------------- drawing
    void NbtKeys::drawPanel() {
        using namespace draw;
        const auto vs = virtualScreen();
        const auto L = computeLayout(vs);
        const auto& in = gameinput::state();

        // Mock chrome (ui_common): rounded panel, title strip with
        // top corners only, accent rule under the title.
        uikit::roundedBox(L.panel, kPanel, kBorder, 1.0f, uikit::kRadiusPanel);

        fillRoundedRect(Rect{L.title.x + 1.0f, L.title.y + 1.0f,
                             L.title.w - 2.0f, L.title.h - 1.0f},
                        kTitle, uikit::kRadiusPanel - 1.0f, Corners::Top);
        fillRect(Rect{L.title.x + 1.0f, L.title.bottom() - 1.0f,
                      L.title.w - 2.0f, 1.0f},
                 kAccent);
        text(Rect{L.title.x + 4.0f, L.title.y, L.title.w - kCloseW - 6.0f,
                  L.title.h},
             "NbtKeys (held item NBT)", kText, kTitleSize,
             Align::Left, false);
        const bool closeHover = L.close.contains(in.mouseX, in.mouseY);
        if (closeHover) fillRoundedRect(L.close, kHover, uikit::kRadiusControl);
        text(L.close, "x", closeHover ? kText : kDim, kTitleSize,
             Align::Center, false);

        // Header: held id / Count / aux, then the operation hint.
        const std::string head =
            heldId_.empty()
                ? status_
                : std::format("{}   Count={}   aux(Damage)={}", heldId_,
                              heldCount_, heldAux_);
        text(Rect{L.header.x + 2.0f, L.header.y, L.header.w - 4.0f,
                  14.0f},
             head, heldId_.empty() ? kWarn : kAccent, kTextSize + 1.0f,
             Align::Left, false);
        // Tab bar: NBT / ENCHANT EDITOR. Deliberately big and
        // accent-filled when active -- the previous small header
        // button was missed in-game ("enchant editor not added?").
        {
            const float tabY = L.header.y + 15.0f;
            const float tabH = 18.0f;
            const float tabW = 150.0f;
            const Rect nbtTab{L.header.x + 2.0f, tabY, tabW, tabH};
            const Rect enchTab{L.header.x + 2.0f + tabW + 6.0f, tabY,
                               tabW + 30.0f, tabH};
            auto drawTab = [&](const Rect& r, const char* label,
                               bool active) {
                fillRoundedRect(
                    r,
                    active ? kAccent
                           : (r.contains(in.mouseX, in.mouseY) ? kHover
                                                               : kTitle),
                    4.0f);
                text(r, label, active ? kPanel : kAccent, kTextSize + 1.0f,
                     Align::Center, false);
            };
            drawTab(nbtTab, "NBT", !enchantMode_);
            drawTab(enchTab, "ENCHANT EDITOR", enchantMode_);
        }
        text(Rect{L.header.x + 2.0f, L.header.y + 35.0f,
                  L.header.w - 4.0f, 13.0f},
             enchantMode_
                 ? "Click name: ON/OFF   -/+ level (over-max OK)   E: back to NBT"
                 : "Click value: EDIT   + : ADD TAG   Enter=OK Esc=cancel   E: ENCHANT",
             kDim, kTextSize - 1.0f, Align::Left, false);

        if (enchantMode_) {
            drawEnchantPanel(L.list, in.mouseX, in.mouseY);
        } else if (rows_.empty()) {
            text(Rect{L.list.x + 4.0f, L.list.y, L.list.w - 8.0f,
                      kRowH * 2.0f},
                 status_.empty() ? "表示できる現在値がありません" : status_,
                 kDim, kTextSize, Align::Left, false);
        } else {
            const int count = static_cast<int>(rows_.size());
            const int usedRows = std::min(L.rows, count - scroll_);
            if (usedRows > 0) {
                fillRect(Rect{L.list.x, L.list.y, L.list.w,
                              static_cast<float>(usedRows) * kRowH},
                         kRow);
            }
            for (int r = 0; r < L.rows; ++r) {
                const int idx = scroll_ + r;
                if (idx >= count) break;
                const Row& row = rows_[static_cast<std::size_t>(idx)];
                const Rect rect{L.list.x,
                                L.list.y + static_cast<float>(r) * kRowH,
                                L.list.w, kRowH};
                const bool hover = rect.contains(in.mouseX, in.mouseY);
                nbttree::drawRow(row, rect, hover, kTextSize,
                                 editing_ && row.path == editPath_
                                     ? &editText_
                                     : nullptr);
            }
        }

        // Scrollbar
        const int maxS = maxScroll();
        if (maxS > 0) {
            const float trackX = L.list.right() + 1.0f;
            fillRect(Rect{trackX, L.list.y, 4.0f, L.list.h},
                     Color::rgba(0x0A0C10FF));
            const float frac = static_cast<float>(L.rows) /
                               static_cast<float>(L.rows + maxS);
            const float thumbH = std::max(12.0f, L.list.h * frac);
            const float thumbY = L.list.y + (L.list.h - thumbH) *
                                                (static_cast<float>(scroll_) /
                                                 static_cast<float>(maxS));
            fillRoundedRect(Rect{trackX, thumbY, 4.0f, thumbH}, kAccent, 2.0f);
        }

        // Footer: flash message or the copy hint.
        fillRoundedRect(L.footer, kTitle, uikit::kRadiusControl);
        const bool flashOn = !flash_.empty() && GetTickCount64() < flashUntil_;
        const std::string warn =
            enchantMode_ ? conflictWarning() : std::string{};
        text(Rect{L.footer.x + 4.0f, L.footer.y,
                  L.footer.w - (enchantMode_ ? 100.0f : 8.0f), L.footer.h},
             flashOn ? flash_
                     : (!warn.empty()
                            ? warn
                            : std::string(
                                  "Esc: CLOSE / Wheel, Up/Down: Scroll")),
             flashOn ? kAccent : (!warn.empty() ? kWarn : kDim),
             kTextSize - 1.0f, Align::Left, false);
        if (enchantMode_) {
            const Rect apply{L.footer.right() - 92.0f, L.footer.y, 88.0f,
                             L.footer.h};
            fillRoundedRect(apply,
                            apply.contains(in.mouseX, in.mouseY) ? kHover
                                                                 : kTitle,
                            4.0f);
            text(apply, "APPLY", kAccent, kTextSize, Align::Center, false);
        }
    }

    void NbtKeys::onRenderPost() {
        applyRequest();
        if (!enabled()) {
            if (open_) closeNow();
            return;
        }
        if (!open_) return;

        refreshHeld();

        const auto vs = draw::virtualScreen();
        const auto L = computeLayout(vs);
        if (!L.usable) return;

        drawPanel();

        const auto& in = gameinput::state();
        const float mx = in.mouseX;
        const float my = in.mouseY;
        const bool insidePanel = L.panel.contains(mx, my);

        if (gameinput::leftClickAvailable()) {
            if (L.close.contains(mx, my)) {
                gameinput::consumeLeftClick();
                closeNow();
                return;
            }
            if (insidePanel) {
                gameinput::consumeLeftClick();
                const float tabY = L.header.y + 15.0f;
                const draw::Rect nbtTab{L.header.x + 2.0f, tabY, 150.0f,
                                        18.0f};
                const draw::Rect enchTab{L.header.x + 158.0f, tabY, 180.0f,
                                         18.0f};
                if (nbtTab.contains(mx, my)) {
                    enchantMode_ = false;
                    scroll_ = 0;
                    return;
                }
                if (enchTab.contains(mx, my)) {
                    if (!enchantMode_) enterEnchantMode();
                    return;
                }
                if (enchantMode_ && enchantClick(mx, my)) return;
                const int idx = indexAt(mx, my);
                if (idx >= 0) {
                    handleRowClick(idx, mx);
                } else if (maxScroll() > 0 &&
                           mx >= L.panel.right() - kPad - kSbW) {
                    draggingScrollbar_ = true;
                }
            }
        }

        if (draggingScrollbar_) {
            if (!in.leftDown) {
                draggingScrollbar_ = false;
            } else if (maxScroll() > 0) {
                const float frac = static_cast<float>(L.rows) /
                                   static_cast<float>(L.rows + maxScroll());
                const float thumbH = std::max(12.0f, L.list.h * frac);
                const float t = std::clamp(
                    (my - L.list.y - thumbH / 2.0f) /
                        std::max(1.0f, L.list.h - thumbH),
                    0.0f, 1.0f);
                scroll_ = static_cast<int>(t * static_cast<float>(maxScroll()) +
                                           0.5f);
            }
        }

        const float wheel = gameinput::wheelAvailable();
        if (wheel != 0.0f && insidePanel) {
            gameinput::consumeWheel();
            scroll_ -= static_cast<int>(wheel > 0.0f ? 3 : -3);
            scroll_ = std::clamp(scroll_, 0, maxScroll());
        }

        if (in.valid && !renderbridge::cursorReleased()) {
            constexpr float k = 5.0f;
            draw::fillRect(draw::Rect{mx - k, my, k * 2.0f, 1.0f},
                           draw::Color::rgba(0xFFFFFFFF));
            draw::fillRect(draw::Rect{mx, my - k, 1.0f, k * 2.0f},
                           draw::Color::rgba(0xFFFFFFFF));
        }
    }

} // namespace mc::modules

