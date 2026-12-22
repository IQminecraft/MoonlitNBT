//
// Moonlit Client - BlockNbtKeys UI (looked-at block + BE current NBT)
//
#include "blocknbtkeys_module.hpp"

#include "../../core/log.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"
#include "../../core/memory.hpp"
#include "../game.hpp"
#include "../gamenbt.hpp"
#include "../instance.hpp"
#include "../chatinput.hpp"
#include "../player.hpp"
#include "../tagbuild.hpp"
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
        constexpr float kRowH      = 19.0f;  // Toolbox-style badge + underlined fields
        constexpr float kPad       = 4.0f;
        constexpr float kSbW       = 6.0f;
        constexpr float kFooterH   = 15.0f;
        constexpr float kCloseW    = 18.0f;

        constexpr draw::Color kPanel  = draw::Color::rgba(0x101418FF);
        constexpr draw::Color kTitle  = draw::Color::rgba(0x1D2B22FF);
        constexpr draw::Color kBorder = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kRow    = draw::Color::rgba(0x1A2028FF);
        constexpr draw::Color kHover  = draw::Color::rgba(0x26313EFF);
        constexpr draw::Color kText   = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kDim    = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent = draw::Color::rgba(0x6FCF97FF);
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

    BlockNbtKeys::BlockNbtKeys()
        : IModule("BlockNbtKeys", Category::Visual,
                  "視点先ブロックのid・座標・面と、ブロックエンティティの"
                  "現在値だけを表示します（辞書・雛形なし）。"
                  "Root/型バッジ付きツリー表示。BlockState（facing等）も表示。値クリックで書き換え、+でタグ追加。"
                  "Educationは現在値未対応（save未確定）。") {
        setDispatchWhenDisabled(true);
        setRequiresWorld(true);
        setPressToOpen(true);
        // Authoritative write-back needs the ServerPlayer capture:
        // immediate when injected before world entry (ctor), otherwise
        // captured on the first block placement / entity attack /
        // interact (no heap scan since v1.1.0).
        setPreWorldBadge("*INJECT BEFORE WORLD OR ACT ONCE");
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
                case 0: return "Down(-Y)";
                case 1: return "Up(+Y)";
                case 2: return "North(-Z)";
                case 3: return "South(+Z)";
                case 4: return "West(-X)";
                case 5: return "East(+X)";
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
            nbt::TagPtr tree;  // save result, nullptr = unavailable
            nbt::TagPtr blockState;  // {name,states,version}
            std::string note;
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
                info.note = "このビルドではブロックid/BE取得は未対応";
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
                info.note = "Dimension unavailable (see log)";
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
                info.note = "BlockSourceを取得できません（ログ参照）";
                return info;
            }
            void* blockSource =
                reinterpret_cast<GetFn>(getBlockSource)(dimension);
            void* getBlockFn = virtualFn(blockSource, 0x10);       // slot2
            void* getBeFn = virtualFn(blockSource, 0x18);          // slot3
            if (!blockSource || !getBlockFn || !getBeFn) {
                log::warn("BlockNbtKeys: BlockSource={:p} を検証できません",
                          blockSource);
                info.note = "BlockSourceを検証できません（ログ参照）";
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
            // BlockState (facing_direction / rail_direction etc.):
            // the Block carries an embedded serialization
            // CompoundTag {name, states, version} at block+0xf8,
            // and the game's own route clones THAT (MovingBlock
            // save 0x654ec00: clone([this+0x100] + 0xf8)).
            // compoundTagClone (71 RVA 0x3ca0950) is CompoundTag
            // clone, NOT a Block conversion -- passing the Block*
            // itself walks Block+0x08 as a std::map header and
            // crashes in the tag-clone switch (fault RVA
            // 0x3cad18d, rail at (-11,-41,2), 2026-12-21).
            // Fail closed: only call it when block+0xf8 really
            // looks like a CompoundTag (getId == 10).
            if (block && game::P().compoundTagClone != 0) {
                const auto* serTag =
                    static_cast<const std::uint8_t*>(block) + 0xf8;
                if (gamenbt::tagTypeId(serTag) == 10) {
                    using CloneFn = void**(__fastcall*)(const void*,
                                                        void**);
                    void* out = nullptr;
                    auto fn = reinterpret_cast<CloneFn>(
                        game::va(game::P().compoundTagClone));
                    if (fn && mem::inMainModule(
                                  reinterpret_cast<void*>(fn))) {
                        fn(serTag, &out);
                        if (out)
                            info.blockState =
                                gamenbt::readCompound(out);
                        log::info("BlockNbtKeys: BlockState clone "
                                  "out={:p} read={}",
                                  out, info.blockState != nullptr);
                    }
                } else {
                    log::warn("BlockNbtKeys: block+0xf8 is not a "
                              "CompoundTag (id={}), BlockState "
                              "skipped",
                              gamenbt::tagTypeId(serTag));
                }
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
                info.note = "ブロックエンティティの検証に失敗（ログ参照）";
                return info;
            }
            info.hasBe = true;
            info.beTypeId = beType;

            if (game::P().id == "1.26.34.00") {
                // Education: save slot unconfirmed -- id + BE
                // presence/type only, current values unsupported.
                info.note = "Education: 現在値は未対応（save未確定）";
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
                info.note = "現在値を取得できません（ログ参照）";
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
            // tags (existing design, see transfer.hpp). Our own tree
            // copy is what the panel renders / expands.
            info.tree = gamenbt::readCompound(compound);
            if (!info.tree) {
                info.note = "現在値を取得できませんでした（読取失敗）";
            } else if (info.tree->as<nbt::CompoundTag>() &&
                       info.tree->as<nbt::CompoundTag>()->empty()) {
                info.note = saved ? "現在値なし（save結果が空）"
                                  : "saveが失敗を返しました（要実機確認）";
                // Keep the empty root so "+" can add a tag.
            }
            return info;
        }

        // Re-fetch the BE at `pos` for a write (render thread).
        // Returns nullptr when any validation fails.
        [[nodiscard]] void* fetchBe(void* player,
                                    const std::int32_t pos[3]) {
            const auto& e = game::P().entity;
            void* dimension = readPtrAt(player, e.actorDimension);
            void* getBlockSource =
                dimension ? virtualFn(dimension, e.dimensionBlockSourceSlot)
                          : nullptr;
            if (!getBlockSource) return nullptr;
            using GetFn = void*(__fastcall*)(void*);
            void* blockSource =
                reinterpret_cast<GetFn>(getBlockSource)(dimension);
            void* getBeFn =
                blockSource ? virtualFn(blockSource, 0x18) : nullptr;
            if (!getBeFn) return nullptr;
            std::int32_t blockPos[3] = {pos[0], pos[1], pos[2]};
            using GetAtFn = void*(__fastcall*)(void*, const std::int32_t*);
            void* be =
                reinterpret_cast<GetAtFn>(getBeFn)(blockSource, blockPos);
            std::int32_t bePos[3]{};
            if (!be || !readAt(static_cast<const std::uint8_t*>(be), 0x08,
                               bePos) ||
                bePos[0] != pos[0] || bePos[1] != pos[1] ||
                bePos[2] != pos[2]) {
                return nullptr;
            }
            return be;
        }

    } // namespace

    void BlockNbtKeys::rebuildRows(bool hasBlock) {
        hasTarget_ = hasBlock;
        if (!hasBlock) {
            rows_.clear();
        } else if (tree_) {
            rows_ = nbttree::flatten(tree_.get(), expanded_);
            if (rows_.empty()) rows_.push_back(nbttree::noteRow("現在値なし"));
        } else if (!note_.empty()) {
            rows_ = {nbttree::noteRow(note_)};
        } else {
            rows_ = {nbttree::noteRow(beKnown_ && !hasBe_
                                          ? "ブロックエンティティなし"
                                          : "現在値を取得できませんでした")};
        }
        scroll_ = std::clamp(scroll_, 0, maxScroll());
    }

    void BlockNbtKeys::refreshTarget() {
        head_.clear();
        status_.clear();
        scroll_ = 0;
        tree_.reset();
        note_.clear();
        expanded_.clear();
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
        pos_[0] = pos[0];
        pos_[1] = pos[1];
        pos_[2] = pos[2];
        // Prefer the authoritative (integrated-server) side: the
        // client-copy BE does not carry container contents, so a
        // chest's Items never showed up from the client Dimension.
        void* auth = player::authoritativePlayer();
        authoritative_ = auth != nullptr;
        TargetInfo info =
            lookupTarget(auth ? auth : player, level, pos);
        if (info.blockState) {
            if (!info.tree)
                info.tree = std::make_unique<nbt::CompoundTag>();
            if (auto* root = info.tree->as<nbt::CompoundTag>()) {
                // BlockState first: it is what facing etc. live in.
                auto merged = std::make_unique<nbt::CompoundTag>();
                merged->put("BlockState", std::move(info.blockState));
                for (const auto& [k, v] : root->entries())
                    merged->put(k, v->clone());
                info.tree = std::move(merged);
            }
        }
        blockId_ = info.blockId;
        beKnown_ = info.beKnown;
        hasBe_ = info.hasBe;
        beTypeId_ = info.beTypeId;
        tree_ = std::move(info.tree);
        note_ = std::move(info.note);
        std::string beText;
        if (hasBe_) {
            const char* name = beTypeName(beTypeId_);
            beText = name[0] ? std::format("BE: {} (type id {})", name,
                                           beTypeId_)
                             : std::format("BE: type id {}", beTypeId_);
        } else {
            beText = beKnown_ ? "No BE" : "BE unknown";
        }
        head_ = std::format("{} ({}, {}, {}) 面={}({}) type={} {}",
                            blockId_.empty() ? "id unknown" : blockId_,
                            pos[0], pos[1], pos[2], face, faceName(face),
                            hit.type, beText);
        rebuildRows(true);
    }

    // ---------------------------------------------------------------- input
    bool BlockNbtKeys::handleChar(std::uint32_t codepoint) {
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

    void BlockNbtKeys::startEdit(const Row& row, bool add) {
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

    void BlockNbtKeys::commitEdit() {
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
            log::warn("BlockNbtKeys: edit failed: {}", err);
            return;
        }
        if (editAdd_) expanded_.insert(editPath_);
        if (!applyTree(&err)) {
            flash_ = "x write failed: " + err;
            flashUntil_ = GetTickCount64() + 4000;
            log::warn("BlockNbtKeys: write failed: {}", err);
        } else {
            flash_ = "OK written";
            flashUntil_ = GetTickCount64() + 3000;
        }
        rebuildRows(hasTarget_);
    }

    bool BlockNbtKeys::handleKey(int vk) {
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

    void BlockNbtKeys::handleRowClick(int idx, float mx) {
        if (editing_) commitEdit();
        const Row& row = rows_[static_cast<std::size_t>(idx)];
        const auto L = computeLayout(draw::virtualScreen());
        const float toggleRight = nbttree::toggleRight(L.list.x, row);
        const draw::Rect rect{L.list.x, 0.0f, L.list.w, kRowH};
        const auto geom = nbttree::rowGeom(row, rect, kTextSize);
        const bool inStates =
            row.path.starts_with("BlockState\x1f" "states");
        const bool readOnly =
            (row.path.starts_with("BlockState") && !inStates) ||
            (row.depth == 1 &&
             (row.key == "id" || row.key == "x" || row.key == "y" ||
              row.key == "z"));
        if (readOnly && mx >= geom.value.x) {
            flash_ = "read-only (BlockState name/version, id/x/y/z)";
            flashUntil_ = GetTickCount64() + 3000;
            return;
        }
        if (row.canAdd && mx >= geom.plus.x) {
            startEdit(row, true);
            return;
        }
        if (row.expandable && mx < toggleRight) {
            // Expand/collapse only; scroll_ is kept (clamped in
            // rebuildRows) so the view does not jump.
            if (!expanded_.erase(row.path)) expanded_.insert(row.path);
            rebuildRows(hasTarget_);
            return;
        }
        if (row.editable && geom.hasValue && mx >= geom.value.x) {
            startEdit(row, false);
        }
    }



    bool BlockNbtKeys::applyTree(std::string* err) {
        if (!tree_) {
            if (err) *err = "no tree";
            return false;
        }
        auto* root = tree_->as<nbt::CompoundTag>();
        if (!root) {
            if (err) *err = "root is not Compound";
            return false;
        }
        // BlockState edit: re-place the block with all states via
        // /setblock. Refused when a BE is present -- replacing the
        // block would drop its contents (chest Items etc.).
        if (editPath_.starts_with("BlockState")) {
            if (hasBe_) {
                if (err)
                    *err = "BlockState edit refused: BE contents would "
                           "be lost by /setblock";
                return false;
            }
            const auto* bs = root->getCompound("BlockState");
            const auto* states = bs ? bs->getCompound("states") : nullptr;
            const auto* name = bs ? bs->getString("name") : nullptr;
            if (!states || !name || name->value.empty()) {
                if (err) *err = "BlockState name/states unavailable";
                return false;
            }
            std::string cmd = std::format("/setblock {} {} {} {} [",
                                          pos_[0], pos_[1], pos_[2],
                                          name->value);
            bool first = true;
            for (const auto& [k, v] : states->entries()) {
                if (!first) cmd += ",";
                first = false;
                cmd += "\"" + k + "\"=";
                if (const auto* str = v->as<nbt::StringTag>())
                    cmd += "\"" + str->value + "\"";
                else if (const auto* b = v->as<nbt::ByteTag>())
                    cmd += b->value ? "true" : "false";
                else
                    cmd += v->toSnbt();
            }
            cmd += "]";
            log::info("BlockNbtKeys: state edit {}", cmd);
            if (!chatinput::sendLine(cmd)) {
                if (err) *err = "setblock send failed";
                return false;
            }
            return true;
        }
        // BE value edit / add: rebuild the save compound without
        // our synthetic BlockState entry and hand it to
        // BlockActor::load (vtable slot1) on the authoritative
        // side with a default DataLoadHelper (stack object:
        // vtable + zeroed fields, as the chunk loader builds it).
        if (!hasBe_) {
            if (err) *err = "no BE at target";
            return false;
        }
        if (game::P().dataLoadHelperVtable == 0) {
            if (err) *err = "BE write unsupported on this build";
            return false;
        }
        void* auth = player::authoritativePlayer();
        if (!auth) {
            if (err) *err = "authoritative player unavailable";
            return false;
        }
        auto clean = std::make_unique<nbt::CompoundTag>();
        for (const auto& [k, v] : root->entries()) {
            if (k != "BlockState") clean->put(k, v->clone());
        }
        void* built = nullptr;
        std::string note;
        if (!tagbuild::buildAndVerify(*clean, &built, &note)) {
            if (err) *err = note;
            return false;
        }
        void* be = fetchBe(auth, pos_);
        void* level = readPtrAt(
            auth, game::P().entity.actorLevel);
        void* loadFn = be ? virtualFn(be, 0x08) : nullptr;  // slot1
        if (!be || !level || !loadFn) {
            if (err) *err = "BE/Level/load unavailable (see log)";
            log::warn("BlockNbtKeys: write fetch be={:p} level={:p} "
                      "load={:p}",
                      be, level, loadFn);
            return false;
        }
        struct Helper {
            void*         vtable;
            std::uint64_t pad[7]{};
        };
        Helper helper{game::va(game::P().dataLoadHelperVtable)};
        using LoadFn = void(__fastcall*)(void*, void*, void*, void*);
        reinterpret_cast<LoadFn>(loadFn)(be, level, built, &helper);
        log::info("BlockNbtKeys: BE load applied pos=({},{},{}) "
                  "entries={}",
                  pos_[0], pos_[1], pos_[2], clean->size());
        return true;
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
             "BlockNbtKeys (looked-at block BE)", kText, kTitleSize,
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
             "Click value: EDIT   + : ADD TAG   R=RELOAD   Enter=OK",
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
        text(Rect{L.footer.x + 4.0f, L.footer.y, L.footer.w - 8.0f,
                  L.footer.h},
             flashOn ? flash_
                     : std::string("Esc: CLOSE / Wheel, Up/Down: Scroll"),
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

