//
// Moonlit Client - NbtKeys UI (held item: valid NBT keys + current values)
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
        // tagToSnbt costs ~65 ms per call on this build: current values
        // are re-read at most this often, and only on identity change.
        constexpr std::uint64_t kRefreshThrottleMs = 350;
        // nameOf() revalidation cadence for an unchanged stack pointer
        // (the game can refill the same stack object in place).
        constexpr std::uint64_t kIdCheckMs = 500;
        constexpr std::size_t   kMaxCurrentEntries = 64;
        constexpr std::size_t   kMaxValueChars     = 160;

        constexpr draw::Color kPanel  = draw::Color::rgba(0x101418F2);
        constexpr draw::Color kTitle  = draw::Color::rgba(0x1D2B22F5);
        constexpr draw::Color kBorder = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kRow    = draw::Color::rgba(0x1A2028CC);
        constexpr draw::Color kHover  = draw::Color::rgba(0x26313EF0);
        constexpr draw::Color kSection = draw::Color::rgba(0x22392CF0);
        constexpr draw::Color kText   = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kDim    = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent = draw::Color::rgba(0x6FCF97FF);
        constexpr draw::Color kGood   = draw::Color::rgba(0x8CE99AFF);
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

        [[nodiscard]] std::string lower(std::string s) {
            for (auto& c : s) {
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            }
            return s;
        }

        [[nodiscard]] bool endsWith(const std::string& s, const char* suffix) {
            const std::size_t n = std::char_traits<char>::length(suffix);
            return s.size() >= n && s.compare(s.size() - n, n, suffix) == 0;
        }

        [[nodiscard]] bool contains(const std::string& s, const char* needle) {
            return s.find(needle) != std::string::npos;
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

        using CurrentValues =
            std::vector<std::pair<std::string, std::string>>;

        [[nodiscard]] const std::string* findCurrent(const CurrentValues& current,
                                                     const std::string& key) {
            for (const auto& [k, v] : current) {
                if (k == key) return &v;
            }
            return nullptr;
        }

    } // namespace

    // ------------------------------------------------------------ dictionary
    // One dictionary entry. `source` is the evidence grade shown in the UI:
    // Findings = confirmed by this project's measurements, Wiki = known
    // Bedrock item-NBT spec, Guess = inference to verify in game.
    struct KeyDef {
        const char* key;
        const char* type;
        const char* note;
        const char* snbt;  // clipboard template (whole compound)
        NbtKeys::Source source;
    };

    namespace {

        void addSection(std::vector<NbtKeys::Row>& rows, const char* title) {
            NbtKeys::Row row;
            row.header = true;
            row.key = title;
            rows.push_back(std::move(row));
        }

        void addNote(std::vector<NbtKeys::Row>& rows, std::string text,
                     NbtKeys::Source source) {
            NbtKeys::Row row;
            row.key = std::move(text);
            row.source = source;
            rows.push_back(std::move(row));
        }

        // Adds one dictionary key unless an earlier section already did
        // (e.g. customColor is both generic and a firework_star key).
        void addKey(std::vector<NbtKeys::Row>& rows,
                    std::vector<std::string>& seen,
                    const CurrentValues& current, const KeyDef& def) {
            if (std::find(seen.begin(), seen.end(), def.key) != seen.end()) {
                return;
            }
            seen.emplace_back(def.key);
            NbtKeys::Row row;
            row.key = def.key;
            row.type = def.type;
            row.note = def.note;
            row.snbt = def.snbt;
            row.source = def.source;
            if (const std::string* v = findCurrent(current, row.key)) {
                row.hasValue = true;
                row.value = *v;
            }
            rows.push_back(std::move(row));
        }

        void addGeneric(std::vector<NbtKeys::Row>& rows,
                        std::vector<std::string>& seen,
                        const CurrentValues& current, int aux) {
            using S = NbtKeys::Source;
            // Damage lives at the item root (= aux), not inside `tag`;
            // its "current value" is the aux shown in the header.
            addKey(rows, seen, current,
                   {"Damage", "Int", "耐久/データ値 (根=aux)",
                    "{Damage:0}", S::Findings});
            if (!rows.empty() && rows.back().key == "Damage") {
                rows.back().hasValue = true;
                rows.back().value = std::to_string(aux);
            }
            addKey(rows, seen, current,
                   {"display", "Compound", "Name / Lore",
                    "{display:{Name:\"名前\",Lore:[\"説明1\",\"説明2\"]}}",
                    S::Wiki});
            addKey(rows, seen, current,
                   {"ench", "List<Compound>", "エンチャント id/lvl (Short)",
                    "{ench:[{id:9s,lvl:5s}]}", S::Findings});
            addKey(rows, seen, current,
                   {"Unbreakable", "Byte", "壊れない",
                    "{Unbreakable:1b}", S::Wiki});
            addKey(rows, seen, current,
                   {"RepairCost", "Int", "金床コスト",
                    "{RepairCost:0}", S::Wiki});
            addKey(rows, seen, current,
                   {"minecraft:item_lock", "Byte", "1=スロット固定 2=インベントリ固定",
                    "{\"minecraft:item_lock\":1b}", S::Wiki});
            addKey(rows, seen, current,
                   {"minecraft:keep_on_death", "Byte", "死亡時保持",
                    "{\"minecraft:keep_on_death\":1b}", S::Wiki});
            addKey(rows, seen, current,
                   {"customColor", "Int", "染色色 (革防具等)",
                    "{customColor:16711680}", S::Wiki});
        }

        // Item-specific keys, matched broadly on the bare identifier.
        // Returns true when anything (key or note) was added.
        bool addSpecific(std::vector<NbtKeys::Row>& rows,
                         std::vector<std::string>& seen,
                         const CurrentValues& current, const std::string& bare) {
            using S = NbtKeys::Source;
            const std::size_t before = rows.size();
            const auto key = [&](const KeyDef& def) {
                addKey(rows, seen, current, def);
            };

            if (bare == "photo_item") {
                key({"photo_uuid", "Long", "必須。これが無いと写真にならない",
                     "{photo_uuid:2026121901l,photo_owner:1l,"
                     "photo_name:\"x.jpeg\"}",
                     S::Findings});
                key({"photo_owner", "Long", "所有者",
                     "{photo_uuid:2026121901l,photo_owner:1l,"
                     "photo_name:\"x.jpeg\"}",
                     S::Findings});
                key({"photo_name", "String", "ファイル名",
                     "{photo_uuid:2026121901l,photo_owner:1l,"
                     "photo_name:\"x.jpeg\"}",
                     S::Findings});
            }
            if (bare == "writable_book" || bare == "written_book") {
                key({"pages", "List<Compound>", "text / photoname",
                     "{pages:[{text:\"1ページ目\"}]}", S::Wiki});
            }
            if (bare == "written_book") {
                key({"title", "String", "題名", "{title:\"題名\"}", S::Wiki});
                key({"author", "String", "著者", "{author:\"著者\"}", S::Wiki});
                key({"xuid", "String", "著者XUID", "{xuid:\"0\"}", S::Wiki});
                key({"generation", "Int", "コピー世代 (0=原本)",
                     "{generation:0}", S::Wiki});
            }
            if (bare == "banner" || endsWith(bare, "_banner") ||
                bare == "shield") {
                key({"Base", "Int", "地色", "{Base:0}", S::Wiki});
                key({"Patterns", "List<Compound>", "Color / Pattern",
                     "{Patterns:[{Color:0,Pattern:\"bs\"}]}", S::Wiki});
                if (bare != "shield") {
                    key({"Type", "Int", "旗の種類?",
                         "{Type:0}", S::Guess});
                }
            }
            if (bare == "firework_rocket") {
                key({"Fireworks", "Compound", "Flight(Byte) / Explosions(List)",
                     "{Fireworks:{Flight:1b,Explosions:[{FireworkColor:"
                     "[I;16711680],FireworkFade:[I;255],"
                     "FireworkFlicker:0b,FireworkTrail:0b,"
                     "FireworkType:0b}]}}",
                     S::Findings});
            }
            if (bare == "firework_star") {
                key({"FireworksItem", "Compound", "星の色/形",
                     "{FireworksItem:{FireworkColor:[I;16711680],"
                     "FireworkFade:[I;255],FireworkFlicker:0b,"
                     "FireworkTrail:0b,FireworkType:0b}}",
                     S::Wiki});
                key({"customColor", "Int", "色", "{customColor:16711680}",
                     S::Wiki});
            }
            if (bare == "potion" || bare == "splash_potion" ||
                bare == "lingering_potion" || bare == "tipped_arrow") {
                key({"wasJustBrewed", "Byte", "醸造直後フラグ",
                     "{wasJustBrewed:1b}", S::Wiki});
                addNote(rows, "効果の種類は aux (Damage) で決まる", S::Wiki);
            }
            if (bare == "filled_map") {
                key({"map_uuid", "Long", "地図ID", "{map_uuid:1l}", S::Wiki});
                key({"map_name_index", "Int", "", "{map_name_index:0}",
                     S::Wiki});
                key({"map_scale", "Int", "縮尺", "{map_scale:0}", S::Wiki});
                key({"map_display_players", "Byte", "プレイヤー表示",
                     "{map_display_players:1b}", S::Wiki});
                key({"map_locked", "Byte", "固定", "{map_locked:1b}",
                     S::Wiki});
            }
            if (contains(bare, "skull") || bare == "player_head") {
                addNote(rows, "専用キーなし: 種別は aux (Damage)", S::Wiki);
            }
            if (bare == "spawn_egg" || endsWith(bare, "_spawn_egg")) {
                addNote(rows, "専用キーなし?: 種別は aux (Damage)", S::Guess);
            }
            if (bare == "suspicious_stew") {
                addNote(rows, "効果は aux (Damage)", S::Wiki);
            }
            if (bare == "goat_horn") {
                addNote(rows, "音色は aux (Damage)?", S::Guess);
            }
            if (bare == "structure_block" || contains(bare, "command_block")) {
                addNote(rows, "アイテムtagの専用キーなし? (ブロック側に保持)",
                        S::Guess);
            }
            if (endsWith(bare, "_helmet") || endsWith(bare, "_chestplate") ||
                endsWith(bare, "_leggings") || endsWith(bare, "_boots")) {
                key({"Trim", "Compound", "Material / Pattern",
                     "{Trim:{Material:\"minecraft:iron\","
                     "Pattern:\"minecraft:coast\"}}",
                     S::Wiki});
            }
            if (contains(bare, "bundle")) {
                key({"storage_item_component_content", "List",
                     "中身 (要検証)",
                     "{storage_item_component_content:[]}", S::Guess});
            }
            if (contains(bare, "shulker_box")) {
                key({"Items", "List<Compound>", "中身? (要検証)",
                     "{Items:[]}", S::Guess});
            }
            if (contains(bare, "compass")) {
                key({"trackingHandle", "Int", "追跡先ハンドル",
                     "{trackingHandle:0}", S::Wiki});
            }
            if (bare == "crossbow") {
                key({"chargedItem", "Compound", "装填済み矢/花火",
                     "{chargedItem:{Name:\"minecraft:arrow\",Count:1b,"
                     "Damage:0s}}",
                     S::Wiki});
            }
            // Creature buckets (cod_bucket, axolotl_bucket, ...). Plain
            // water/lava/milk/powder-snow buckets carry none of these.
            if (endsWith(bare, "_bucket") && bare != "water_bucket" &&
                bare != "lava_bucket" && bare != "milk_bucket" &&
                bare != "powder_snow_bucket") {
                key({"AppendCustomName", "Byte", "",
                     "{AppendCustomName:1b}", S::Wiki});
                key({"BodyID", "String", "", "{BodyID:\"\"}", S::Wiki});
                key({"ColorID", "String", "", "{ColorID:\"\"}", S::Wiki});
                key({"Color2ID", "String", "", "{Color2ID:\"\"}", S::Wiki});
                key({"CustomName", "String", "名前",
                     "{CustomName:\"名前\"}", S::Wiki});
                key({"GroupName", "String", "", "{GroupName:\"\"}", S::Wiki});
            }
            if (bare == "portfolio") {
                addNote(rows, "専用キーは未確定 (findingsでも未特定)",
                        S::Findings);
            }
            return rows.size() != before;
        }

        [[nodiscard]] const char* sourceBadge(NbtKeys::Source s) {
            switch (s) {
                case NbtKeys::Source::Findings: return "F";
                case NbtKeys::Source::Wiki:     return "W";
                case NbtKeys::Source::Guess:    return "?";
                case NbtKeys::Source::Present:  return "*";
            }
            return "?";
        }

        [[nodiscard]] draw::Color sourceColor(NbtKeys::Source s) {
            switch (s) {
                case NbtKeys::Source::Findings: return kGood;
                case NbtKeys::Source::Wiki:     return kAccent;
                case NbtKeys::Source::Guess:    return kWarn;
                case NbtKeys::Source::Present:  return kText;
            }
            return kDim;
        }

    } // namespace

    NbtKeys::NbtKeys()
        : IModule("NbtKeys", Category::Visual,
                  "手持ちアイテムに有効なNBTキーと現在値を一覧表示します。"
                  "行クリックでSNBT雛形をコピー。F=findings確定 / "
                  "W=Bedrock既知仕様 / ?=要検証・推測。") {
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
    void NbtKeys::rebuildRows(const std::string& id, int aux,
                              const CurrentValues& current) {
        rows_.clear();
        std::vector<std::string> seen;

        // Specific keys first: they are what the user opened this for.
        // Build into a scratch list so the section header is only shown
        // when the item actually has specific keys/notes.
        std::vector<Row> specific;
        {
            std::vector<std::string> specificSeen;
            addSpecific(specific, specificSeen, current, lower(bareId(id)));
            // Generic de-dup must also know the specific keys.
            seen = specificSeen;
        }
        if (!specific.empty()) {
            addSection(rows_, "アイテム固有キー");
            rows_.insert(rows_.end(), std::make_move_iterator(specific.begin()),
                         std::make_move_iterator(specific.end()));
        }

        addSection(rows_, "汎用キー");
        addGeneric(rows_, seen, current, aux);

        // Anything in the live tag that the dictionary does not know.
        bool otherHeader = false;
        for (const auto& [k, v] : current) {
            if (std::find(seen.begin(), seen.end(), k) != seen.end()) {
                continue;
            }
            if (!otherHeader) {
                addSection(rows_, "その他（現在値あり）");
                otherHeader = true;
            }
            Row row;
            row.key = k;
            row.type = "-";
            row.note = "辞書に無いキー";
            row.snbt = "{" + k + ":" + v + "}";
            row.value = v;
            row.hasValue = true;
            row.source = Source::Present;
            rows_.push_back(std::move(row));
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
            scroll_ = 0;
            status_ = item ? "手にアイテムを持っていません（空手）"
                           : "手持ちを取得できません（ワールド外？）";
            return;
        }
        status_.clear();
        heldId_ = id;

        // Current values: one tagToSnbt per top-level entry, capped.
        // This is the expensive part the throttle above protects.
        CurrentValues current;
        if (tag) {
            gamenbt::forEachEntry(
                tag,
                [&](const std::string& k, const void* child) {
                    if (current.size() >= kMaxCurrentEntries) return;
                    std::string value = "(読めません)";
                    if (auto snbt = gamenbt::tagToSnbt(child)) {
                        value = truncate(*snbt, kMaxValueChars);
                    }
                    current.emplace_back(k, std::move(value));
                },
                kMaxCurrentEntries);
        }
        rebuildRows(id, aux, current);
        log::info("NbtKeys: {} Count={} aux={} tagキー={} 行={}", id, count,
                  aux, current.size(), rows_.size());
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

    void NbtKeys::copyRow(const Row& row) {
        if (row.header || row.snbt.empty()) return;
        if (clipboard::setText(row.snbt)) {
            flash_ = "✔ コピー: " + truncate(row.snbt, 72);
            log::info("NbtKeys: SNBT雛形をコピー {}", row.snbt);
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
             "NbtKeys（手持ちアイテムのNBTキー）", kText, kTitleSize,
             Align::Left, false);
        const bool closeHover = L.close.contains(in.mouseX, in.mouseY);
        if (closeHover) fillRoundedRect(L.close, kHover, uikit::kRadiusControl);
        text(L.close, "x", closeHover ? kText : kDim, kTitleSize,
             Align::Center, false);

        // Header: held id / Count / aux, then the evidence legend.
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
             "行クリックでSNBT雛形コピー   [F]=findings確定  "
             "[W]=Bedrock既知仕様  [?]=要検証・推測",
             kDim, kTextSize - 1.0f, Align::Left, false);

        if (rows_.empty()) {
            text(Rect{L.list.x + 4.0f, L.list.y, L.list.w - 8.0f,
                      kRowH * 2.0f},
                 status_.empty() ? "表示できるキーがありません" : status_,
                 kDim, kTextSize, Align::Left, false);
        } else {
            const int count = static_cast<int>(rows_.size());
            const int usedRows = std::min(L.rows, count - scroll_);
            if (usedRows > 0) {
                fillRect(Rect{L.list.x, L.list.y, L.list.w,
                              static_cast<float>(usedRows) * kRowH},
                         kRow);
            }
            // Column layout: badge | key | type | value/note.
            const float badgeW = 22.0f;
            const float keyW = std::min(190.0f, L.list.w * 0.34f);
            const float typeW = 104.0f;
            for (int r = 0; r < L.rows; ++r) {
                const int idx = scroll_ + r;
                if (idx >= count) break;
                const Row& row = rows_[static_cast<std::size_t>(idx)];
                const Rect rect{L.list.x,
                                L.list.y + static_cast<float>(r) * kRowH,
                                L.list.w, kRowH};
                if (row.header) {
                    fillRoundedRect(rect, kSection, uikit::kRadiusControl);
                    text(Rect{rect.x + 4.0f, rect.y, rect.w - 8.0f, rect.h},
                         row.key, kAccent, kTextSize, Align::Left, false);
                    continue;
                }
                const bool hover = rect.contains(in.mouseX, in.mouseY);
                if (hover && !row.snbt.empty()) fillRoundedRect(rect, kHover, uikit::kRadiusControl);
                if (row.type.empty() && row.snbt.empty()) {
                    // Note row (aux-only item, undetermined keys, ...):
                    // the text spans the whole row.
                    text(Rect{rect.x + 2.0f, rect.y, badgeW, rect.h},
                         std::format("[{}]", sourceBadge(row.source)),
                         sourceColor(row.source), kTextSize, Align::Left,
                         false);
                    text(Rect{rect.x + badgeW, rect.y,
                              rect.w - badgeW - 4.0f, rect.h},
                         row.key, kDim, kTextSize, Align::Left, false);
                    continue;
                }

                text(Rect{rect.x + 2.0f, rect.y, badgeW, rect.h},
                     std::format("[{}]", sourceBadge(row.source)),
                     sourceColor(row.source), kTextSize, Align::Left, false);
                text(Rect{rect.x + badgeW, rect.y, keyW, rect.h}, row.key,
                     row.hasValue ? kText : kDim, kTextSize, Align::Left,
                     false);
                if (!row.type.empty()) {
                    text(Rect{rect.x + badgeW + keyW, rect.y, typeW, rect.h},
                         row.type, kDim, kTextSize - 1.0f, Align::Left,
                         false);
                }
                const float valueX = rect.x + badgeW + keyW +
                                     (row.type.empty() ? 0.0f : typeW);
                std::string value;
                Color valueColor = kDim;
                if (row.hasValue) {
                    value = "= " + row.value;
                    valueColor = kGood;
                    if (!row.note.empty()) value += "   (" + row.note + ")";
                } else if (!row.snbt.empty()) {
                    value = "未設定";
                    if (!row.note.empty()) value += "   (" + row.note + ")";
                } else {
                    value = row.note;
                }
                text(Rect{valueX, rect.y, rect.right() - valueX - 4.0f,
                          rect.h},
                     value, valueColor, kTextSize, Align::Left, false);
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
                    copyRow(rows_[static_cast<std::size_t>(idx)]);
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
