//
// Moonlit Client - BlockNbtKeys UI (looked-at block + block-entity NBT keys)
//
#include "blocknbtkeys_module.hpp"

#include "../../core/log.hpp"
#include "../clipboard.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"
#include "../../core/memory.hpp"
#include "../game.hpp"
#include "../gamenbt.hpp"
#include "../instance.hpp"
#include "../transfer.hpp"
#include "clickgui.hpp"
#include "ui_common.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "nbtkeys_module.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <cctype>
#include <format>
#include <optional>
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

        BlockNbtKeys* g_instance = nullptr;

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


        [[nodiscard]] std::string truncate(std::string s, std::size_t maxChars) {
            if (s.size() > maxChars) {
                s.resize(maxChars);
                s += "...";
            }
            return s;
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
        BlockNbtKeys::Source source;
    };

    namespace {

        void addSection(std::vector<BlockNbtKeys::Row>& rows, const char* title) {
            BlockNbtKeys::Row row;
            row.header = true;
            row.key = title;
            rows.push_back(std::move(row));
        }

        void addNote(std::vector<BlockNbtKeys::Row>& rows, std::string text,
                     BlockNbtKeys::Source source) {
            BlockNbtKeys::Row row;
            row.key = std::move(text);
            row.source = source;
            rows.push_back(std::move(row));
        }

        void addKey(std::vector<BlockNbtKeys::Row>& rows, const KeyDef& def) {
            BlockNbtKeys::Row row;
            row.key = def.key;
            row.type = def.type;
            row.note = def.note;
            row.snbt = def.snbt;
            row.source = def.source;
            rows.push_back(std::move(row));
        }

        // Which dictionary sections to show for this target.
        // std::nullopt = all (id/BE unknown, so nothing to narrow by);
        // an empty list = none (known block without a BE, e.g. stone).
        [[nodiscard]] std::optional<std::vector<std::string>>
        wantedSections(const std::string& blockId, int beTypeId,
                       bool hasBe, bool beKnown) {
            const auto has = [&](const char* sub) {
                return blockId.find(sub) != std::string::npos;
            };
            std::vector<std::string> wanted;
            const auto add = [&](const char* title) {
                if (std::find(wanted.begin(), wanted.end(), title) ==
                    wanted.end()) {
                    wanted.emplace_back(title);
                }
            };
            if (has("chest") || has("barrel") || has("shulker") ||
                has("hopper") || has("dispenser") || has("dropper") ||
                beTypeId == 2) {
                add("コンテナ（チェスト/樽/シュルカー/ホッパー等）");
            }
            if (has("sign") || beTypeId == 4) add("看板");
            if (has("command_block") || beTypeId == 0x1a) {
                add("コマンドブロック");
            }
            if (has("furnace") || has("smoker") || has("brewing") ||
                has("beacon") || has("jukebox") || has("lectern") ||
                beTypeId == 1) {
                add("かまど/醸造/ビーコン/ジュークボックス等");
                // Furnace/brewing also carry Items.
                if (has("furnace") || has("smoker") || has("brewing") ||
                    beTypeId == 1) {
                    add("コンテナ（チェスト/樽/シュルカー/ホッパー等）");
                }
            }
            if (has("spawner") || has("banner") || has("bed") ||
                has("skull") || has("head")) {
                add("スポナー/旗/ベッド/頭");
            }
            if (has("piston") || has("moving") || beTypeId == 0x13) {
                add("ピストン / MovingBlock [F]");
            }
            if (has("structure") || has("end_gateway") ||
                has("reactor")) {
                add("その他");
            }
            if (wanted.empty()) {
                if (beKnown && !hasBe) return wanted;  // none
                return std::nullopt;                   // all
            }
            wanted.insert(wanted.begin(),
                          "共通（全ブロックエンティティ）");
            return wanted;
        }

        // Representative block-entity keys grouped by block kind,
        // narrowed to the targeted block when its id / BE type is
        // known. MovingBlock keys are findings-confirmed [F]; chest /
        // sign / command etc. are known Bedrock BE NBT [W].
        void addDictionary(std::vector<BlockNbtKeys::Row>& out,
                           const std::string& blockId, int beTypeId,
                           bool hasBe, bool beKnown) {
            using S = BlockNbtKeys::Source;
            std::vector<BlockNbtKeys::Row> rows;
            const auto key = [&](const KeyDef& def) { addKey(rows, def); };
            const auto section = [&](const char* t) { addSection(rows, t); };

            section("共通（全ブロックエンティティ）");
            key({"id", "String", "BE種別 (例 Chest / Sign / CommandBlock)",
                 "{id:\"Chest\"}", S::Wiki});
            key({"x / y / z", "Int", "ブロック座標",
                 "{x:0,y:64,z:0}", S::Wiki});
            key({"isMovable", "Byte", "ピストンで動くか",
                 "{isMovable:1b}", S::Wiki});
            key({"CustomName", "String", "名前 (チェスト/かまど等)",
                 "{CustomName:\"名前\"}", S::Wiki});

            section("コンテナ（チェスト/樽/シュルカー/ホッパー等）");
            key({"Items", "List<Compound>", "中身 Slot/Name/Count/Damage/tag",
                 "{Items:[{Slot:0b,Name:\"minecraft:stone\",Count:1b,"
                 "Damage:0s}]}", S::Wiki});
            key({"Lock", "String", "鍵アイテム名",
                 "{Lock:\"minecraft:stone\"}", S::Wiki});
            key({"LootTable", "String", "生成時ルートテーブル",
                 "{LootTable:\"loot_tables/chests/simple_dungeon\"}",
                 S::Wiki});
            key({"LootTableSeed", "Long", "ルートシード",
                 "{LootTableSeed:1l}", S::Wiki});
            key({"TransferCooldown", "Int", "ホッパー転送クールダウン",
                 "{TransferCooldown:0}", S::Wiki});
            key({"Findable", "Byte", "シュルカー等?",
                 "{Findable:1b}", S::Guess});

            section("看板");
            key({"Text", "String", "本文 (改行区切り)",
                 "{Text:\"1行目\\n2行目\"}", S::Wiki});
            key({"TextIgnoreLegacy", "Byte", "旧形式を無視",
                 "{TextIgnoreLegacy:1b}", S::Wiki});
            key({"TextOwner", "String", "編集者XUID",
                 "{TextOwner:\"0\"}", S::Wiki});
            key({"IgnoreLighting", "Byte", "光る文字?",
                 "{IgnoreLighting:1b}", S::Guess});

            section("コマンドブロック");
            key({"Command", "String", "コマンド本文",
                 "{Command:\"say hi\"}", S::Wiki});
            key({"ExecuteOnFirstTick", "Byte", "初回tickで実行",
                 "{ExecuteOnFirstTick:0b}", S::Wiki});
            key({"TickDelay", "Int", "実行間隔tick",
                 "{TickDelay:0}", S::Wiki});
            key({"TrackOutput", "Byte", "出力記録",
                 "{TrackOutput:1b}", S::Wiki});
            key({"Version", "Int", "コマンド形式バージョン",
                 "{Version:19}", S::Wiki});
            key({"auto", "Byte", "常時実行",
                 "{auto:1b}", S::Wiki});
            key({"conditionMet", "Byte", "条件成立",
                 "{conditionMet:0b}", S::Wiki});
            key({"conditionalMode", "Byte", "条件付き",
                 "{conditionalMode:0b}", S::Wiki});
            key({"powered", "Byte", "レッドストーン入力",
                 "{powered:0b}", S::Wiki});
            key({"LastExecution", "Long", "最終実行tick",
                 "{LastExecution:0l}", S::Wiki});
            key({"LastOutput", "String", "前回出力",
                 "{LastOutput:\"\"}", S::Wiki});
            key({"SuccessCount", "Int", "成功数",
                 "{SuccessCount:0}", S::Wiki});

            section("かまど/醸造/ビーコン/ジュークボックス等");
            key({"BurnTime", "Short", "かまど: 燃焼残り",
                 "{BurnTime:0s}", S::Wiki});
            key({"CookTime", "Short", "かまど/醸造: 進行",
                 "{CookTime:0s}", S::Wiki});
            key({"StoredXPInt", "Int", "かまど: 蓄積経験値",
                 "{StoredXPInt:0}", S::Wiki});
            key({"FuelAmount", "Short", "醸造: 燃料残量",
                 "{FuelAmount:0s}", S::Wiki});
            key({"FuelTotal", "Short", "醸造: 燃料総量",
                 "{FuelTotal:0s}", S::Wiki});
            key({"Primary", "Int", "ビーコン: 主効果id",
                 "{Primary:1}", S::Wiki});
            key({"Secondary", "Int", "ビーコン: 副効果id",
                 "{Secondary:0}", S::Wiki});
            key({"Levels", "Int", "ビーコン: ピラミッド段数",
                 "{Levels:4}", S::Wiki});
            key({"RecordItem", "Compound", "ジュークボックス: レコード",
                 "{RecordItem:{Name:\"minecraft:record_cat\",Count:1b,"
                 "Damage:0s}}", S::Wiki});
            key({"book", "Compound", "書見台: 本",
                 "{book:{Name:\"minecraft:written_book\",Count:1b,"
                 "Damage:0s}}", S::Wiki});
            key({"page", "Int", "書見台: ページ",
                 "{page:0}", S::Wiki});
            key({"totalPages", "Int", "書見台: 総ページ",
                 "{totalPages:1}", S::Wiki});

            section("スポナー/旗/ベッド/頭");
            key({"EntityIdentifier", "String", "スポナー: エンティティid",
                 "{EntityIdentifier:\"minecraft:zombie\"}", S::Wiki});
            key({"SpawnCount", "Short", "スポナー: 一度に出す数",
                 "{SpawnCount:4s}", S::Wiki});
            key({"SpawnRange", "Short", "スポナー: 範囲",
                 "{SpawnRange:4s}", S::Wiki});
            key({"MinSpawnDelay", "Short", "スポナー: 最短間隔",
                 "{MinSpawnDelay:200s}", S::Wiki});
            key({"MaxSpawnDelay", "Short", "スポナー: 最長間隔",
                 "{MaxSpawnDelay:800s}", S::Wiki});
            key({"Delay", "Short", "スポナー: 次回まで",
                 "{Delay:0s}", S::Wiki});
            key({"MaxNearbyEntities", "Short", "スポナー: 近傍上限",
                 "{MaxNearbyEntities:6s}", S::Wiki});
            key({"RequiredPlayerRange", "Short", "スポナー: 作動距離",
                 "{RequiredPlayerRange:16s}", S::Wiki});
            key({"SpawnData", "Compound", "スポナー: 生成データ",
                 "{SpawnData:{TypeId:\"minecraft:zombie\"}}", S::Wiki});
            key({"Base", "Int", "旗: 地色", "{Base:0}", S::Wiki});
            key({"Patterns", "List<Compound>", "旗: Color / Pattern",
                 "{Patterns:[{Color:0,Pattern:\"bs\"}]}", S::Wiki});
            key({"Type", "Int", "旗: 種類?", "{Type:0}", S::Guess});
            key({"color", "Byte", "ベッド: 色", "{color:0b}", S::Wiki});
            key({"SkullType", "Byte", "頭: 種別", "{SkullType:0b}", S::Wiki});
            key({"Rotation", "Float", "頭: 向き", "{Rotation:0.0f}",
                 S::Wiki});

            section("ピストン / MovingBlock [F]");
            key({"movingBlock", "Compound", "移動中ブロックのBlockState",
                 "{movingBlock:{name:\"minecraft:stone\",states:{},"
                 "version:18168865}}", S::Findings});
            key({"movingBlockExtra", "Compound", "追加側BlockState",
                 "{movingBlockExtra:{name:\"minecraft:air\",states:{},"
                 "version:18168865}}", S::Findings});
            key({"pistonPosX / Y / Z", "Int", "ピストン座標",
                 "{pistonPosX:0,pistonPosY:64,pistonPosZ:0}",
                 S::Findings});
            key({"expanding", "Byte", "伸長中か",
                 "{expanding:1b}", S::Findings});
            key({"movingEntity", "Compound", "移動中エンティティ?",
                 "{movingEntity:{}}", S::Findings});

            section("その他");
            addNote(rows, "NetherReactor: BE種別はfindings確定、"
                          "キー詳細は未特定", S::Findings);
            key({"Age", "Int", "エンドゲートウェイ: 経過",
                 "{Age:0}", S::Wiki});
            key({"ExactTeleport", "Byte", "エンドゲートウェイ: 正確転送",
                 "{ExactTeleport:0b}", S::Wiki});
            key({"ExitPortal", "Compound", "エンドゲートウェイ: 出口",
                 "{ExitPortal:{X:0,Y:64,Z:0}}", S::Wiki});
            key({"structureName", "String", "ストラクチャー: 名前",
                 "{structureName:\"mystructure\"}", S::Wiki});
            key({"xStructureOffset / y / z", "Int", "ストラクチャー: ずれ",
                 "{xStructureOffset:0,yStructureOffset:0,"
                 "zStructureOffset:0}", S::Wiki});
            key({"xStructureSize / y / z", "Int", "ストラクチャー: 大きさ",
                 "{xStructureSize:1,yStructureSize:1,zStructureSize:1}",
                 S::Wiki});
            key({"rotation", "Byte", "ストラクチャー: 回転",
                 "{rotation:0b}", S::Wiki});
            key({"mirror", "Byte", "ストラクチャー: 反転",
                 "{mirror:0b}", S::Wiki});
            key({"integrity", "Float", "ストラクチャー: 完全性",
                 "{integrity:100.0f}", S::Wiki});
            key({"seed", "Long", "ストラクチャー: シード",
                 "{seed:0l}", S::Wiki});
            key({"showBoundingBox", "Byte", "ストラクチャー: 枠表示",
                 "{showBoundingBox:1b}", S::Wiki});

            const auto wanted =
                wantedSections(blockId, beTypeId, hasBe, beKnown);
            if (!wanted) {
                out.insert(out.end(), rows.begin(), rows.end());
                return;
            }
            std::string current;
            for (auto& row : rows) {
                if (row.header) current = row.key;
                if (std::find(wanted->begin(), wanted->end(), current) !=
                    wanted->end()) {
                    out.push_back(std::move(row));
                }
            }
        }

        [[nodiscard]] const char* sourceBadge(BlockNbtKeys::Source s) {
            switch (s) {
                case BlockNbtKeys::Source::Findings: return "F";
                case BlockNbtKeys::Source::Wiki:     return "W";
                case BlockNbtKeys::Source::Guess:    return "?";
                            }
            return "?";
        }

        [[nodiscard]] draw::Color sourceColor(BlockNbtKeys::Source s) {
            switch (s) {
                case BlockNbtKeys::Source::Findings: return kGood;
                case BlockNbtKeys::Source::Wiki:     return kAccent;
                case BlockNbtKeys::Source::Guess:    return kWarn;
                            }
            return kDim;
        }

    } // namespace

    BlockNbtKeys::BlockNbtKeys()
        : IModule("BlockNbtKeys", Category::Visual,
                  "視点先ブロックのid・座標・面、ブロックエンティティの"
                  "現在値とNBTキー辞書を表示します。"
                  "行クリックでSNBTをコピー。"
                  "F=findings確定 / W=Bedrock既知仕様 / ?=要検証・推測。"
                  "Educationは現在値未対応（save未確定）。") {
        setDispatchWhenDisabled(true);
        setRequiresWorld(true);
        setPressToOpen(true);
        g_instance = this;
    }

    BlockNbtKeys* BlockNbtKeys::instance() { return g_instance; }

    // ------------------------------------------------------------- requests
    void BlockNbtKeys::requestOpen() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Open;
    }

    void BlockNbtKeys::requestClose() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Close;
    }

    void BlockNbtKeys::requestToggle() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Toggle;
    }

    void BlockNbtKeys::applyRequest() {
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
                    log::warn("BlockNbtKeys: 機能が無効のため UI を開けません");
                    break;
                }
                openNow();
                break;
            case Request::Kind::Close: closeNow(); break;
            case Request::Kind::Toggle:
                if (open_) {
                    closeNow();
                } else if (!enabled()) {
                    log::warn("BlockNbtKeys: 機能が無効のため UI を開けません");
                } else {
                    openNow();
                }
                break;
        }
    }

    void BlockNbtKeys::onEnable() {
        log::info("BlockNbtKeys: 機能を有効化 (ウィンドウは閉じたまま)");
    }

    void BlockNbtKeys::onDisable() {
        if (open_) closeNow();
    }

    void BlockNbtKeys::openNow() {
        draggingScrollbar_ = false;
        scroll_ = 0;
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
        if (auto* nbtkeys = NbtKeys::instance(); nbtkeys && nbtkeys->isOpen()) {
            nbtkeys->requestClose();
        }
        open_ = true;
        // Snapshot the view target NOW: opening releases the cursor, so
        // the aim (and HitResult) no longer follows the player's view.
        refreshTarget();
        log::info("BlockNbtKeys: UI を開きます");
    }

    void BlockNbtKeys::closeNow() {
        if (!open_) return;
        open_ = false;
        draggingScrollbar_ = false;
        log::info("BlockNbtKeys: UI を閉じました");
    }

    // ------------------------------------------------------------- geometry
    int BlockNbtKeys::visibleRows() const {
        return computeLayout(draw::virtualScreen()).rows;
    }

    int BlockNbtKeys::maxScroll() const {
        return std::max(0, static_cast<int>(rows_.size()) - visibleRows());
    }

    int BlockNbtKeys::indexAt(float mx, float my) const {
        const auto L = computeLayout(draw::virtualScreen());
        if (!L.list.contains(mx, my)) return -1;
        const int r = static_cast<int>((my - L.list.y) / kRowH);
        if (r < 0 || r >= L.rows) return -1;
        const int idx = scroll_ + r;
        if (idx < 0 || idx >= static_cast<int>(rows_.size())) return -1;
        return idx;
    }

    // ----------------------------------------------------------------- data
    namespace {
        // HitResult pair layout (findings block-raycast, 1.26.71.01):
        // Actor+actorLevel = Level* (0x200, Education 0x1d8),
        // Level+0x1e8 -> two HitResults of
        // 0x88 each (A then B). A: type+0x18 (0=block, 1=entity,
        // 2=block-ish, initial 3), face+0x1c, BlockPos+0x20,
        // hitPos+0x2c. The destroy path consumes B's +0x68 flag /
        // +0x69 face / +0x6c BlockPos unless A.type==0, so B wins
        // when its flag is set; otherwise A is used for type 0/2.
        // type==3 with no B flag is the ctor initial state =
        // looking at nothing (pos may be stale).
        struct Hit {
            std::int32_t type{3};
            std::uint8_t face{0};
            std::int32_t pos[3]{};
            float        hitPos[3]{};
            std::uint8_t bFlag{0};
            std::uint8_t bFace{0};
            std::int32_t bPos[3]{};
        };

        template <typename T>
        bool readAt(const std::uint8_t* base, std::size_t off, T& out) {
            if (!mem::isReadable(base + off, sizeof(T))) return false;
            std::memcpy(&out, base + off, sizeof(T));
            return true;
        }

        [[nodiscard]] bool sanePos(const std::int32_t p[3]) {
            return p[0] >= -30000000 && p[0] <= 30000000 &&
                   p[2] >= -30000000 && p[2] <= 30000000 &&
                   p[1] >= -2048 && p[1] <= 2048;
        }

        [[nodiscard]] const char* faceName(int face) {
            switch (face) {
                case 0: return "下(-Y)";
                case 1: return "上(+Y)";
                case 2: return "北(-Z)";
                case 3: return "南(+Z)";
                case 4: return "西(-X)";
                case 5: return "東(+X)";
                default: return "?";
            }
        }

        // ---- block id / block entity lookup (findings block-raycast
        // 2026-12-20). Dimension acquisition mirrors the commands.cpp
        // spawn path: Actor shared_ptr holder -> lock slot ->
        // Dimension*, validated by Dimension::getLevel == the
        // player's Level. Then Dimension slot13 -> BlockSource*,
        // slot2 getBlock / slot3 getBlockEntity. Every vtable and
        // slot target must live in the main module or the call is
        // refused. Runs only on open / R (render thread).
        struct TargetInfo {
            std::string blockId;             // "" = unread
            bool        beKnown{false};      // BE lookup succeeded
            bool        hasBe{false};
            int         beTypeId{-1};
            std::vector<BlockNbtKeys::Row> current;
        };

        [[nodiscard]] void* readPtrAt(const void* base,
                                      std::ptrdiff_t off) {
            void* v = nullptr;
            if (!base) return nullptr;
            const auto* p = static_cast<const std::uint8_t*>(base) + off;
            if (!mem::safeRead(p, &v, sizeof(v))) return nullptr;
            return v;
        }

        [[nodiscard]] void* virtualFn(void* obj, std::ptrdiff_t slotOff) {
            void* vtable = readPtrAt(obj, 0);
            if (!vtable || !mem::inMainModule(vtable)) return nullptr;
            void* fn = readPtrAt(vtable, slotOff);
            if (!fn || !mem::inMainModule(fn)) return nullptr;
            return fn;
        }

        [[nodiscard]] std::uint64_t fnv1_64(const std::string& s) {
            std::uint64_t h = 0xcbf29ce484222325ull;
            for (const unsigned char c : s) {
                h *= 0x100000001b3ull;  // FNV-1: multiply, then xor
                h ^= c;
            }
            return h;
        }

        // BlockLegacy + legacyHashedString is an embedded HashedString:
        // hash+0x00 / string+0x08 (size+0x18, cap+0x20) / kind+0x28.
        // kind0: std::string shape (SSO when cap < 0x10).
        // kind1: data pointer at +0x08, size at +0x10.
        // The FNV-1 64 hash must match or the id is not shown.
        [[nodiscard]] std::string readBlockId(void* block) {
            void* legacy = readPtrAt(block, 0x68);
            if (!legacy) return {};
            const auto* hs = static_cast<const std::uint8_t*>(legacy) +
                             game::P().entity.legacyHashedString;
            std::uint64_t hash = 0;
            std::uint8_t  kind = 0xff;
            if (!readAt(hs, 0x00, hash) || !readAt(hs, 0x28, kind)) {
                return {};
            }
            const std::uint8_t* data = nullptr;
            std::uint64_t       size = 0;
            if (kind == 0) {
                std::uint64_t cap = 0;
                if (!readAt(hs, 0x18, size) || !readAt(hs, 0x20, cap)) {
                    return {};
                }
                if (cap < 0x10) {
                    data = hs + 0x08;
                } else {
                    data = static_cast<const std::uint8_t*>(
                        readPtrAt(hs, 0x08));
                }
            } else if (kind == 1) {
                if (!readAt(hs, 0x10, size)) return {};
                data = static_cast<const std::uint8_t*>(
                    readPtrAt(hs, 0x08));
            } else {
                log::warn("BlockNbtKeys: HashedString kind={} 不正",
                          static_cast<int>(kind));
                return {};
            }
            if (!data || size == 0 || size > 128 ||
                !mem::isReadable(data, static_cast<std::size_t>(size))) {
                log::warn("BlockNbtKeys: ブロックid文字列不正 kind={} "
                          "size={}",
                          static_cast<int>(kind), size);
                return {};
            }
            std::string id(reinterpret_cast<const char*>(data),
                           static_cast<std::size_t>(size));
            const bool charsetOk = std::all_of(
                id.begin(), id.end(), [](char c) {
                    return (c >= 'a' && c <= 'z') ||
                           (c >= '0' && c <= '9') || c == '_' ||
                           c == ':' || c == '.' || c == '/' || c == '-';
                });
            if (!charsetOk || fnv1_64(id) != hash) {
                log::warn("BlockNbtKeys: ブロックid照合失敗 id='{}' "
                          "hash={:#x} fnv={:#x}",
                          id, hash, fnv1_64(id));
                return {};
            }
            return id;
        }

        [[nodiscard]] const char* beTypeName(int typeId) {
            // Only the ids named in findings block-raycast; the save
            // result's own "id" key carries the full name anyway.
            switch (typeId) {
                case 1:    return "Furnace";
                case 2:    return "Chest";
                case 4:    return "Sign";
                case 0x13: return "MovingBlock";
                case 0x1a: return "CommandBlock";
                default:   return "";
            }
        }

        [[nodiscard]] TargetInfo lookupTarget(void* player, void* level,
                                              const std::int32_t pos[3]) {
            TargetInfo info;
            const auto& e = game::P().entity;
            if (game::P().entitySpawn == 0) {
                // 1.26.63.01: Actor/Dimension offsets unpinned there.
                addNote(info.current,
                        "このビルドではブロックid/BE取得は未対応",
                        BlockNbtKeys::Source::Guess);
                return info;
            }
            // actorDimension is an inline shared_ptr<Dimension>:
            // +0x00 is the Dimension* itself, +0x08 the control
            // block (71 startDestroyBlock 0x3a9ae05 / Preview
            // wrapper 0x1de9a10 both read it that way, then call
            // Dimension vtable+0x68 for the BlockSource). The old
            // code treated the Dimension* as a holder and called
            // slot 0x68 as a "lock" returning Dimension, so the
            // BlockSource was mistaken for the Dimension and the
            // next virtual call (slot 0x160 on the BlockSource
            // vtable) crashed the game (Preview 2026-12-20).
            (void)level;
            void* dimension = readPtrAt(player, e.actorDimension);
            void* dimVt = dimension ? readPtrAt(dimension, 0) : nullptr;
            if (!dimension || !dimVt || !mem::inMainModule(dimVt)) {
                log::warn("BlockNbtKeys: bad Dimension "
                          "(dimension={:p} vt={:p})",
                          dimension, dimVt);
                addNote(info.current, "Dimension unavailable (see log)",
                        BlockNbtKeys::Source::Guess);
                return info;
            }
            using GetFn = void*(__fastcall*)(void*);
            void* getBlockSource =
                virtualFn(dimension, e.dimensionBlockSourceSlot);
            log::info("BlockNbtKeys: dimension={:p} "
                      "getBlockSource={:p}",
                      dimension, getBlockSource);
            if (!getBlockSource) {
                log::warn("BlockNbtKeys: BlockSourceスロットを検証できません");
                addNote(info.current,
                        "BlockSourceを取得できません（ログ参照）",
                        BlockNbtKeys::Source::Guess);
                return info;
            }
            void* blockSource =
                reinterpret_cast<GetFn>(getBlockSource)(dimension);
            void* getBlockFn = virtualFn(blockSource, 0x10);       // slot2
            void* getBeFn = virtualFn(blockSource, 0x18);          // slot3
            if (!blockSource || !getBlockFn || !getBeFn) {
                log::warn("BlockNbtKeys: BlockSource={:p} を検証できません",
                          blockSource);
                addNote(info.current,
                        "BlockSourceを検証できません（ログ参照）",
                        BlockNbtKeys::Source::Guess);
                return info;
            }
            log::info("BlockNbtKeys: blockSource={:p} "
                      "getBlock={:p} getBE={:p}",
                      blockSource, getBlockFn, getBeFn);
            std::int32_t blockPos[3] = {pos[0], pos[1], pos[2]};
            using GetAtFn = void*(__fastcall*)(void*, const std::int32_t*);
            void* block =
                reinterpret_cast<GetAtFn>(getBlockFn)(blockSource, blockPos);
            if (block) {
                info.blockId = readBlockId(block);
            } else {
                log::warn("BlockNbtKeys: getBlockがnull ({},{},{})",
                          pos[0], pos[1], pos[2]);
            }
            void* be =
                reinterpret_cast<GetAtFn>(getBeFn)(blockSource, blockPos);
            info.beKnown = true;
            log::info("BlockNbtKeys: id='{}' block={:p} be={:p}",
                      info.blockId, block, be);
            if (!be) return info;  // hasBe stays false

            // BE layout: +0x08 BlockPos, +0x14 uint8 type id (1..0x3e).
            std::int32_t bePos[3]{};
            std::uint8_t beType = 0;
            const auto*  beBytes = static_cast<const std::uint8_t*>(be);
            void*        beVt = readPtrAt(be, 0);
            if (!beVt || !mem::inMainModule(beVt) ||
                !readAt(beBytes, 0x08, bePos) ||
                !readAt(beBytes, 0x14, beType) ||
                bePos[0] != pos[0] || bePos[1] != pos[1] ||
                bePos[2] != pos[2] || beType == 0 || beType > 0x3e) {
                log::warn("BlockNbtKeys: BE検証失敗 be={:p} vt={:p} "
                          "pos=({},{},{}) type={}",
                          be, beVt, bePos[0], bePos[1], bePos[2],
                          static_cast<int>(beType));
                info.beKnown = false;
                addNote(info.current,
                        "ブロックエンティティの検証に失敗（ログ参照）",
                        BlockNbtKeys::Source::Guess);
                return info;
            }
            info.hasBe = true;
            info.beTypeId = beType;

            if (game::P().id == "1.26.34.00") {
                // Education: save slot unconfirmed -- id + BE
                // presence/type only, current values unsupported.
                addNote(info.current,
                        "Education: 現在値は未対応（save未確定）",
                        BlockNbtKeys::Source::Guess);
                return info;
            }
            // bool save(BlockActor*, CompoundTag*, uint8_t* mode);
            // mode=0 = everything (id/x/y/z + components). The real
            // call site for mode=0 is unpinned, hence the in-game
            // check; mode=4/1 are the confirmed omitting variants.
            void* saveFn = virtualFn(be, 0x10);  // slot2
            void* compound = transfer::createEmptyCompound();
            if (!saveFn || !compound) {
                log::warn("BlockNbtKeys: save経路を使えません "
                          "(saveFn={:p} compound={:p})",
                          saveFn, compound);
                addNote(info.current, "現在値を取得できません（ログ参照）",
                        BlockNbtKeys::Source::Guess);
                return info;
            }
            std::uint8_t mode = 0;
            using SaveFn = bool(__fastcall*)(void*, void*, std::uint8_t*);
            const bool saved =
                reinterpret_cast<SaveFn>(saveFn)(be, compound, &mode);
            const std::size_t entries = gamenbt::entryCount(compound);
            log::info("BlockNbtKeys: BE save mode=0 ok={} entries={} "
                      "type={}",
                      saved, entries, info.beTypeId);
            // The compound is leaked: no verified free path for game
            // tags (existing design, see transfer.hpp).
            gamenbt::forEachEntry(
                compound,
                [&](const std::string& key, const void* tag) {
                    const auto snbt = gamenbt::tagToSnbt(tag);
                    BlockNbtKeys::Row row;
                    row.key = key;
                    row.note = "= " + truncate(snbt ? *snbt
                                                    : std::string("(読取失敗)"),
                                               180);
                    if (snbt) row.snbt = "{" + key + ":" + *snbt + "}";
                    row.source = BlockNbtKeys::Source::Findings;
                    info.current.push_back(std::move(row));
                },
                256);
            if (info.current.empty()) {
                addNote(info.current,
                        saved ? "現在値なし（save結果が空）"
                              : "saveが失敗を返しました（要実機確認）",
                        BlockNbtKeys::Source::Guess);
            }
            return info;
        }

    } // namespace

    void BlockNbtKeys::rebuildRows(bool hasBlock) {
        rows_.clear();
        if (hasBlock) {
            addSection(rows_, "現在値（ブロックエンティティ）");
            if (currentRows_.empty()) {
                addNote(rows_,
                        beKnown_ && !hasBe_
                            ? "ブロックエンティティなし"
                            : "現在値を取得できませんでした",
                        Source::Findings);
            } else {
                rows_.insert(rows_.end(), currentRows_.begin(),
                             currentRows_.end());
            }
            addDictionary(rows_, blockId_, beTypeId_, hasBe_, beKnown_);
        }
        scroll_ = std::clamp(scroll_, 0, maxScroll());
    }

    void BlockNbtKeys::refreshTarget() {
        head_.clear();
        status_.clear();
        scroll_ = 0;
        currentRows_.clear();
        blockId_.clear();
        beTypeId_ = -1;
        hasBe_ = false;
        beKnown_ = false;

        void* player = instance::localPlayer();
        void* level = nullptr;
        void* pair = nullptr;
        void* levelVt = nullptr;
        const auto* lp = static_cast<const std::uint8_t*>(player);
        if (!player ||
            !readAt(lp, static_cast<std::size_t>(
                            game::P().entity.actorLevel),
                    level) ||
            !level ||
            !readAt(static_cast<const std::uint8_t*>(level), 0, levelVt) ||
            !levelVt || !mem::inMainModule(levelVt) ||
            !readAt(static_cast<const std::uint8_t*>(level), 0x1e8, pair) ||
            !pair || !mem::isReadable(pair, 0x110)) {
            status_ = "視点先を取得できません（ワールド外？）";
            rebuildRows(false);
            log::warn("BlockNbtKeys: HitResult取得失敗 player={:p}", player);
            return;
        }
        const auto* a = static_cast<const std::uint8_t*>(pair);
        const auto* b = a + 0x88;
        Hit hit;
        const bool ok =
            readAt(a, 0x18, hit.type) && readAt(a, 0x1c, hit.face) &&
            readAt(a, 0x20, hit.pos) && readAt(a, 0x2c, hit.hitPos) &&
            readAt(b, 0x68, hit.bFlag) && readAt(b, 0x69, hit.bFace) &&
            readAt(b, 0x6c, hit.bPos);
        if (!ok || hit.type < 0 || hit.type > 3) {
            status_ = "HitResultの値が不正です（要検証）";
            rebuildRows(false);
            log::warn("BlockNbtKeys: HitResult不正 type={}", hit.type);
            return;
        }
        log::info("BlockNbtKeys: type={} A pos=({},{},{}) face={} "
                  "B flag={} pos=({},{},{}) face={}",
                  hit.type, hit.pos[0], hit.pos[1], hit.pos[2],
                  static_cast<int>(hit.face), static_cast<int>(hit.bFlag),
                  hit.bPos[0], hit.bPos[1], hit.bPos[2],
                  static_cast<int>(hit.bFace));

        if (hit.type == 1) {
            status_ = "エンティティを狙っています（ブロックなし）";
            rebuildRows(false);
            return;
        }
        // Real-machine log (2026-12-19): aiming at a normal block
        // gives type==0 with A's pos/face valid and B flag clear --
        // the destroy path selects A exactly when type==0. The old
        // rule (A only for type==2) therefore reported "空中" for
        // every normal block. type==3 is the ctor initial state
        // (nothing aimed at, stale pos) and stays rejected unless
        // the B side is flagged.
        const bool useB = hit.bFlag != 0 && hit.bFace <= 5 &&
                          sanePos(hit.bPos);
        const bool useA = !useB && (hit.type == 0 || hit.type == 2) &&
                          hit.face <= 5 && sanePos(hit.pos);
        if (!useB && !useA) {
            status_ = "ブロックを狙っていません（空中）";
            rebuildRows(false);
            return;
        }
        const std::int32_t* pos = useB ? hit.bPos : hit.pos;
        const int face = useB ? hit.bFace : hit.face;
        // Block id / BE / current values: game calls, so only here
        // (open / R on the render thread), never per frame.
        TargetInfo info = lookupTarget(player, level, pos);
        blockId_ = info.blockId;
        beKnown_ = info.beKnown;
        hasBe_ = info.hasBe;
        beTypeId_ = info.beTypeId;
        currentRows_ = std::move(info.current);
        std::string beText;
        if (hasBe_) {
            const char* name = beTypeName(beTypeId_);
            beText = name[0] ? std::format("BE: {} (型id {})", name,
                                           beTypeId_)
                             : std::format("BE: 型id {}", beTypeId_);
        } else {
            beText = beKnown_ ? "BEなし" : "BE不明";
        }
        head_ = std::format("{} ({}, {}, {}) 面={}({}) type={} {}",
                            blockId_.empty() ? "id不明" : blockId_,
                            pos[0], pos[1], pos[2], face, faceName(face),
                            hit.type, beText);
        rebuildRows(true);
    }

    // ---------------------------------------------------------------- input
    bool BlockNbtKeys::handleChar(std::uint32_t /*codepoint*/) {
        // No text field; swallow typed characters while open so they do
        // not leak into the game behind the panel.
        return enabled() && open_;
    }

    bool BlockNbtKeys::handleKey(int vk) {
        if (!enabled() || !open_) return false;
        if (vk == VK_INSERT) return false;  // ClickGui toggle closes us
        if (vk == VK_ESCAPE) {
            closeNow();
            return true;
        }
        if (vk == 'R') {
            refreshTarget();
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

    void BlockNbtKeys::copyRow(const Row& row) {
        if (row.header || row.snbt.empty()) return;
        if (clipboard::setText(row.snbt)) {
            flash_ = "✔ コピー: " + truncate(row.snbt, 72);
            log::info("BlockNbtKeys: SNBTをコピー {}", row.snbt);
        } else {
            flash_ = "✘ コピー失敗（クリップボード使用中？）";
            log::warn("BlockNbtKeys: クリップボードへ書けませんでした");
        }
        flashUntil_ = GetTickCount64() + 2000;
    }

    // -------------------------------------------------------------- drawing
    void BlockNbtKeys::drawPanel() {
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
             "BlockNbtKeys（視点先ブロックのBEキー）", kText, kTitleSize,
             Align::Left, false);
        const bool closeHover = L.close.contains(in.mouseX, in.mouseY);
        if (closeHover) fillRoundedRect(L.close, kHover, uikit::kRadiusControl);
        text(L.close, "x", closeHover ? kText : kDim, kTitleSize,
             Align::Center, false);

        text(Rect{L.header.x + 2.0f, L.header.y, L.header.w - 4.0f,
                  L.header.h / 2.0f},
             head_.empty() ? status_ : head_,
             head_.empty() ? kWarn : kAccent, kTextSize + 1.0f,
             Align::Left, false);
        text(Rect{L.header.x + 2.0f, L.header.y + L.header.h / 2.0f,
                  L.header.w - 4.0f, L.header.h / 2.0f},
             "行クリックでSNBTコピー   [F]=findings確定  "
             "[W]=Bedrock既知仕様  [?]=要検証・推測   R=再取得",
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
                     kText, kTextSize, Align::Left,
                     false);
                if (!row.type.empty()) {
                    text(Rect{rect.x + badgeW + keyW, rect.y, typeW, rect.h},
                         row.type, kDim, kTextSize - 1.0f, Align::Left,
                         false);
                }
                const float valueX = rect.x + badgeW + keyW +
                                     (row.type.empty() ? 0.0f : typeW);
                std::string value = row.note;
                Color valueColor = kDim;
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

    void BlockNbtKeys::onRenderPost() {
        applyRequest();
        if (!enabled()) {
            if (open_) closeNow();
            return;
        }
        if (!open_) return;

        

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
