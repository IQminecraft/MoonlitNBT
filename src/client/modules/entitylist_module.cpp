//
// Moonlit Client - Entities UI (independent window, identifier list)
//
#include "entitylist_module.hpp"

#include "../../core/heap.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../../core/msvc_string.hpp"
#include "../commands.hpp"
#include "../draw/draw.hpp"
#include "../game.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"
#include "../instance.hpp"
#include "../itemreg.hpp"
#include "../player.hpp"
#include "clickgui.hpp"
#include "ui_common.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "blocknbtkeys_module.hpp"
#include "nbtkeys_module.hpp"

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
        constexpr float kSearchH   = 17.0f;
        constexpr float kRowH      = 18.0f;
        constexpr float kPad       = 4.0f;
        constexpr float kSbW       = 6.0f;
        constexpr float kFooterH   = 26.0f;
        constexpr float kCloseW    = 18.0f;
        constexpr float kIconBox   = 16.0f;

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
        constexpr draw::Color kBad    = draw::Color::rgba(0xE57373FF);

        EntityList* g_instance = nullptr;

        std::string lower(std::string s) {
            for (auto& c : s) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return s;
        }

        struct Layout {
            draw::Rect panel;
            draw::Rect title;
            draw::Rect close;
            draw::Rect search;
            draw::Rect list;
            draw::Rect footer;
            int        rows{1};
            bool       usable{false};
        };

        [[nodiscard]] Layout computeLayout(const draw::Size& vs) {
            Layout L;
            if (vs.w <= 1.0f || vs.h <= 1.0f) return L;
            L.usable = true;

            float w = std::min(vs.w * 0.45f, 420.0f);
            w = std::max(w, 200.0f);
            w = std::min(w, std::max(160.0f, vs.w - 8.0f));
            float h = std::min(vs.h * 0.80f, 420.0f);
            h = std::max(h, 160.0f);
            h = std::min(h, std::max(120.0f, vs.h - 12.0f));

            const float x = std::max(0.0f, (vs.w - w) * 0.5f);
            const float y = std::max(0.0f, (vs.h - h) * 0.5f);

            L.panel  = draw::Rect{x, y, w, h};
            L.title  = draw::Rect{x, y, w, kTitleH};
            L.close  = draw::Rect{x + w - kCloseW, y, kCloseW, kTitleH};
            L.search = draw::Rect{x + kPad, y + kTitleH + 2.0f,
                                  w - 2.0f * kPad, kSearchH};
            const float listTop = L.search.bottom() + 3.0f;
            const float listBottom = y + h - kFooterH;
            const float listH = std::max(kRowH, listBottom - listTop);
            L.list = draw::Rect{x + kPad, listTop, w - 2.0f * kPad - kSbW, listH};
            L.rows = std::max(1, static_cast<int>(listH / kRowH));
            L.footer = draw::Rect{x + kPad, y + h - kFooterH + 2.0f,
                                  w - 2.0f * kPad, kFooterH - 4.0f};
            return L;
        }

        [[nodiscard]] void* readPtr(const void* base, std::ptrdiff_t off) {
            void* v = nullptr;
            if (!base) return nullptr;
            const auto* p = static_cast<const std::uint8_t*>(base) + off;
            if (!mem::safeRead(p, &v, sizeof(v))) return nullptr;
            return v;
        }

        // Identifier shape check: a walk that does not produce
        // identifier-looking keys is refused instead of displayed (wrong
        // offsets = empty list, never garbage).
        [[nodiscard]] bool looksLikeIdentifier(const std::string& s) {
            if (s.size() < 3 || s.size() > 128) return false;
            bool colon = false;
            for (const char c : s) {
                const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                                c == '_' || c == ':' || c == '.' || c == '-' ||
                                c == '/';
                if (!ok) return false;
                if (c == ':') colon = true;
            }
            return colon;
        }

        // Level -> entity factory, or nullptr when not in a world (or on a
        // build whose spawn entry is unpinned: enumeration stays off
        // there entirely, it does not walk guessed offsets). Offsets come
        // from the profile; Education resolves the factory through the
        // Level vtable getter because its member offset is unpinned.
        [[nodiscard]] void* entityFactory() {
            const auto& profile = game::P();
            if (!profile.entitySpawn) return nullptr;
            void* player = instance::localPlayer();
            if (!player) player = player::authoritativePlayer();
            if (!player) return nullptr;
            void* level = readPtr(player, profile.entity.actorLevel);
            if (!level) return nullptr;
            return game::entityFactory(level, profile);
        }

        // Alias target for display / summonable resolution, read per the
        // profile's storage kind. Anything that does not read back as an
        // identifier-shaped string yields "" (no target shown) rather
        // than garbage. Preview stores an ActorDefinitionIdentifier whose
        // inner string offset is unpinned, so a few candidate offsets are
        // strict-read and shape-checked; enumerate() additionally drops
        // a Preview target that is not itself in the map.
        [[nodiscard]] std::string readAliasTarget(const std::uint8_t* node) {
            const auto& e = game::P().entity;
            std::string target;
            if (e.aliasTargetKind == game::AliasTargetKind::Identifier) {
                for (const std::ptrdiff_t inner :
                     {std::ptrdiff_t{0x00}, std::ptrdiff_t{0x08},
                      std::ptrdiff_t{0x10}, std::ptrdiff_t{0x20}}) {
                    if (msvc::read(node + e.aliasTarget + inner, &target,
                                   /*strict=*/true) &&
                        looksLikeIdentifier(target)) {
                        return target;
                    }
                    target.clear();
                }
                return {};
            }
            // OptionalString (71: value first, tag after) and PlainString
            // (Education) both start with the MSVC string itself. The
            // target may be a bare name without a namespace colon, so
            // only the character set / length are checked here.
            if (!msvc::read(node + e.aliasTarget, &target) ||
                target.size() < 3 || target.size() > 128) {
                return {};
            }
            for (const char c : target) {
                const bool ok = (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '_' ||
                                c == ':' || c == '.' || c == '-' || c == '/';
                if (!ok) return {};
            }
            return target;
        }

    } // namespace

    EntityList::EntityList()
        : IModule("EntityList", Category::World,
                  "全エンティティ種類を一覧表示します。生成できない種類も"
                  "灰色で表示され、クリックで生成本体を直接呼んで"
                  "プレイヤーの隣に生成します。") {
        // Same dispatcher gate as ItemList: the request slot is consumed in
        // onRenderPost, which must run even while the feature is off.
        setDispatchWhenDisabled(true);
        // The definition map lives on the world's Level: greyed out on the menu.
        setRequiresWorld(true);
        // Button, not a toggle: no ON/OFF row, `enabled` is not persisted.
        setPressToOpen(true);
        g_instance = this;
    }

    EntityList* EntityList::instance() { return g_instance; }

    // ------------------------------------------------------------- requests
    void EntityList::requestOpen(std::string filter) {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Open;
        pending_.filter = std::move(filter);
    }

    void EntityList::requestClose() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Close;
        pending_.filter.clear();
    }

    void EntityList::requestToggle(std::string filter) {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Toggle;
        pending_.filter = std::move(filter);
    }

    void EntityList::applyRequest() {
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
                    log::warn("EntityList: 機能が無効のため UI を開けません");
                    break;
                }
                openNow(std::move(req.filter));
                break;
            case Request::Kind::Close: closeNow(); break;
            case Request::Kind::Toggle:
                if (open_) {
                    closeNow();
                } else if (!enabled()) {
                    log::warn("EntityList: 機能が無効のため UI を開けません");
                } else {
                    openNow(std::move(req.filter));
                }
                break;
        }
    }

    void EntityList::onEnable() {
        log::info("EntityList: 機能を有効化 (ウィンドウは閉じたまま)");
    }

    void EntityList::onDisable() {
        if (open_) closeNow();
    }

    void EntityList::openNow(std::string filter) {
        filter_ = lower(std::move(filter));
        searchFocused_ = false;
        draggingScrollbar_ = false;
        scroll_ = 0;
        selectedIndex_ = -1;
        applyFilter();
        // Mutually exclusive with the ClickGui and the Items window.
        if (auto* gui = ClickGui::instance(); gui && gui->isOpen()) {
            gui->setEnabled(false);
        }
        if (auto* items = ItemList::instance(); items && items->isOpen()) {
            items->requestClose();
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
        log::info("EntityList: UI を開きます (filter='{}', {} 件キャッシュ済み)",
                  filter_, all_.size());
    }

    void EntityList::closeNow() {
        if (!open_) return;
        open_ = false;
        searchFocused_ = false;
        draggingScrollbar_ = false;
        log::info("EntityList: UI を閉じました");
    }

    // ------------------------------------------------------------- geometry
    int EntityList::visibleRows() const {
        return computeLayout(draw::virtualScreen()).rows;
    }

    int EntityList::maxScroll() const {
        return std::max(0, static_cast<int>(filtered_.size()) - visibleRows());
    }

    int EntityList::indexAt(float mx, float my) const {
        const auto L = computeLayout(draw::virtualScreen());
        if (!L.list.contains(mx, my)) return -1;
        const int r = static_cast<int>((my - L.list.y) / kRowH);
        if (r < 0 || r >= L.rows) return -1;
        const int idx = scroll_ + r;
        if (idx < 0 || idx >= static_cast<int>(filtered_.size())) return -1;
        return idx;
    }

    const EntityList::Entry* EntityList::selectedEntry() const {
        if (selectedAll_ < 0 || selectedAll_ >= static_cast<int>(all_.size())) {
            return nullptr;
        }
        return &all_[static_cast<std::size_t>(selectedAll_)];
    }

    // ----------------------------------------------------------------- data
    void EntityList::refresh() {
        // Unpinned build: never enumerate or re-walk (the timer would
        // otherwise retry guessed offsets every 2 s).
        if (!game::P().entitySpawn) return;
        void* factory = entityFactory();
        if (loaded_ && factory && factory != cachedFactory_) {
            log::info("EntityList: ワールドが変わったため再取得します ({:p} -> {:p})",
                      cachedFactory_, factory);
            loaded_ = false;
            all_.clear();
            filtered_.clear();
            selected_.clear();
            selectedIndex_ = -1;
            selectedAll_ = -1;
            scroll_ = 0;
        }
        if (loaded_) return;
        if (!factory) return;   // not in a world yet; retry on the timer
        if (enumerate(factory)) {
            loaded_ = true;
            applyFilter();
        }
    }

    bool EntityList::enumerate(void* factory) {
        if (!game::P().entitySpawn) return false;
        const auto& e = game::P().entity;
        const auto* factoryBytes = static_cast<const std::uint8_t*>(factory);
        void* head = nullptr;
        if (!mem::safeRead(factoryBytes + e.factoryMapHead, &head,
                           sizeof(head)) ||
            !head) {
            log::warn("EntityList: 定義マップの番兵を読めません (factory={:p})",
                      factory);
            return false;
        }
        std::uint64_t size = 0;
        mem::safeRead(factoryBytes + e.factoryMapSize, &size, sizeof(size));
        // The element count only caps / cross-checks the walk. It is
        // layout inference on Education (+0x58), so an implausible count
        // is ignored instead of failing the enumeration.
        const bool sizeSane = size >= 10 && size <= 10000;
        const std::size_t cap = static_cast<std::size_t>(
            sizeSane ? size + 16 : 10000);

        std::vector<Entry> out;
        out.reserve(256);
        int rejected = 0;
        const auto* headBytes = static_cast<const std::uint8_t*>(head);
        const auto* node = headBytes;
        for (std::size_t i = 0; i < cap; ++i) {
            void* next = nullptr;
            if (!mem::safeRead(node, &next, sizeof(next)) || !next) break;
            node = static_cast<const std::uint8_t*>(next);
            if (node == headBytes) break;

            Entry entry;
            if (!msvc::read(node + e.nodeKey, &entry.id) ||
                !looksLikeIdentifier(entry.id)) {
                ++rejected;
                continue;
            }
            void* fn = nullptr;
            mem::safeRead(node + e.nodeSpawnFn, &fn, sizeof(fn));
            entry.summonable = fn != nullptr && mem::inMainModule(fn);
            // minecraft:agent has no factory fn in the node, but the
            // spawn core special-cases its type into the agent path
            // (spawner required); commands::spawnNow passes the
            // ServerPlayer as spawner for it. Show it as spawnable.
            if (entry.id == "minecraft:agent") entry.summonable = true;
            std::uint8_t aliasFlag = 0;
            mem::safeRead(node + e.nodeAliasFlag, &aliasFlag,
                          sizeof(aliasFlag));
            entry.alias = aliasFlag == 1;
            if (entry.alias) entry.aliasTarget = readAliasTarget(node);
            std::int32_t numeric = 0;
            mem::safeRead(node + e.nodeNumericId, &numeric, sizeof(numeric));
            entry.numericId = numeric;
            out.push_back(std::move(entry));
        }

        // Validation gate: on a build where these offsets are wrong the walk
        // produces garbage keys. Refuse anything that does not look like a
        // real definition map instead of showing it.
        if (out.size() < 10 || rejected > static_cast<int>(out.size())) {
            log::warn("EntityList: 定義マップとして検証できません "
                      "(採用 {} 件 / 棄却 {} 件 / size={})。このビルドでは未対応の"
                      "可能性があります",
                      out.size(), rejected, size);
            return false;
        }
        // Count cross-check, warning only: the shape gate above is the
        // verdict, and the size field itself is inferred on Education.
        if (sizeSane &&
            size != out.size() + static_cast<std::size_t>(rejected)) {
            log::warn("EntityList: 定義マップ件数が一致しません "
                      "(size={} / 採用 {} 件 / 棄却 {} 件)。形状検証を優先して"
                      "採用します",
                      size, out.size(), rejected);
        }
        // Preview alias targets come from candidate reads inside an
        // identifier; keep only targets that are themselves definitions
        // in this map, so a misread never shows as a transition target.
        if (e.aliasTargetKind == game::AliasTargetKind::Identifier) {
            for (auto& entry : out) {
                if (entry.aliasTarget.empty()) continue;
                const bool known = std::any_of(
                    out.begin(), out.end(), [&](const Entry& t) {
                        return t.id == entry.aliasTarget;
                    });
                if (!known) entry.aliasTarget.clear();
            }
        }

        // Alias nodes carry no factory function of their own, but the
        // spawn core re-looks-up the alias target -- so an alias whose
        // target has a factory function IS spawnable. Resolve that here
        // so the colour/label matches what a click will actually do.
        for (auto& e : out) {
            if (e.summonable || !e.alias) continue;
            if (e.aliasTarget.empty()) {
                // Preview identifier target unread: the spawn core still
                // resolves the alias itself, so let the click through and
                // let the core decide instead of greying it out here.
                if (game::P().entity.aliasTargetKind ==
                    game::AliasTargetKind::Identifier) {
                    e.summonable = true;
                }
                continue;
            }
            for (const auto& t : out) {
                if (t.id == e.aliasTarget && t.summonable) {
                    e.summonable = true;
                    break;
                }
            }
        }

        std::sort(out.begin(), out.end(),
                  [](const Entry& a, const Entry& b) { return a.id < b.id; });
        int summonable = 0;
        int aliases = 0;
        for (const auto& e : out) {
            if (e.summonable) ++summonable;
            if (e.alias) ++aliases;
        }
        all_ = std::move(out);
        cachedFactory_ = factory;
        log::info("EntityList: {} 種を列挙しました (生成可 {} / 不可 {} / "
                  "エイリアス {} / factory={:p})",
                  all_.size(), summonable,
                  static_cast<int>(all_.size()) - summonable, aliases, factory);

        // Spawn-egg icon source, resolved once per list build. The egg's aux
        // is the entity numeric id (unverified mapping; a wrong aux only
        // changes the egg colours, never the summon itself).
        if (!spawnEggLookedUp_) {
            spawnEggLookedUp_ = true;
            for (auto& item : itemreg::enumerate()) {
                if (item.name == "minecraft:spawn_egg" && item.item) {
                    spawnEggItem_ = item.item;
                    break;
                }
            }
            log::info("EntityList: スポーンエッグアイコン {}",
                      spawnEggItem_ ? "あり" : "なし (id表示のみ)");
        }
        return true;
    }

    void EntityList::applyFilter() {
        const std::string needle = lower(filter_);
        filtered_.clear();
        for (std::size_t i = 0; i < all_.size(); ++i) {
            if (needle.empty() ||
                lower(all_[i].id).find(needle) != std::string::npos) {
                filtered_.push_back(i);
            }
        }
        scroll_ = 0;
        selectedIndex_ = -1;
        selectedAll_ = -1;
        if (!selected_.empty()) {
            for (std::size_t i = 0; i < all_.size(); ++i) {
                if (all_[i].id == selected_) {
                    selectedAll_ = static_cast<int>(i);
                    break;
                }
            }
            if (selectedAll_ < 0) {
                selected_.clear();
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
    bool EntityList::handleChar(std::uint32_t codepoint) {
        if (!enabled() || !open_ || !searchFocused_ || codepoint < 0x20 ||
            codepoint == 0x7F) {
            return false;
        }
        if (codepoint > 0x7E) return true;
        if (filter_.size() < 64) {
            filter_.push_back(static_cast<char>(codepoint));
            applyFilter();
        }
        return true;
    }

    bool EntityList::handleKey(int vk) {
        if (!enabled() || !open_) return false;
        if (vk == VK_INSERT) return false;
        if (vk == VK_ESCAPE) {
            if (searchFocused_) {
                searchFocused_ = false;
                return true;
            }
            closeNow();
            return true;
        }
        if (vk == VK_UP || vk == VK_DOWN || vk == VK_PRIOR || vk == VK_NEXT) {
            int step = 1;
            if (vk == VK_PRIOR || vk == VK_NEXT) step = visibleRows();
            if (vk == VK_UP || vk == VK_PRIOR) step = -step;
            scroll_ = std::clamp(scroll_ + step, 0, maxScroll());
            return true;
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
        return true;
    }

    // --------------------------------------------------------------- summon
    void EntityList::summonSelected() {
        const Entry* entry = selectedEntry();
        if (!entry) return;
        if (!entry->summonable) {
            // No factory function (and no alias target with one): the
            // spawn core itself returns failure for such a node, so a
            // direct call cannot create it either. Report, do not queue.
            flash_ = "✘ " + entry->id + " は生成できません";
            flashUntil_ = GetTickCount64() + 2000;
            log::info("EntityList: {} は生成関数が無いため生成不可",
                      entry->id);
            commands::say("§e[Moonlit] " + entry->id +
                          " は生成関数が無いため生成できない種類です");
            return;
        }
        // Direct spawn-core call on the worker thread (commands::drain);
        // no chat line, so no ChatScreen capture is needed any more.
        commands::enqueueSummon(entry->id);
        flash_ = "✔ Spawn: " + entry->id;
        flashUntil_ = GetTickCount64() + 1500;
        log::info("EntityList: 生成を要求 {} (直接生成)", entry->id);
    }

    // -------------------------------------------------------------- drawing
    void EntityList::drawPanel() {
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
        text(Rect{L.title.x + 4.0f, L.title.y, L.title.w - kCloseW - 6.0f, L.title.h},
             std::format("Entities ({})", loaded_ ? all_.size() : 0), kText,
             kTitleSize, Align::Left, false);
        const bool closeHover = L.close.contains(in.mouseX, in.mouseY);
        if (closeHover) fillRoundedRect(L.close, kHover, uikit::kRadiusControl);
        text(L.close, "x", closeHover ? kText : kDim, kTitleSize, Align::Center,
             false);

        uikit::roundedBox(L.search, kField,
                       searchFocused_ ? kAccent : kBorder, 1.0f,
                       uikit::kRadiusControl);
        const Rect searchText{L.search.x + 4.0f, L.search.y, L.search.w - 8.0f,
                              L.search.h};
        if (filter_.empty() && !searchFocused_) {
            text(searchText, "search entity...", kDim, kTextSize, Align::Left,
                 false);
        } else {
            text(searchText, filter_ + (searchFocused_ ? "_" : ""), kText,
                 kTextSize, Align::Left, false);
        }

        if (!loaded_) {
            text(Rect{L.list.x + 4.0f, L.list.y, L.list.w - 8.0f, kRowH * 2.0f},
                 "エンティティ定義を待っています。ワールドに入ってください。",
                 kDim, kTextSize, Align::Left, false);
        } else {
            const int count = static_cast<int>(filtered_.size());
            const int usedRows = std::min(L.rows, count - scroll_);
            if (usedRows > 0) {
                fillRect(Rect{L.list.x, L.list.y, L.list.w,
                              static_cast<float>(usedRows) * kRowH}, kRow);
            }
            for (int r = 0; r < L.rows; ++r) {
                const int idx = scroll_ + r;
                if (idx >= count) break;
                const Entry& e = all_[filtered_[static_cast<std::size_t>(idx)]];
                const Rect row{L.list.x, L.list.y + static_cast<float>(r) * kRowH,
                               L.list.w, kRowH};
                const bool hover = row.contains(in.mouseX, in.mouseY);
                if (idx == selectedIndex_) {
                    fillRoundedRect(row, kSel, uikit::kRadiusControl);
                } else if (hover) {
                    fillRoundedRect(row, kHover, uikit::kRadiusControl);
                }

                // Spawn-egg icon for spawnable types (aux = numeric id).
                float textX = row.x + 4.0f;
                if (spawnEggItem_ && e.summonable && e.numericId > 0 &&
                    e.numericId < 65536) {
                    item(row.x + 1.0f, row.y + (kRowH - kIconBox) * 0.5f,
                         spawnEggItem_,
                         static_cast<std::uint16_t>(e.numericId), 0.60f);
                    textX = row.x + kIconBox + 4.0f;
                }

                std::string label = e.id;
                if (e.alias && !e.aliasTarget.empty()) {
                    label += "  -> " + e.aliasTarget;
                }
                if (!e.summonable) label += "  (cannot spawn)";
                const Color color = !e.summonable ? kDim
                                    : e.alias     ? kAccent
                                                  : kText;
                text(Rect{textX, row.y, row.right() - textX - 4.0f, row.h}, label,
                     color, kTextSize, Align::Left, false);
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

        // Footer: selection / flash + legend.
        fillRoundedRect(L.footer, kTitle, uikit::kRadiusControl);
        const bool flashOn = !flash_.empty() && GetTickCount64() < flashUntil_;
        const Entry* sel = selectedEntry();
        const std::string first =
            flashOn ? flash_
                    : (sel ? ("Selected: " + sel->id +
                              (sel->summonable ? "  (click to spawn)"
                                               : "  (cannot spawn)"))
                           : std::string("Selected: none"));
        text(Rect{L.footer.x + 4.0f, L.footer.y, L.footer.w - 8.0f,
                  L.footer.h / 2.0f},
             first, flashOn ? kAccent : (sel ? kText : kDim), kTextSize,
             Align::Left, false);
        text(Rect{L.footer.x + 4.0f, L.footer.y + L.footer.h / 2.0f,
                  L.footer.w - 8.0f, L.footer.h / 2.0f},
             "White=spawnable / Grey=cannot / Blue=alias", kDim,
             kTextSize - 1.0f, Align::Left, false);
        (void)kBad;
    }

    void EntityList::onRenderPost() {
        applyRequest();
        if (!enabled()) {
            if (open_) closeNow();
            return;
        }
        if (!open_) return;

        if (!loaded_) {
            reloadTimer_ -= 1.0f / 60.0f;
            if (reloadTimer_ <= 0.0f) {
                reloadTimer_ = 2.0f;
                refresh();
            }
        } else {
            refresh();   // cheap factory-identity check for world changes
        }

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
            if (L.search.contains(mx, my)) {
                gameinput::consumeLeftClick();
                searchFocused_ = true;
            } else if (insidePanel) {
                gameinput::consumeLeftClick();
                searchFocused_ = false;
                const int idx = indexAt(mx, my);
                if (idx >= 0) {
                    selectedIndex_ = idx;
                    selectedAll_ =
                        static_cast<int>(filtered_[static_cast<std::size_t>(idx)]);
                    selected_ = all_[static_cast<std::size_t>(selectedAll_)].id;
                    log::info("EntityList: 選択 {}", selected_);
                    summonSelected();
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
