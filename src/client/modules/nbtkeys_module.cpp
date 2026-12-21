//
// Moonlit Client - NbtKeys UI (held item: current NBT only)
//
#include "nbtkeys_module.hpp"

#include "../../core/log.hpp"
#include "../clipboard.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"
#include "../gamenbt.hpp"
#include "../item_finder.hpp"
#include "../player.hpp"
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
        constexpr float kHeaderH   = 30.0f;  // held id/count/aux + legend
        constexpr float kRowH      = 17.0f;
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

        constexpr draw::Color kPanel  = draw::Color::rgba(0x101418F2);
        constexpr draw::Color kTitle  = draw::Color::rgba(0x1D2B22F5);
        constexpr draw::Color kBorder = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kRow    = draw::Color::rgba(0x1A2028CC);
        constexpr draw::Color kHover  = draw::Color::rgba(0x26313EF0);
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
                  "{}や[]は左の>で展開、行クリックでSNBTコピー。") {
        // Same dispatcher gate as ItemList / EntityList: the request slot
        // is consumed in onRenderPost, which must run even while the
        // feature is off.
        setDispatchWhenDisabled(true);
        setRequiresWorld(true);
        // Button, not a toggle: no ON/OFF row, `enabled` is not persisted
        // (the window itself always starts closed).
        setPressToOpen(true);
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
        draggingScrollbar_ = false;
        log::info("NbtKeys: UI を閉じました");
    }

    // ------------------------------------------------------------- geometry
    int NbtKeys::visibleRows() const {
        return computeLayout(draw::virtualScreen()).rows;
    }

    int NbtKeys::maxScroll() const {
        return std::max(0, static_cast<int>(rows_.size()) - visibleRows());
    }

    int NbtKeys::indexAt(float mx, float my) const {
        const auto L = computeLayout(draw::virtualScreen());
        if (!L.list.contains(mx, my)) return -1;
        const int r = static_cast<int>((my - L.list.y) / kRowH);
        if (r < 0 || r >= L.rows) return -1;
        const int idx = scroll_ + r;
        if (idx < 0 || idx >= static_cast<int>(rows_.size())) return -1;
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
            note_ = "NBTなし（tag未設定）";
        } else {
            tree_ = gamenbt::readCompound(tag);
            if (!tree_) {
                note_ = "NBTを読めませんでした";
            } else if (tree_->as<nbt::CompoundTag>() &&
                       tree_->as<nbt::CompoundTag>()->empty()) {
                note_ = "NBTなし（空）";
                tree_.reset();
            }
        }
        rebuildRows();
        log::info("NbtKeys: {} Count={} aux={} tagキー={} 行={}", id, count,
                  aux, entries, rows_.size());
    }

    // ---------------------------------------------------------------- input
    bool NbtKeys::handleChar(std::uint32_t /*codepoint*/) {
        // No text field; swallow typed characters while open so they do
        // not leak into the game behind the panel.
        return enabled() && open_;
    }

    bool NbtKeys::handleKey(int vk) {
        if (!enabled() || !open_) return false;
        if (vk == VK_INSERT) return false;  // ClickGui toggle closes us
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
        const Row& row = rows_[static_cast<std::size_t>(idx)];
        const auto L = computeLayout(draw::virtualScreen());
        const float toggleRight =
            L.list.x + 4.0f +
            static_cast<float>(row.depth) * nbttree::kIndent +
            nbttree::kToggleW;
        if (row.expandable && mx < toggleRight) {
            // Expand/collapse only; scroll_ is kept (clamped in
            // rebuildRows) so the view does not jump.
            if (!expanded_.erase(row.path)) expanded_.insert(row.path);
            rebuildRows();
            return;
        }
        copyRow(row);
    }

    void NbtKeys::copyRow(const Row& row) {
        if (row.snbt.empty()) return;
        if (clipboard::setText(row.snbt)) {
            flash_ = "✔ コピー: " + truncate(row.snbt, 72);
            log::info("NbtKeys: SNBTをコピー {}", row.snbt);
        } else {
            flash_ = "✘ コピー失敗（クリップボード使用中？）";
            log::warn("NbtKeys: クリップボードへ書けませんでした");
        }
        flashUntil_ = GetTickCount64() + 2000;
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
             "NbtKeys（手持ちアイテムの現在NBT）", kText, kTitleSize,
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
                  L.header.h / 2.0f},
             head, heldId_.empty() ? kWarn : kAccent, kTextSize + 1.0f,
             Align::Left, false);
        text(Rect{L.header.x + 2.0f, L.header.y + L.header.h / 2.0f,
                  L.header.w - 4.0f, L.header.h / 2.0f},
             ">クリックで{} / []を展開   行クリックでSNBTコピー",
             kDim, kTextSize - 1.0f, Align::Left, false);

        if (rows_.empty()) {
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
                if (hover && (!row.snbt.empty() || row.expandable)) {
                    fillRoundedRect(rect, kHover, uikit::kRadiusControl);
                }
                const float indentX =
                    rect.x + 4.0f +
                    static_cast<float>(row.depth) * nbttree::kIndent;
                if (row.expandable) {
                    text(Rect{indentX, rect.y, nbttree::kToggleW, rect.h},
                         row.expanded ? "v" : ">", kAccent, kTextSize,
                         Align::Center, false);
                }
                const float textX = indentX + nbttree::kToggleW;
                if (row.note) {
                    text(Rect{textX, rect.y, rect.right() - textX - 4.0f,
                              rect.h},
                         row.key, kDim, kTextSize, Align::Left, false);
                } else {
                    text(Rect{textX, rect.y, rect.right() - textX - 4.0f,
                              rect.h},
                         row.key + " = " + row.value + "  (" + row.type + ")",
                         kText, kTextSize, Align::Left, false);
                }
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
        text(Rect{L.footer.x + 4.0f, L.footer.y, L.footer.w - 8.0f,
                  L.footer.h},
             flashOn ? flash_
                     : std::string("Escで閉じる / ホイール・↑↓でスクロール"),
             flashOn ? kAccent : kDim, kTextSize - 1.0f, Align::Left,
             false);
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
