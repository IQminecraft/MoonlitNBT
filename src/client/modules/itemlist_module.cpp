//
// Moonlit Client - Items UI (independent window, icon grid)
//
#include "itemlist_module.hpp"

#include "../../core/log.hpp"
#include "../../core/heap.hpp"
#include "../commands.hpp"
#include "../creative.hpp"
#include "../creative_label.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"
#include "../flags.hpp"
#include "../itemreg.hpp"
#include "clickgui.hpp"
#include "ui_common.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "blocknbtkeys_module.hpp"
#include "nbtkeys_module.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mc::modules {
    namespace {
        // All sizes are DESIGN units (see draw::uiScale): the panel is laid out
        // for an 854x480 canvas and the draw layer applies the single
        // virtual->game conversion.
        constexpr float kTextSize   = 9.0f;
        constexpr float kTitleSize  = 10.0f;
        constexpr float kTitleH     = 18.0f;
        constexpr float kSearchH    = 17.0f;
        constexpr float kCell       = 22.0f;   // inventory slot (18) + padding
        constexpr float kIconBox    = 16.0f;   // the item renderer's natural box
        constexpr float kPad        = 4.0f;
        constexpr float kSbW        = 6.0f;    // scrollbar lane
        constexpr float kFooterH    = 26.0f;
        constexpr float kCloseW     = 18.0f;
        constexpr float kToggleW    = 104.0f;  // "All variants" checkbox

        constexpr draw::Color kPanel  = draw::Color::rgba(0x101418FF);
        constexpr draw::Color kTitle  = draw::Color::rgba(0x1D2B22FF);
        constexpr draw::Color kBorder = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kField  = draw::Color::rgba(0x0D1117FF);
        constexpr draw::Color kRow    = draw::Color::rgba(0x1A2028FF);
        constexpr draw::Color kHover  = draw::Color::rgba(0x26313EFF);
        constexpr draw::Color kSel    = draw::Color::rgba(0x2E7D4FFF);
        constexpr draw::Color kText   = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kDim    = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent = draw::Color::rgba(0x6FCF97FF);

        ItemList* g_instance = nullptr;

        // Item+0xa8 is maxStackSize (uint8): measured on 1.26.70.3 /
        // 1.26.71.01 (ctor default 64, tool ctors rewrite it to 1), and the
        // same `mov byte [reg+0xa8], 64` initialisation pattern exists in
        // the Preview / Education exes. Read it defensively: an unreadable
        // Item* or an out-of-range byte falls back to a full stack of 64.
        int giveCountFor(const void* item) {
            if (item) {
                std::uint8_t maxStack = 0;
                if (mem::safeRead(static_cast<const char*>(item) + 0xa8,
                                  &maxStack, sizeof(maxStack)) &&
                    maxStack >= 1 && maxStack <= 64) {
                    return maxStack;
                }
            }
            return 64;
        }

        std::string lower(std::string s) {
            for (auto& c : s) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return s;
        }

        // The panel geometry, computed in ONE place so drawing and hit-testing
        // can never disagree. Row/column counts are derived from it, which is
        // what makes "the grid is 22 px" and "a click lands on the same cell"
        // the same statement.
        struct Layout {
            draw::Rect panel;
            draw::Rect title;
            draw::Rect close;
            draw::Rect search;
            draw::Rect toggle;   // "All variants" checkbox
            draw::Rect grid;
            draw::Rect footer;
            int        cols{1};
            int        rows{1};
            int        maxScroll{0};
            bool       usable{false};
        };

        [[nodiscard]] Layout computeLayout(const draw::Size& vs) {
            Layout L;
            if (vs.w <= 1.0f || vs.h <= 1.0f) return L;
            L.usable = true;

            // Up to 35% of the virtual width (half the old 70%), snapped down
            // to a whole number of cells so no column is ever half drawn. The
            // narrower grid halves the per-frame icon draws (27x14 -> ~14x14
            // cells), which was the Items UI's main frame cost; cell size and
            // row count are unchanged, so scrolling just covers more rows.
            const float maxW = std::min(vs.w * 0.35f, 360.0f);
            int cols = static_cast<int>((maxW - 2.0f * kPad - kSbW) / kCell);
            cols = std::max(1, cols);
            float w = static_cast<float>(cols) * kCell + 2.0f * kPad + kSbW;
            const float widest = std::max(120.0f, vs.w - 8.0f);
            if (w > widest) {
                w = widest;
                cols = std::max(1, static_cast<int>((w - 2.0f * kPad - kSbW) / kCell));
                w = static_cast<float>(cols) * kCell + 2.0f * kPad + kSbW;
            }

            float h = std::min(vs.h * 0.80f, 420.0f);
            h = std::max(h, 160.0f);
            h = std::min(h, std::max(120.0f, vs.h - 12.0f));

            const float x = std::max(0.0f, (vs.w - w) * 0.5f);
            const float y = std::max(0.0f, (vs.h - h) * 0.5f);

            L.panel  = draw::Rect{x, y, w, h};
            L.title  = draw::Rect{x, y, w, kTitleH};
            L.close  = draw::Rect{x + w - kCloseW, y, kCloseW, kTitleH};
            // The search box gives up kToggleW on the right for the source
            // checkbox ("All variants": creative list vs plain registry).
            L.search = draw::Rect{x + kPad, y + kTitleH + 2.0f,
                                  w - 2.0f * kPad - kToggleW - 4.0f, kSearchH};
            L.toggle = draw::Rect{L.search.right() + 4.0f, L.search.y, kToggleW,
                                  kSearchH};

            const float gridTop = L.search.bottom() + 3.0f;
            const float gridBottom = y + h - kFooterH;
            const float gridH = std::max(kCell, gridBottom - gridTop);
            L.grid = draw::Rect{x + kPad, gridTop, w - 2.0f * kPad - kSbW, gridH};
            L.cols = cols;
            L.rows = std::max(1, static_cast<int>(gridH / kCell));
            L.footer = draw::Rect{x + kPad, y + h - kFooterH + 2.0f, w - 2.0f * kPad,
                                  kFooterH - 4.0f};
            return L;
        }

    } // namespace

    ItemList::ItemList()
        : IModule("ItemList", Category::World,
                  "ゲームの ItemRegistry をアイコングリッドで表示します。"
                  "検索・スクロール・クリックで give ができます。") {
        // P1 dispatcher fix: the request slot lives in onRenderPost(), and the
        // module dispatcher skips disabled modules. Without this gate a request
        // queued while the FEATURE was off (`.items`, or a ClickGui row click
        // racing a disable) was never consumed -- it stayed pending and fired a
        // surprise toggle the next time the feature was enabled, and the
        // "feature is disabled" warning in applyRequest() never ran.
        // onRenderPost() still refuses to draw (and closes) when disabled.
        setDispatchWhenDisabled(true);
        // The registry/give path needs a loaded world: greyed out on the menu.
        setRequiresWorld(true);
        // Button, not a toggle: no ON/OFF row, `enabled` is not persisted.
        setPressToOpen(true);

        // Live tuning of the game-side icon: the renderer's natural size is
        // bigger than the 22-unit cell, and its anchor is not the cell's corner.
        //
        // Defaults are the values measured on the live client on 2026-12-11
        // ("0.60 で各アイテムの画像を左に2、上に1"), in DESIGN units.
        // Defaults measured on the live client on 2026-12-11 (design units).
        // muse's screenshot measurement: the icon centre sat 3.5 px right and
        // 3 px down of the cell centre, i.e. -1.3 / -1.1 GUI units from the
        // previous (1.0, 0.5). Compensate on BLOCK items (dirt / dragon head),
        // not on the visual centre of flat items.
        iconScale_ = 0.60f;
        iconOffsetX_ = -0.3f;
        iconOffsetY_ = -0.6f;
        addFloat("Icon Scale", &iconScale_, 0.3f, 2.0f,
                 "アイコンの大きさ (1.0 = ゲーム側の標準サイズ)", 0.05f);
        addFloat("Icon Offset X", &iconOffsetX_, -12.0f, 12.0f,
                 "セル内の横位置の微調整", 0.5f);
        addFloat("Icon Offset Y", &iconOffsetY_, -12.0f, 12.0f,
                 "セル内の縦位置の微調整", 0.5f);
        g_instance = this;
    }

    ItemList* ItemList::instance() { return g_instance; }

    // ------------------------------------------------------------- requests
    // Worker-thread entry points. They touch ONLY `pending_`; nothing the
    // render thread reads is written from here (the old `openWithFilter` wrote
    // filter_/scroll_/and toggled the ClickGui from the worker).
    void ItemList::requestOpen(std::string filter) {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Open;
        pending_.filter = std::move(filter);
    }

    void ItemList::requestClose() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Close;
        pending_.filter.clear();
    }

    void ItemList::requestToggle(std::string filter) {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Toggle;
        pending_.filter = std::move(filter);
    }

    void ItemList::applyRequest() {
        Request req;
        {
            std::scoped_lock lock(requestMutex_);
            req = std::move(pending_);
            pending_ = Request{};
        }
        switch (req.kind) {
            case Request::Kind::None: break;
            case Request::Kind::Open:
                if (!enabled()) {
                    log::warn("ItemList: 機能が無効のため UI を開けません");
                    break;
                }
                openNow(std::move(req.filter));
                break;
            case Request::Kind::Close: closeNow(); break;
            case Request::Kind::Toggle:
                if (open_) {
                    closeNow();
                } else if (!enabled()) {
                    log::warn("ItemList: 機能が無効のため UI を開けません");
                } else {
                    openNow(std::move(req.filter));
                }
                break;
        }
    }

    void ItemList::onEnable() {
        // `enabled` is the FEATURE, not the window: enabling must not open it.
        log::info("ItemList: 機能を有効化 (ウィンドウは閉じたまま)");
    }

    void ItemList::onDisable() {
        if (open_) closeNow();
    }

    void ItemList::openNow(std::string filter) {
        filter_ = lower(std::move(filter));
        searchFocused_ = false;
        draggingScrollbar_ = false;
        scroll_ = 0;
        selectedIndex_ = -1;
        applyFilter();
        // The ClickGui and this window are mutually exclusive.
        if (auto* gui = ClickGui::instance(); gui && gui->isOpen()) {
            gui->setEnabled(false);
        }
        if (auto* entities = EntityList::instance(); entities && entities->isOpen()) {
            entities->requestClose();
        }
        if (auto* nbtkeys = NbtKeys::instance(); nbtkeys && nbtkeys->isOpen()) {
            nbtkeys->requestClose();
        }
        if (auto* block = BlockNbtKeys::instance(); block && block->isOpen()) {
            block->requestClose();
        }
        if (auto* editor = HudEditor::instance(); editor && editor->isOpen()) {
            editor->setEnabled(false);
        }
        open_ = true;
        if (!loaded_) reloadTimer_ = 0.0f;

        // The geometry is logged once per open: without it a live check cannot
        // tell "not drawn" from "drawn somewhere else".
        const auto vs = draw::virtualScreen();
        const auto L = computeLayout(vs);
        log::info("ItemList: UI を開きます (filter='{}', virtual={:.0f}x{:.0f}, "
                  "uiScale={:.2f}, panel=({:.0f},{:.0f}) {:.0f}x{:.0f}, "
                  "grid {}x{}, cell={:.0f})",
                  filter_, vs.w, vs.h, draw::uiScale(), L.panel.x, L.panel.y, L.panel.w,
                  L.panel.h, L.cols, L.rows, kCell);
    }

    void ItemList::closeNow() {
        if (!open_) return;
        open_ = false;
        searchFocused_ = false;
        draggingScrollbar_ = false;
        // The Items are still alive here (same world), so the cached ItemStacks
        // may be destroyed for real.
        draw::itemCacheClear(true);
        log::info("ItemList: UI を閉じました");
    }

    // ------------------------------------------------------------- geometry
    int ItemList::columns() const {
        return computeLayout(draw::virtualScreen()).cols;
    }

    int ItemList::visibleRows() const {
        return computeLayout(draw::virtualScreen()).rows;
    }

    int ItemList::totalRows() const {
        const int cols = columns();
        if (cols <= 0) return 0;
        return static_cast<int>((filtered_.size() + static_cast<std::size_t>(cols) - 1) /
                                static_cast<std::size_t>(cols));
    }

    int ItemList::maxScroll() const {
        return std::max(0, totalRows() - visibleRows());
    }

    int ItemList::indexAt(float mx, float my) const {
        const auto L = computeLayout(draw::virtualScreen());
        if (!L.grid.contains(mx, my)) return -1;
        const int c = static_cast<int>((mx - L.grid.x) / kCell);
        const int r = static_cast<int>((my - L.grid.y) / kCell);
        if (c < 0 || c >= L.cols || r < 0 || r >= L.rows) return -1;
        const int idx = (scroll_ + r) * L.cols + c;
        if (idx < 0 || idx >= static_cast<int>(filtered_.size())) return -1;
        return idx;
    }

    // ----------------------------------------------------------------- data
    void ItemList::refresh() {
        // A world change replaces the registry object; the cache must follow it,
        // otherwise the list keeps showing the previous world's items (and holds
        // Item* pointers that no longer belong to the live registry).
        void* registry = itemreg::registry();
        if (loaded_ && registry && registry != cachedRegistry_) {
            log::info("ItemList: レジストリが変わったため再取得します ({:p} -> {:p})",
                      cachedRegistry_, registry);
            loaded_ = false;
            variantsFallback_ = false;
            variantsOwner_ = variantsBegin_ = variantsEnd_ = nullptr;
            all_.clear();
            filtered_.clear();
            selected_.clear();
            selectedIndex_ = -1;
            selectedAll_ = -1;
            scroll_ = 0;
            // The cached ItemStacks point at the OLD registry's Items: drop the
            // memory only, never call their destructors here.
            draw::itemCacheClear(false);
        }

        // The creative list is rebuilt from scratch by the CreativeContent
        // packet: any of the three pointers moving means the cached extraction is
        // stale and must not be shown.
        if (loaded_ && sourceIsCreative_ && registry) {
            const auto now = creative::identity(registry);
            if (now.owner != variantsOwner_ || now.begin != variantsBegin_ ||
                now.end != variantsEnd_) {
                log::info("ItemList: クリエイティブ一覧が再構築されました。再取得します "
                          "(owner={:p} -> {:p})", variantsOwner_, now.owner);
                loaded_ = false;
                draw::itemCacheClear(false);
            }
        }

        // While a registry fallback is cached, keep looking for the creative list:
        // it only exists after the packet has been applied, so an early open (main
        // menu, just joined) must upgrade itself once it arrives.
        if (loaded_ && variantsFallback_ && showVariants_ && registry) {
            const auto now = creative::identity(registry);
            if (now.owner && now.valid()) {
                log::info("ItemList: クリエイティブ一覧が利用可能になりました。再取得します");
                loaded_ = false;
            }
        }

        if (loaded_) return;
        if (!registry || !itemreg::available()) return;

        if (showVariants_ && refreshFromCreative(registry)) {
            loaded_ = true;
            applyFilter();
            log::info("ItemList: クリエイティブ一覧 {} 件をキャッシュしました "
                      "(group付き, バリアント表示)", all_.size());
            return;
        }

        if (showVariants_) {
            variantsFallback_ = true;
            log::warn("ItemList: クリエイティブ一覧が使えないためレジストリ一覧へ "
                      "フォールバックします");
        } else {
            variantsFallback_ = false;
        }

        auto items = itemreg::enumerate();
        if (items.empty()) {
            // Registry not initialised yet (main menu). Retry on a timer; do not
            // cache the empty result.
            return;
        }
        all_.clear();
        all_.reserve(items.size());
        for (auto& e : items) {
            Entry entry;
            entry.id = e.name;
            entry.label = e.name;
            entry.item = e.item;
            all_.push_back(std::move(entry));
        }
        cachedRegistry_ = registry;
        sourceIsCreative_ = false;
        variantsOwner_ = variantsBegin_ = variantsEnd_ = nullptr;
        loaded_ = true;
        applyFilter();
        log::info("ItemList: レジストリ {} 件をキャッシュしました (itemreg lastCount={})",
                  all_.size(), itemreg::lastCount());
    }

    bool ItemList::refreshFromCreative(void* registry) {
        const auto started = std::chrono::steady_clock::now();
        // The registry walk is CHEAP (map nodes only, no game calls) and gives both
        // the union list below and the Item* -> name table the extractor needs.
        auto registered = itemreg::enumerate();
        creative::NameMap names;
        names.reserve(registered.size() * 2);
        std::unordered_map<std::string, void*> byName;
        byName.reserve(registered.size() * 2);
        for (auto& r : registered) {
            byName.emplace(r.name, r.item);
            if (r.item) names.emplace(r.item, r.name);
        }

        auto snap = creative::read(registry, names);
        if (!snap.ok || snap.items.empty()) {
            if (!snap.reason.empty()) {
                log::info("ItemList: クリエイティブ一覧を読めませんでした: {}", snap.reason);
            }
            return false;
        }
        all_.clear();
        all_.reserve(snap.items.size() + 512);
        std::unordered_set<std::string> seen;
        seen.reserve(snap.items.size() * 2);
        int nullItems = 0;
        for (auto& v : snap.items) {
            Entry entry;
            entry.id = v.id;
            entry.label = mc::creative_ui::makeLabelVariant(v.id, v.aux, v.hasTag,
                                                            v.enchId, v.enchLvl);
            entry.hasTag = v.hasTag;
            entry.enchId = v.enchId;
            entry.enchLvl = v.enchLvl;
            entry.index = v.index;
            entry.item = v.item;
            entry.aux = v.aux;
            entry.groupIdx = v.groupIdx;
            if (!entry.item) ++nullItems;
            seen.insert(entry.id);
            all_.push_back(std::move(entry));
        }
        const std::size_t creativeCount = all_.size();

        // UNION with the registry: the creative list only carries what the
        // creative screen offers, so technical items (client_request_placeholder_block,
        // light_block, ...) would otherwise disappear when variants are on. Every
        // registered id that the creative list omitted is appended unchanged.
        int appended = 0;
        for (auto& r : registered) {
            if (seen.count(r.name) != 0) continue;
            Entry entry;
            entry.id = r.name;
            entry.label = r.name;
            entry.item = r.item;
            seen.insert(r.name);
            all_.push_back(std::move(entry));
            ++appended;
        }

        // Some creative stacks do not answer with an Item* (the WeakPtr can be
        // empty for a variant). Fall back to the registry's name -> Item* table:
        // the cell then shows the base item's icon instead of staying empty.
        int filled = 0;
        if (nullItems > 0) {
            for (auto& e : all_) {
                if (e.item) continue;
                if (const auto it = byName.find(e.id); it != byName.end() && it->second) {
                    e.item = it->second;
                    ++filled;
                }
            }
        }

        cachedRegistry_ = registry;
        variantsOwner_ = snap.identity.owner;
        variantsBegin_ = snap.identity.begin;
        variantsEnd_ = snap.identity.end;
        sourceIsCreative_ = true;
        variantsFallback_ = false;
        const auto ms = std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - started)
                            .count() /
                        1000;
        log::info("ItemList: クリエイティブ {} 件 + レジストリ補完 {} 件 = {} 件 "
                  "(Item*補完 {} / 空欄 {} / ゲーム呼び出し {} 件 / タグ {} 件 {} ms / {} ms)",
                  creativeCount, appended, all_.size(), filled, nullItems - filled,
                  snap.nameGameCalls, snap.taggedCount,
                  static_cast<unsigned long long>(snap.enchUs / 1000), ms);
        return true;
    }

    void ItemList::toggleVariants() {
        showVariants_ = !showVariants_;
        loaded_ = false;
        variantsFallback_ = false;
        variantsOwner_ = variantsBegin_ = variantsEnd_ = nullptr;
        selected_.clear();
        selectedAll_ = -1;
        selectedIndex_ = -1;
        scroll_ = 0;
        reloadTimer_ = 0.0f;
        draw::itemCacheClear(false);
        log::info("ItemList: 表示を切り替えます -> {}",
                  showVariants_ ? "All variants (creative list)"
                                : "Normal list (ItemRegistry)");
    }

    const ItemList::Entry* ItemList::selectedEntry() const {
        if (selectedAll_ < 0 || selectedAll_ >= static_cast<int>(all_.size())) return nullptr;
        return &all_[static_cast<std::size_t>(selectedAll_)];
    }

    void ItemList::applyFilter() {
        const std::string needle = lower(filter_);
        filtered_.clear();
        // The LABEL is searched: it starts with the id, so an id search behaves
        // exactly as before, and a variant can be found by its suffix too.
        for (std::size_t i = 0; i < all_.size(); ++i) {
            if (needle.empty() || lower(all_[i].label).find(needle) != std::string::npos) {
                filtered_.push_back(i);
            }
        }
        // A filter change always starts at the top (the brief asks for it, and
        // keeping the old row would show an unrelated part of the result).
        scroll_ = 0;
        // Re-anchor the selection by LABEL: ids repeat across variants, so the id
        // is no longer a key, and the old integer index would jump to a different
        // variant after a keystroke.
        selectedIndex_ = -1;
        selectedAll_ = -1;
        if (!selected_.empty()) {
            for (std::size_t i = 0; i < all_.size(); ++i) {
                if (all_[i].label == selected_) {
                    selectedAll_ = static_cast<int>(i);
                    break;
                }
            }
            if (selectedAll_ < 0) {
                selected_.clear();   // gone after a source switch
            } else {
                for (std::size_t i = 0; i < filtered_.size(); ++i) {
                    if (filtered_[i] == static_cast<std::size_t>(selectedAll_)) {
                        selectedIndex_ = static_cast<int>(i);
                        break;
                    }
                }
            }
        }
    }

    // ---------------------------------------------------------------- input
    bool ItemList::handleChar(std::uint32_t codepoint) {
        if (!enabled() || !open_ || !searchFocused_ || codepoint < 0x20 ||
            codepoint == 0x7F) {
            return false;
        }
        // The filter is compared against ASCII identifiers, so a non-ASCII
        // character can never match; keep only ASCII and drop the rest instead of
        // inserting bytes that would silently break the match.
        if (codepoint > 0x7E) return true;
        if (filter_.size() < 64) {
            filter_.push_back(static_cast<char>(codepoint));
            applyFilter();
        }
        return true;
    }

    bool ItemList::handleKey(int vk) {
        if (!enabled() || !open_) return false;

        // Insert is the ClickGui's toggle and must ALWAYS reach it, even while
        // the search box has focus (that is the one key the search box does not
        // swallow).
        if (vk == VK_INSERT) return false;

        // Esc: the first press leaves the search box, the second closes the
        // window (the search box uses Esc to drop focus, as it always has).
        if (vk == VK_ESCAPE) {
            if (searchFocused_) {
                searchFocused_ = false;
                return true;
            }
            closeNow();
            return true;
        }

        // Keyboard scrolling is ROW based and works without focusing the box.
        if (vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR || vk == VK_NEXT) {
            int step = 1;
            if (vk == VK_PRIOR || vk == VK_NEXT) step = visibleRows();
            if (vk == VK_UP || vk == VK_PRIOR) step = -step;
            scroll_ = std::clamp(scroll_ + step, 0, maxScroll());
            return true;
        }

        // ---- LIVE icon tuning while the grid is visible -------------------
        //
        // The ClickGui cannot be used for this: the two windows are mutually
        // exclusive, so tuning there would mean closing the grid after every
        // click. These keys change the value and the grid redraws in the same
        // frame (ItemStacks are cached, so the change is instant):
        //     [ / ]   icon size
        //     ; / '   horizontal offset
        //     , / .   vertical offset
        switch (vk) {
            case VK_OEM_4: case VK_OEM_6:
                iconScale_ = std::clamp(iconScale_ + (vk == VK_OEM_6 ? 0.05f : -0.05f),
                                        0.3f, 2.0f);
                logIconTuning();
                return true;
            case VK_OEM_1: case VK_OEM_7:
                iconOffsetX_ = std::clamp(
                    iconOffsetX_ + (vk == VK_OEM_7 ? 0.5f : -0.5f), -12.0f, 12.0f);
                logIconTuning();
                return true;
            case VK_OEM_COMMA: case VK_OEM_PERIOD:
                iconOffsetY_ = std::clamp(
                    iconOffsetY_ + (vk == VK_OEM_PERIOD ? 0.5f : -0.5f), -12.0f, 12.0f);
                logIconTuning();
                return true;
            default: break;
        }

        if (!searchFocused_) return false;
        if (vk == VK_RETURN) {
            searchFocused_ = false;
            return true;
        }
        if (vk == VK_BACK) {
            if (!filter_.empty()) filter_.pop_back();
            applyFilter();
            return true;
        }
        if (vk == VK_DELETE) {
            filter_.clear();
            applyFilter();
            return true;
        }
        // Printable characters arrive through handleChar() (the character
        // queue fed by the keyboard hook, which knows the layout and Shift).
        // Do NOT also insert an ASCII translation of the virtual key here:
        // drainKeyEvents() and drainCharEvents() both run every frame, so
        // inserting in both places typed every character twice
        // ("dia" -> "ddiiaa").
        //
        // While the search box has focus every remaining key is swallowed so
        // keybinds do not fire while the user is typing an item name.
        return true;
    }

    // ----------------------------------------------------------------- give
    void ItemList::giveSelected() {
        const Entry* entry = selectedEntry();
        if (!entry) {
            commands::say("§e[Moonlit] セルを選択してください");
            return;
        }
        // THE give PATH. Never call the ItemStack code inline from this
        // (game-thread) callback: it froze the game. `enqueueGive` hands the exact
        // variant (id + aux + tag) to the worker loop, where the same SNBT path
        // the chat uses applies it.
        //
        // The variant's full NBT is serialized HERE, on demand: the game's
        // serializer costs ~65 ms per call, and doing it for every tagged entry
        // during the list build cost 11.4 s of a 14 s build. `tagSnbtAt`
        // re-validates the list identity first, so a rebuilt list yields "no tag"
        // instead of a stale pointer.
        std::string tagSnbt;
        if (entry->hasTag && sourceIsCreative_ && cachedRegistry_) {
            const creative::Identity expected{variantsOwner_, variantsBegin_, variantsEnd_};
            tagSnbt = creative::tagSnbtAt(cachedRegistry_, expected, entry->index);
        }
        const int giveCount = giveCountFor(entry->item);
        commands::enqueueGive(entry->id, static_cast<int>(entry->aux), tagSnbt,
                              giveCount);
        giveFlash_ = "✔ " + entry->label + " x" +
                     std::to_string(giveCount) + " を give";
        giveFlashUntil_ = GetTickCount64() + 1500;
        log::info("ItemList: give を要求 {} x{} aux={} tag={} (enqueueGive 経由)", entry->id,
                  giveCount,
                  static_cast<int>(entry->aux), tagSnbt.empty() ? "no" : "yes");
    }

    // -------------------------------------------------------------- drawing
    void ItemList::drawGrid() {
        using namespace draw;
        const auto vs = virtualScreen();
        const auto L = computeLayout(vs);
        const auto& in = gameinput::state();

        if (!loaded_) {
            text(Rect{L.grid.x + 4.0f, L.grid.y, L.grid.w - 8.0f, kCell * 2.0f},
                 "ItemRegistry を待っています。ワールドに入ってください。", kDim,
                 kTextSize, Align::Left, false);
            return;
        }

        const int cols = L.cols;
        const int rows = visibleRows();
        const int count = static_cast<int>(filtered_.size());
        if (count <= 0 || cols <= 0 || rows <= 0) return;

        // One background fill instead of one per cell. On Education the old
        // 392-fill loop dropped the game to ~42 fps; the cells are all the same
        // colour anyway, so the only per-cell work left is hover/selection.
        const int first = scroll_ * cols;
        const int remaining = count - first;
        const int usedRows = std::min(rows, (remaining + cols - 1) / cols);
        if (usedRows > 0) {
            fillRect(Rect{L.grid.x, L.grid.y, static_cast<float>(cols) * kCell,
                          static_cast<float>(usedRows) * kCell}, kRow);
        }

        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const int idx = (scroll_ + r) * cols + c;
                if (idx >= count) return;
                const Rect cell{L.grid.x + static_cast<float>(c) * kCell,
                                L.grid.y + static_cast<float>(r) * kCell, kCell, kCell};
                const Rect body{cell.x + 1.0f, cell.y + 1.0f, kCell - 2.0f, kCell - 2.0f};
                const bool hover = body.contains(in.mouseX, in.mouseY);
                if (idx == selectedIndex_) {
                    fillRoundedRect(body, kSel, uikit::kRadiusControl);
                } else if (hover) {
                    fillRoundedRect(body, kHover, uikit::kRadiusControl);
                }
            }
        }
    }

    void ItemList::drawIcons() {
        const auto& flags = mc::flags::get();
        if (flags.itemIcon == 0) return;
        const auto vs = draw::virtualScreen();
        const auto L = computeLayout(vs);
        // Centre the renderer's natural box inside the 22 px cell.
        const float inset = (kCell - kIconBox) * 0.5f;

        if (flags.itemIcon == 1) {
            // STAGE 1 PROBE: exactly ONE known block, at a fixed position (the
            // first cell). A live check can then separate "the coordinates or the
            // flush timing are wrong" from "the grid is wrong".
            const Entry* stone = nullptr;
            for (const auto& e : all_) {
                if (e.id == "minecraft:stone") {
                    stone = &e;
                    break;
                }
            }
            if (!stone || !stone->item) {
                // Only complain once the registry has actually been read: before
                // that an empty list is the normal state, not a missing stone.
                if (loaded_ && !stoneMissingLogged_) {
                    stoneMissingLogged_ = true;
                    log::warn("ItemList: itemicon=1 の検証対象 minecraft:stone が"
                              "レジストリにありません (item={})",
                              stone ? "null" : "entryなし");
                }
                return;
            }
            draw::item(L.grid.x + inset + iconOffsetX_, L.grid.y + inset + iconOffsetY_,
                       stone->item, mc::creative_ui::iconAuxFor(stone->id, stone->aux),
                       iconScale_);
            return;
        }

        // STAGE 2: every visible cell. `Entry::item == nullptr` cells stay empty;
        // the name tooltip and click-give do not depend on the icon. Icons use
        // the synthetic cached ItemStack only (see draw_game.cpp).
        const int cols = L.cols;
        const int rows = visibleRows();
        const int count = static_cast<int>(filtered_.size());
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const int idx = (scroll_ + r) * cols + c;
                if (idx >= count) return;
                const Entry& e = all_[filtered_[static_cast<std::size_t>(idx)]];
                if (!e.item) continue;
                draw::item(L.grid.x + static_cast<float>(c) * kCell + inset + iconOffsetX_,
                           L.grid.y + static_cast<float>(r) * kCell + inset + iconOffsetY_,
                           e.item, mc::creative_ui::iconAuxFor(e.id, e.aux), iconScale_);
            }
        }
    }

    void ItemList::drawTooltip(const Entry& entry) {
        using namespace draw;
        const auto vs = virtualScreen();
        const auto& in = gameinput::state();
        const float pad = 4.0f;
        // The LABEL carries the variant suffix, so a tooltip over a "wool (aux=14)"
        // cell says which variant it is.
        const float w = measureText(entry.label, kTextSize) + pad * 2.0f;
        const float h = lineHeight(kTextSize) + pad * 2.0f;
        float x = in.mouseX + 12.0f;
        float y = in.mouseY + 14.0f;
        // Keep it on screen: push it to the other side of the cursor at the edge
        // (the ClickGui's drawTooltip uses the same idea).
        if (x + w > vs.w - 2.0f) x = std::max(2.0f, in.mouseX - w - 6.0f);
        if (y + h > vs.h - 2.0f) y = std::max(2.0f, in.mouseY - h - 6.0f);
        x = std::clamp(x, 2.0f, std::max(2.0f, vs.w - w - 2.0f));
        y = std::clamp(y, 2.0f, std::max(2.0f, vs.h - h - 2.0f));

        fillRoundedRectOverlay(Rect{x, y, w, h}, kBorder, uikit::kRadiusRow);
        fillRoundedRectOverlay(Rect{x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f},
                               Color::rgba(0x101418FF), uikit::kRadiusRow - 1.0f);
        text(Rect{x + pad, y + pad, w - pad * 2.0f, h - pad * 2.0f}, entry.label, kText,
             kTextSize, Align::Left, false);
    }

    void ItemList::drawPanel() {
        using namespace draw;
        const auto vs = virtualScreen();
        const auto L = computeLayout(vs);
        const auto& in = gameinput::state();

        // Mock chrome (ui_common): rounded panel, title strip with
        // top corners only, accent rule under the title.
        uikit::roundedBox(L.panel, kPanel, kBorder, 1.0f, uikit::kRadiusPanel);

        // ---- title bar: "Items (n)" + close button
        fillRoundedRect(Rect{L.title.x + 1.0f, L.title.y + 1.0f,
                             L.title.w - 2.0f, L.title.h - 1.0f},
                        kTitle, uikit::kRadiusPanel - 1.0f, Corners::Top);
        fillRect(Rect{L.title.x + 1.0f, L.title.bottom() - 1.0f,
                      L.title.w - 2.0f, 1.0f},
                 kAccent);
        text(Rect{L.title.x + 4.0f, L.title.y, L.title.w - kCloseW - 6.0f, L.title.h},
             std::format("Items ({})", loaded_ ? all_.size() : 0), kText, kTitleSize,
             Align::Left, false);
        // Live tuning readout: it is the only place the numbers can be seen while
        // the grid is on screen.
        text(Rect{L.title.x + L.title.w - kCloseW - 150.0f, L.title.y, 144.0f, L.title.h},
             std::format("icon {:.2f}  ({:.1f},{:.1f})", iconScale_, iconOffsetX_,
                         iconOffsetY_),
             kDim, kTextSize, Align::Right, false);
        const bool closeHover = L.close.contains(in.mouseX, in.mouseY);
        if (closeHover) fillRoundedRect(L.close, kHover, uikit::kRadiusControl);
        text(L.close, "x", closeHover ? kText : kDim, kTitleSize, Align::Center, false);

        // ---- search box
        uikit::roundedBox(L.search, kField,
                       searchFocused_ ? kAccent : kBorder, 1.0f,
                       uikit::kRadiusControl);
        // The text is inset from the border: drawing it in the full field made the
        // glyphs touch the frame ("ボックスと文字がちょっとずれてる").
        const Rect searchText{L.search.x + 4.0f, L.search.y, L.search.w - 8.0f,
                             L.search.h};
        if (filter_.empty() && !searchFocused_) {
            text(searchText, "search item...", kDim, kTextSize, Align::Left, false);
        } else {
            text(searchText, filter_ + (searchFocused_ ? "_" : ""), kText, kTextSize,
                 Align::Left, false);
        }

        // ---- source toggle: creative list (every variant) vs plain registry
        uikit::roundedBox(L.toggle, kField, showVariants_ ? kAccent : kBorder,
                       1.0f, uikit::kRadiusControl);
        const Rect check{L.toggle.x + 4.0f, L.toggle.y + (kSearchH - 10.0f) * 0.5f,
                         10.0f, 10.0f};
        strokeRect(check, showVariants_ ? kAccent : kBorder, 1.0f);
        if (showVariants_) {
            fillRect(Rect{check.x + 2.0f, check.y + 2.0f, 6.0f, 6.0f}, kAccent);
        }
        text(Rect{check.right() + 4.0f, L.toggle.y, L.toggle.w - 20.0f, L.toggle.h},
             "All variants", showVariants_ ? kText : kDim, kTextSize, Align::Left, false);

        // ---- grid (backgrounds/selection), then icons on top of them
        drawGrid();
        drawIcons();

        // ---- scrollbar (only when the grid scrolls at all)
        const int maxS = maxScroll();
        const int rows = visibleRows();
        if (maxS > 0) {
            const float trackX = L.grid.right() + 1.0f;
            const float trackTop = L.grid.y;
            const float trackH = L.grid.h;
            fillRect(Rect{trackX, trackTop, 4.0f, trackH}, Color::rgba(0x0A0C10FF));
            const float frac = static_cast<float>(rows) /
                               static_cast<float>(rows + maxS);
            const float thumbH = std::max(12.0f, trackH * frac);
            const float thumbY =
                trackTop + (trackH - thumbH) * (static_cast<float>(scroll_) /
                                                static_cast<float>(maxS));
            fillRoundedRect(Rect{trackX, thumbY, 4.0f, thumbH}, kAccent, 2.0f);
        }

        // ---- footer: the selected variant, the give limits, and WHERE the list
        //      came from (a silent fallback would look like "variants are gone").
        fillRoundedRect(L.footer, kTitle, uikit::kRadiusControl);
        // Give feedback: clicking used to be silent, so there was no way to tell
        // whether the item had been handed to the inventory. The flash names what
        // was given for 1.5 s and sits where the player is looking.
        const bool flashOn =
            !giveFlash_.empty() && GetTickCount64() < giveFlashUntil_;
        const std::string first =
            flashOn ? giveFlash_
                    : (selected_.empty() ? std::string("Selected: none")
                                         : ("Selected: " + selected_ + "  (click to give)"));
        text(Rect{L.footer.x + 4.0f, L.footer.y, L.footer.w - 8.0f, L.footer.h / 2.0f},
             first, flashOn ? kAccent : (selected_.empty() ? kDim : kText), kTextSize,
             Align::Left, false);
        std::string limits = "give: to empty slot (held if full)";
        if (sourceIsCreative_) {
            limits += " / aux/tag supported";
        } else {
            limits += " / Damage=0";
        }
        if (variantsFallback_) limits += "  *no creative list, normal list";
        text(Rect{L.footer.x + 4.0f, L.footer.y + L.footer.h / 2.0f,
                  L.footer.w - 8.0f, L.footer.h / 2.0f},
             limits, variantsFallback_ ? kAccent : kDim, kTextSize - 1.0f,
             Align::Left, false);
    }

    // One log line per change: these are the numbers to bake in as defaults once
    // the live tuning is done.
    void ItemList::logIconTuning() const {
        log::info("ItemList: icon scale={:.2f} offset=({:.1f},{:.1f})", iconScale_,
                  iconOffsetX_, iconOffsetY_);
    }

    void ItemList::syncScrollToSelection() {
        if (selectedIndex_ < 0) return;
        const int cols = columns();
        if (cols <= 0) return;
        const int row = selectedIndex_ / cols;
        const int rows = visibleRows();
        if (row < scroll_) {
            scroll_ = row;
        } else if (row >= scroll_ + rows) {
            scroll_ = row - rows + 1;
        }
        scroll_ = std::clamp(scroll_, 0, maxScroll());
    }

    void ItemList::onRenderPost() {
        // The worker thread's request is applied HERE, on the render thread, in
        // every frame -- including one where the feature is off, so a queued
        // close can never be left pending.
        applyRequest();
        if (!enabled()) {
            if (open_) closeNow();
            return;
        }
        if (!open_) return;

        // Retry the registry lookup on a timer instead of every frame.
        if (!loaded_) {
            reloadTimer_ -= 1.0f / 60.0f;
            if (reloadTimer_ <= 0.0f) {
                reloadTimer_ = 2.0f;
                refresh();
            }
        } else {
            // Cheap check so a world change is noticed without walking the map.
            refresh();
        }

        const auto vs = draw::virtualScreen();
        const auto L = computeLayout(vs);
        if (!L.usable) return;

        // Paint first, then consume input (the drawing knows hover).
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
            if (L.toggle.contains(mx, my)) {
                gameinput::consumeLeftClick();
                searchFocused_ = false;
                toggleVariants();
            } else if (L.search.contains(mx, my)) {
                gameinput::consumeLeftClick();
                searchFocused_ = true;
            } else if (insidePanel) {
                gameinput::consumeLeftClick();
                searchFocused_ = false;
                const int idx = indexAt(mx, my);
                if (idx >= 0) {
                    selectedIndex_ = idx;
                    selectedAll_ = static_cast<int>(filtered_[static_cast<std::size_t>(idx)]);
                    selected_ = all_[static_cast<std::size_t>(selectedAll_)].label;
                    syncScrollToSelection();
                    log::info("ItemList: 選択 {}", selected_);
                    giveSelected();
                } else if (maxScroll() > 0 &&
                           mx >= L.panel.right() - kPad - kSbW) {
                    draggingScrollbar_ = true;
                }
            }
        }

        // Scrollbar drag (the thumb position is recomputed from the row count).
        if (draggingScrollbar_) {
            if (!in.leftDown) {
                draggingScrollbar_ = false;
            } else if (maxScroll() > 0) {
                const int rows = visibleRows();
                const float trackH = L.grid.h;
                const float frac = static_cast<float>(rows) /
                                   static_cast<float>(rows + maxScroll());
                const float thumbH = std::max(12.0f, trackH * frac);
                const float t = std::clamp((my - L.grid.y - thumbH / 2.0f) /
                                               std::max(1.0f, trackH - thumbH),
                                           0.0f, 1.0f);
                scroll_ = static_cast<int>(t * static_cast<float>(maxScroll()) + 0.5f);
            }
        }

        // Wheel: one notch = 3 rows (unchanged), in ROW units now.
        const float wheel = gameinput::wheelAvailable();
        if (wheel != 0.0f && insidePanel) {
            gameinput::consumeWheel();
            scroll_ -= static_cast<int>(wheel > 0.0f ? 3 : -3);
            scroll_ = std::clamp(scroll_, 0, maxScroll());
        }

        // Tooltip last: it is the topmost thing the user can see.
        if (loaded_) {
            const int idx = indexAt(mx, my);
            if (idx >= 0 && idx < static_cast<int>(filtered_.size())) {
                drawTooltip(all_[filtered_[static_cast<std::size_t>(idx)]]);
            }
        }

        // Fallback cursor: drawn ONLY while the game still has the mouse captured
        // (the release did not happen). Once the OS cursor is visible this must
        // stay off, or the user sees two cursors.
        if (in.valid && !renderbridge::cursorReleased()) {
            constexpr float k = 5.0f;
            draw::fillRect(draw::Rect{mx - k, my, k * 2.0f, 1.0f},
                           draw::Color::rgba(0xFFFFFFFF));
            draw::fillRect(draw::Rect{mx, my - k, 1.0f, k * 2.0f},
                           draw::Color::rgba(0xFFFFFFFF));
        }
    }

} // namespace mc::modules
