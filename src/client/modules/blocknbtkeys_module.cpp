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
#include "../instance.hpp"
#include "clickgui.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "nbtkeys_module.hpp"

#include <windows.h>

#include <algorithm>
#include <cstring>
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

        constexpr draw::Color kPanel  = draw::Color::rgba(0x101218FF);
        constexpr draw::Color kTitle  = draw::Color::rgba(0x24304AFF);
        constexpr draw::Color kBorder = draw::Color::rgba(0x4A5568FF);
        constexpr draw::Color kRow    = draw::Color::rgba(0x1A1F2AFF);
        constexpr draw::Color kHover  = draw::Color::rgba(0x2B3750FF);
        constexpr draw::Color kSection = draw::Color::rgba(0x141B2AFF);
        constexpr draw::Color kText   = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kDim    = draw::Color::rgba(0x6E778CFF);
        constexpr draw::Color kAccent = draw::Color::rgba(0x4FC3F7FF);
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

        // Representative block-entity keys grouped by block kind. The
        // targeted block's id cannot be read yet (BlockType identifier
        // layout unidentified), so every group is listed; narrowing by
        // block kind happens once the id path is pinned. MovingBlock
        // keys are findings-confirmed [F]; chest / sign / command etc.
        // are known Bedrock BE NBT [W].
        void addDictionary(std::vector<BlockNbtKeys::Row>& rows) {
            using S = BlockNbtKeys::Source;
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
                  "視点先ブロックの座標・面と、ブロックエンティティの"
                  "NBTキー辞書を表示します。行クリックでSNBT雛形をコピー。"
                  "F=findings確定 / W=Bedrock既知仕様 / ?=要検証・推測。"
                  "ブロックidとBE現在値は取得経路未特定のため未表示。") {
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
        // LocalPlayer+0x200 = Level*, Level+0x1e8 -> two HitResults of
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
    } // namespace

    void BlockNbtKeys::rebuildRows(bool hasBlock) {
        rows_.clear();
        if (hasBlock) addDictionary(rows_);
        scroll_ = std::clamp(scroll_, 0, maxScroll());
    }

    void BlockNbtKeys::refreshTarget() {
        head_.clear();
        status_.clear();
        scroll_ = 0;

        void* player = instance::localPlayer();
        void* level = nullptr;
        void* pair = nullptr;
        void* levelVt = nullptr;
        const auto* lp = static_cast<const std::uint8_t*>(player);
        if (!player || !readAt(lp, 0x200, level) || !level ||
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
        head_ = std::format(
            "ブロック ({}, {}, {})  面={}({})  type={}  "
            "id/BE現在値: 未特定（取得経路未特定）",
            pos[0], pos[1], pos[2], face, faceName(face), hit.type);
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
            log::info("BlockNbtKeys: SNBT雛形をコピー {}", row.snbt);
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

        fillRect(L.panel, kPanel);
        strokeRect(L.panel, kBorder, 1.0f);

        fillRect(L.title, kTitle);
        text(Rect{L.title.x + 4.0f, L.title.y, L.title.w - kCloseW - 6.0f,
                  L.title.h},
             "BlockNbtKeys（視点先ブロックのBEキー）", kText, kTitleSize,
             Align::Left, false);
        const bool closeHover = L.close.contains(in.mouseX, in.mouseY);
        if (closeHover) fillRect(L.close, kHover);
        text(L.close, "x", closeHover ? kText : kDim, kTitleSize,
             Align::Center, false);

        text(Rect{L.header.x + 2.0f, L.header.y, L.header.w - 4.0f,
                  L.header.h / 2.0f},
             head_.empty() ? status_ : head_,
             head_.empty() ? kWarn : kAccent, kTextSize + 1.0f,
             Align::Left, false);
        text(Rect{L.header.x + 2.0f, L.header.y + L.header.h / 2.0f,
                  L.header.w - 4.0f, L.header.h / 2.0f},
             "行クリックでSNBT雛形コピー   [F]=findings確定  "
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
                    fillRect(rect, kSection);
                    text(Rect{rect.x + 4.0f, rect.y, rect.w - 8.0f, rect.h},
                         row.key, kAccent, kTextSize, Align::Left, false);
                    continue;
                }
                const bool hover = rect.contains(in.mouseX, in.mouseY);
                if (hover && !row.snbt.empty()) fillRect(rect, kHover);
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
            fillRect(Rect{trackX, thumbY, 4.0f, thumbH}, kAccent);
        }

        // Footer: flash message or the copy hint.
        fillRect(L.footer, Color::rgba(0x0A0C10FF));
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
