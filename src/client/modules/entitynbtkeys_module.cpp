//
// Moonlit Client - EntityNbtKeys UI (looked-at / nearest entity NBT)
//
#include "entitynbtkeys_module.hpp"

#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"
#include "../game.hpp"
#include "../gamenbt.hpp"
#include "../instance.hpp"
#include "../player.hpp"
#include "../tagbuild.hpp"
#include "../transfer.hpp"
#include "blocknbtkeys_module.hpp"
#include "clickgui.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "nbtkeys_module.hpp"
#include "ui_common.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <format>
#include <utility>

namespace mc::modules {
    namespace {
        constexpr float kTextSize  = 9.0f;
        constexpr float kTitleSize = 10.0f;
        constexpr float kTitleH    = 18.0f;
        constexpr float kHeaderH   = 30.0f;
        constexpr float kRowH      = 19.0f;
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

        EntityNbtKeys* g_instance = nullptr;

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
            L.list = draw::Rect{x + kPad, listTop, w - 2.0f * kPad - kSbW,
                                listH};
            L.rows = std::max(1, static_cast<int>(listH / kRowH));
            L.footer = draw::Rect{x + kPad, y + h - kFooterH + 1.0f,
                                  w - 2.0f * kPad, kFooterH - 2.0f};
            return L;
        }

        template <typename T>
        bool readAt(const void* base, std::ptrdiff_t off, T& out) {
            if (!base) return false;
            const auto* p = static_cast<const std::uint8_t*>(base) + off;
            return mem::safeRead(p, &out, sizeof(out));
        }

        [[nodiscard]] void* readPtrAt(const void* base,
                                      std::ptrdiff_t off) {
            void* v = nullptr;
            return readAt(base, off, v) ? v : nullptr;
        }

        // Actor layout (findings-entity-list.md): +0x10 registry
        // pools, +0x18 entity id, removed flag from the TickFreeze
        // layout (71/Preview/Education all +0x299 measured).
        constexpr std::ptrdiff_t kActorPools = 0x10;
        constexpr std::ptrdiff_t kActorId    = 0x18;
        constexpr std::uint32_t  kNoEntity   = 0xffffffffu;
        constexpr std::uint32_t  kActorOwnerHash = 0x85b93800u;

        [[nodiscard]] bool actorPosition(void* actor, float out[3]) {
            const void* pos = readPtrAt(
                actor, game::P().entity.actorPosition);
            if (!pos) return false;
            return readAt(pos, 0, out[0]) && readAt(pos, 4, out[1]) &&
                   readAt(pos, 8, out[2]) && std::isfinite(out[0]) &&
                   std::isfinite(out[1]) && std::isfinite(out[2]);
        }

        struct Candidate {
            void*         actor{nullptr};
            std::uint32_t id{kNoEntity};
            float         pos[3]{};
            float         dist2{0.0f};
        };

        // Walks the ActorOwnerComponent storage of `pools`
        // (findings-entity-list.md): dense_map buckets/nodes are
        // read inline -- the pool getter is never called, it would
        // create a missing storage. Packed ids at storage+0x20,
        // payload Actor* pages at storage+0x50 (128 per page).
        // Every entry is revalidated (id + pools read back).
        [[nodiscard]] std::vector<Candidate> enumerateActors(
            void* pools, const float origin[3],
            std::uint32_t excludeId) {
            std::vector<Candidate> out;
            void* bucketsBegin = readPtrAt(pools, 0x48);
            void* bucketsEnd   = readPtrAt(pools, 0x50);
            void* nodesBegin   = readPtrAt(pools, 0x68);
            void* nodesEnd     = readPtrAt(pools, 0x70);
            if (!bucketsBegin || !bucketsEnd || !nodesBegin ||
                !nodesEnd || bucketsEnd <= bucketsBegin ||
                nodesEnd <= nodesBegin) {
                return out;
            }
            const std::size_t bucketCount =
                (static_cast<const std::uint8_t*>(bucketsEnd) -
                 static_cast<const std::uint8_t*>(bucketsBegin)) /
                sizeof(std::int64_t);
            const std::size_t nodeCount =
                (static_cast<const std::uint8_t*>(nodesEnd) -
                 static_cast<const std::uint8_t*>(nodesBegin)) /
                0x20;
            if (bucketCount == 0 || bucketCount > (1u << 20) ||
                (bucketCount & (bucketCount - 1)) != 0 ||
                nodeCount > (1u << 20) ||
                !mem::isReadable(bucketsBegin,
                                 bucketCount * sizeof(std::int64_t)) ||
                !mem::isReadable(nodesBegin, nodeCount * 0x20)) {
                return out;
            }
            void* storage = nullptr;
            std::int64_t index = -1;
            if (!readAt(bucketsBegin,
                        static_cast<std::ptrdiff_t>(
                            (kActorOwnerHash & (bucketCount - 1)) *
                            sizeof(std::int64_t)),
                        index)) {
                return out;
            }
            for (int guard = 0; index >= 0 && guard < 4096; ++guard) {
                if (static_cast<std::size_t>(index) >= nodeCount) break;
                const auto* node =
                    static_cast<const std::uint8_t*>(nodesBegin) +
                    static_cast<std::size_t>(index) * 0x20;
                std::int64_t  next = -1;
                std::uint32_t hash = 0;
                void*         value = nullptr;
                if (!readAt(node, 0x00, next) ||
                    !readAt(node, 0x08, hash) ||
                    !readAt(node, 0x10, value)) {
                    break;
                }
                if (hash == kActorOwnerHash) {
                    storage = value;
                    break;
                }
                index = next;
            }
            if (!storage) return out;
            void* packedBegin = readPtrAt(storage, 0x20);
            void* packedEnd   = readPtrAt(storage, 0x28);
            void* pagesBegin  = readPtrAt(storage, 0x50);
            if (!packedBegin || !packedEnd || !pagesBegin ||
                packedEnd < packedBegin) {
                return out;
            }
            const std::size_t count =
                (static_cast<const std::uint8_t*>(packedEnd) -
                 static_cast<const std::uint8_t*>(packedBegin)) /
                sizeof(std::uint32_t);
            if (count > 200000 ||
                !mem::isReadable(packedBegin,
                                 count * sizeof(std::uint32_t))) {
                return out;
            }
            const std::ptrdiff_t removedOff =
                game::P().tickFreeze.actorRemoved;
            for (std::size_t i = 0; i < count; ++i) {
                std::uint32_t id = kNoEntity;
                if (!readAt(packedBegin,
                            static_cast<std::ptrdiff_t>(i * 4), id) ||
                    id >= 0xfffc0000u || id == excludeId) {
                    continue;
                }
                void* page = readPtrAt(
                    pagesBegin,
                    static_cast<std::ptrdiff_t>((i >> 7) * 8));
                void* actor = page ? readPtrAt(
                                         page,
                                         static_cast<std::ptrdiff_t>(
                                             (i & 0x7f) * 8))
                                   : nullptr;
                if (!actor || mem::inMainModule(actor)) continue;
                std::uint32_t actorId = kNoEntity;
                void*         actorPools = nullptr;
                std::uint8_t  removed = 1;
                float         pos[3]{};
                if (!readAt(actor, kActorId, actorId) ||
                    actorId != id ||
                    !readAt(actor, kActorPools, actorPools) ||
                    actorPools != pools ||
                    !readAt(actor, removedOff, removed) ||
                    removed != 0 || !actorPosition(actor, pos)) {
                    continue;
                }
                Candidate c;
                c.actor = actor;
                c.id = id;
                c.pos[0] = pos[0];
                c.pos[1] = pos[1];
                c.pos[2] = pos[2];
                const float dx = pos[0] - origin[0];
                const float dy = pos[1] - origin[1];
                const float dz = pos[2] - origin[2];
                c.dist2 = dx * dx + dy * dy + dz * dz;
                out.push_back(c);
            }
            return out;
        }

        [[nodiscard]] bool verifyFn(const char* name,
                                    std::uintptr_t fileVa,
                                    const char* signature) {
            void* target = fileVa ? game::va(fileVa) : nullptr;
            if (!target || !signature) return false;
            const auto pattern = mem::Pattern::parse(signature);
            const bool ok = pattern &&
                            mem::isReadable(target, pattern->size()) &&
                            pattern->matchesAt(
                                static_cast<const std::uint8_t*>(target));
            if (!ok) {
                log::error("EntityNbtKeys: {} ({:p}) のバイト列が"
                           "シグネチャと一致しないため使いません",
                           name, target);
            }
            return ok;
        }
    } // namespace

    EntityNbtKeys::EntityNbtKeys()
        : IModule("EntityNbtKeys", Category::Visual,
                  "視点先（無ければ最寄り）エンティティの現在値だけを"
                  "表示します（辞書・雛形なし）。Root/型バッジ付き"
                  "ツリー表示。値クリックで書き換え、+でタグ追加。"
                  "書き戻しは通常版1.26.71.01のみ（Preview/Educationは"
                  "表示のみ）。プレイヤー自身は対象外です。") {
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

    EntityNbtKeys* EntityNbtKeys::instance() { return g_instance; }

    void EntityNbtKeys::requestOpen() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Open;
    }

    void EntityNbtKeys::requestClose() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Close;
    }

    void EntityNbtKeys::requestToggle() {
        std::scoped_lock lock(requestMutex_);
        pending_.kind = Request::Kind::Toggle;
    }

    void EntityNbtKeys::applyRequest() {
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
                    log::warn("EntityNbtKeys: 機能が無効のため UI を"
                              "開けません");
                    break;
                }
                openNow();
                break;
            case Request::Kind::Close: closeNow(); break;
            case Request::Kind::Toggle:
                if (open_) {
                    closeNow();
                } else if (!enabled()) {
                    log::warn("EntityNbtKeys: 機能が無効のため UI を"
                              "開けません");
                } else {
                    openNow();
                }
                break;
        }
    }

    void EntityNbtKeys::onEnable() {
        log::info("EntityNbtKeys: 機能を有効化 (ウィンドウは閉じたまま)");
    }

    void EntityNbtKeys::onDisable() {
        if (open_) closeNow();
    }

    void EntityNbtKeys::openNow() {
        draggingScrollbar_ = false;
        scroll_ = 0;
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
        if (auto* editor = HudEditor::instance();
            editor && editor->isOpen()) {
            editor->setEnabled(false);
        }
        if (auto* nbtkeys = NbtKeys::instance();
            nbtkeys && nbtkeys->isOpen()) {
            nbtkeys->requestClose();
        }
        if (auto* block = BlockNbtKeys::instance();
            block && block->isOpen()) {
            block->requestClose();
        }
        open_ = true;
        // Snapshot the target NOW: opening releases the cursor, so
        // the aim (and HitResult) no longer follows the view.
        refreshTarget();
        log::info("EntityNbtKeys: UI を開きます");
    }

    void EntityNbtKeys::closeNow() {
        if (!open_) return;
        open_ = false;
        draggingScrollbar_ = false;
        log::info("EntityNbtKeys: UI を閉じました");
    }

    int EntityNbtKeys::visibleRows() const {
        return computeLayout(draw::virtualScreen()).rows;
    }

    int EntityNbtKeys::maxScroll() const {
        return std::max(0, static_cast<int>(rows_.size()) - visibleRows());
    }

    int EntityNbtKeys::indexAt(float mx, float my) const {
        const auto L = computeLayout(draw::virtualScreen());
        if (!L.list.contains(mx, my)) return -1;
        const int r = static_cast<int>((my - L.list.y) / kRowH);
        if (r < 0 || r >= L.rows) return -1;
        const int idx = scroll_ + r;
        if (idx < 0 || idx >= static_cast<int>(rows_.size())) return -1;
        return idx;
    }

    bool EntityNbtKeys::writable() const {
        // Write-back needs the authoritative entity plus the
        // default DataLoadHelper vtable (pinned on 71 only).
        return authoritative_ && hasTarget_ &&
               game::P().actorLoad != 0 &&
               game::P().dataLoadHelperVtable != 0;
    }

    void EntityNbtKeys::rebuildRows(bool hasTarget) {
        hasTarget_ = hasTarget;
        if (!hasTarget) {
            rows_.clear();
        } else if (tree_) {
            rows_ = nbttree::flatten(tree_.get(), expanded_);
            if (rows_.empty())
                rows_.push_back(nbttree::noteRow("現在値なし"));
        } else {
            rows_ = {nbttree::noteRow("現在値を取得できませんでした")};
        }
        scroll_ = std::clamp(scroll_, 0, maxScroll());
    }

    void EntityNbtKeys::refreshTarget() {
        head_.clear();
        status_.clear();
        scroll_ = 0;
        tree_.reset();
        expanded_.clear();
        target_ = nullptr;
        targetPools_ = nullptr;
        targetId_ = kNoEntity;
        authoritative_ = false;

        void* local = instance::localPlayer();
        void* auth = player::authoritativePlayer();
        void* self = auth ? auth : local;
        if (!self || game::P().actorSave == 0) {
            status_ = game::P().actorSave == 0
                          ? "このビルドではエンティティNBT未対応です"
                          : "ワールド外のため取得できません";
            rebuildRows(false);
            return;
        }
        authoritative_ = auth != nullptr;
        void* pools = readPtrAt(self, kActorPools);
        std::uint32_t selfId = kNoEntity;
        float selfPos[3]{};
        if (!pools || !readAt(self, kActorId, selfId) ||
            !actorPosition(self, selfPos)) {
            status_ = "エンティティ一覧を取得できません（ログ参照）";
            log::warn("EntityNbtKeys: pools={:p} selfId={}", pools,
                      selfId);
            rebuildRows(false);
            return;
        }

        // Looked-at entity: HitResult A type=1 + hitPos, matched
        // to the enumerated entity nearest the hit point. The
        // WeakEntityRef at A+0x38 is not locked (its lock ABI is
        // only pinned on 71); position matching works everywhere
        // and cannot hand us a stale pointer.
        bool lookingAtEntity = false;
        float hitPos[3]{};
        void* level = readPtrAt(
            local, game::P().entity.actorLevel);
        void* pair = level ? readPtrAt(level, 0x1e8) : nullptr;
        if (pair && mem::isReadable(pair, 0x88)) {
            std::int32_t type = 3;
            if (readAt(pair, 0x18, type) && type == 1 &&
                readAt(pair, 0x2c, hitPos[0]) &&
                readAt(pair, 0x30, hitPos[1]) &&
                readAt(pair, 0x34, hitPos[2]) &&
                std::isfinite(hitPos[0]) && std::isfinite(hitPos[1]) &&
                std::isfinite(hitPos[2])) {
                lookingAtEntity = true;
            }
        }

        const float* origin = lookingAtEntity ? hitPos : selfPos;
        auto candidates = enumerateActors(pools, origin, selfId);
        // Also exclude the other-side self id (client/server ids
        // can differ; the same human must never be the target).
        if (auth && local && auth != local) {
            std::uint32_t localId = kNoEntity;
            if (readAt(local, kActorId, localId) && localId != selfId) {
                std::erase_if(candidates, [&](const Candidate& c) {
                    return c.id == localId;
                });
            }
        }
        if (candidates.empty()) {
            status_ = "近くにエンティティがいません"
                      "（プレイヤー自身は対象外）";
            rebuildRows(false);
            return;
        }
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b) {
                      return a.dist2 < b.dist2;
                  });
        const Candidate& pick = candidates.front();
        const float pickDist = std::sqrt(pick.dist2);
        // Looked-at matching must be tight; nearest fallback is
        // capped so a far-away mob is never picked by surprise.
        const float limit = lookingAtEntity ? 4.0f : 32.0f;
        if (pickDist > limit) {
            status_ = lookingAtEntity
                          ? "視点先エンティティを特定できませんでした"
                          : "32ブロック以内にエンティティがいません";
            log::warn("EntityNbtKeys: nearest dist={:.2f} limit={} "
                      "looking={} candidates={}",
                      pickDist, limit, lookingAtEntity,
                      candidates.size());
            rebuildRows(false);
            return;
        }
        target_ = pick.actor;
        targetPools_ = pools;
        targetId_ = pick.id;

        if (!verifyFn("Actor save", game::P().actorSave,
                      game::P().actorSaveSig)) {
            status_ = "Actor saveを検証できません（ログ参照）";
            rebuildRows(false);
            return;
        }
        void* compound = transfer::createEmptyCompound();
        if (!compound) {
            status_ = "現在値を取得できません（compound生成失敗）";
            rebuildRows(false);
            return;
        }
        using SaveFn = void(__fastcall*)(void*, void*);
        reinterpret_cast<SaveFn>(game::va(game::P().actorSave))(
            target_, compound);
        const std::size_t entries = gamenbt::entryCount(compound);
        tree_ = gamenbt::readCompound(compound);
        // The compound is leaked: no verified free path for game
        // tags (existing design, see transfer.hpp).
        log::info("EntityNbtKeys: target={:p} id={} dist={:.2f} "
                  "looking={} auth={} entries={} candidates={}",
                  target_, targetId_, pickDist, lookingAtEntity,
                  authoritative_, entries, candidates.size());
        std::string identifier;
        if (tree_) {
            if (const auto* root = tree_->as<nbt::CompoundTag>()) {
                if (const auto* id = root->getString("identifier")) {
                    identifier = id->value;
                }
            }
        }
        head_ = std::format(
            "{} id={} ({:.1f}, {:.1f}, {:.1f}) 距離{:.1f} {}{}",
            identifier.empty() ? "entity" : identifier, targetId_,
            pick.pos[0], pick.pos[1], pick.pos[2], pickDist,
            lookingAtEntity ? "視点先" : "最寄り",
            writable() ? "" : " [表示のみ]");
        if (!tree_) {
            status_ = "現在値を取得できませんでした（読取失敗）";
        }
        rebuildRows(true);
    }

    bool EntityNbtKeys::handleChar(std::uint32_t codepoint) {
        if (!enabled() || !open_) return false;
        if (!editing_) return true;
        if (codepoint < 0x20 || codepoint == 0x7f) return true;
        if (editFresh_) { editText_.clear(); editFresh_ = false; }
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

    void EntityNbtKeys::startEdit(const Row& row, bool add) {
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

    void EntityNbtKeys::commitEdit() {
        if (!editing_) return;
        editing_ = false;
        if (!tree_) return;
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
            log::warn("EntityNbtKeys: edit failed: {}", err);
            return;
        }
        if (editAdd_) expanded_.insert(editPath_);
        if (!applyTree(&err)) {
            flash_ = "x write failed: " + err;
            flashUntil_ = GetTickCount64() + 4000;
            log::warn("EntityNbtKeys: write failed: {}", err);
        } else {
            flash_ = "OK written";
            flashUntil_ = GetTickCount64() + 3000;
        }
        rebuildRows(hasTarget_);
    }

    bool EntityNbtKeys::handleKey(int vk) {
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
            return true;
        }
        if (vk == VK_INSERT) return false;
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

    void EntityNbtKeys::handleRowClick(int idx, float mx) {
        if (editing_) commitEdit();
        const Row& row = rows_[static_cast<std::size_t>(idx)];
        const auto L = computeLayout(draw::virtualScreen());
        const float toggleRight = nbttree::toggleRight(L.list.x, row);
        const draw::Rect rect{L.list.x, 0.0f, L.list.w, kRowH};
        const auto geom = nbttree::rowGeom(row, rect, kTextSize);
        // Identity / position keys are read-only: rewriting them
        // through load would desync the registry or teleport the
        // entity without the usual bookkeeping.
        const bool readOnly =
            row.depth == 1 &&
            (row.key == "identifier" || row.key == "UniqueID" ||
             row.key == "Pos" || row.key == "Rotation");
        if (readOnly && mx >= geom.value.x) {
            flash_ = "read-only (identifier/UniqueID/Pos/Rotation)";
            flashUntil_ = GetTickCount64() + 3000;
            return;
        }
        if (!writable() && ((row.canAdd && mx >= geom.plus.x) ||
                            (row.editable && geom.hasValue &&
                             mx >= geom.value.x))) {
            flash_ = "表示のみ (書き戻しは通常版1.26.71.01の"
                     "統合サーバーのみ)";
            flashUntil_ = GetTickCount64() + 4000;
            return;
        }
        if (row.canAdd && mx >= geom.plus.x) {
            startEdit(row, true);
            return;
        }
        if (row.expandable && mx < toggleRight) {
            if (!expanded_.erase(row.path)) expanded_.insert(row.path);
            rebuildRows(hasTarget_);
            return;
        }
        if (row.editable && geom.hasValue && mx >= geom.value.x) {
            startEdit(row, false);
        }
    }

    bool EntityNbtKeys::applyTree(std::string* err) {
        if (!tree_) {
            if (err) *err = "no tree";
            return false;
        }
        if (!writable()) {
            if (err)
                *err = "write unsupported here (display only)";
            return false;
        }
        auto* root = tree_->as<nbt::CompoundTag>();
        if (!root) {
            if (err) *err = "root is not Compound";
            return false;
        }
        // Revalidate the snapshot target before calling into the
        // game: same pointer must still carry the same id, pools
        // and a clear removed flag.
        std::uint32_t id = kNoEntity;
        void* pools = nullptr;
        std::uint8_t removed = 1;
        if (!target_ || !readAt(target_, kActorId, id) ||
            id != targetId_ ||
            !readAt(target_, kActorPools, pools) ||
            pools != targetPools_ ||
            !readAt(target_, game::P().tickFreeze.actorRemoved,
                    removed) ||
            removed != 0) {
            if (err) *err = "target entity is gone (press R)";
            return false;
        }
        if (!verifyFn("Actor load", game::P().actorLoad,
                      game::P().actorLoadSig)) {
            if (err) *err = "Actor load signature mismatch";
            return false;
        }
        void* built = nullptr;
        std::string note;
        if (!tagbuild::buildAndVerify(*root, &built, &note)) {
            if (err) *err = note;
            return false;
        }
        struct Helper {
            void*         vtable;
            std::uint64_t pad[7]{};
        };
        Helper helper{game::va(game::P().dataLoadHelperVtable)};
        using LoadFn = bool(__fastcall*)(void*, void*, void*);
        const bool ok = reinterpret_cast<LoadFn>(
            game::va(game::P().actorLoad))(target_, built, &helper);
        log::info("EntityNbtKeys: Actor load applied id={} ok={} "
                  "entries={}",
                  targetId_, ok, root->size());
        if (!ok && err) *err = "Actor load returned false";
        return ok;
    }

    void EntityNbtKeys::drawPanel() {
        using namespace draw;
        const auto vs = virtualScreen();
        const auto L = computeLayout(vs);
        const auto& in = gameinput::state();

        uikit::roundedBox(L.panel, kPanel, kBorder, 1.0f,
                          uikit::kRadiusPanel);
        fillRoundedRect(Rect{L.title.x + 1.0f, L.title.y + 1.0f,
                             L.title.w - 2.0f, L.title.h - 1.0f},
                        kTitle, uikit::kRadiusPanel - 1.0f, Corners::Top);
        fillRect(Rect{L.title.x + 1.0f, L.title.bottom() - 1.0f,
                      L.title.w - 2.0f, 1.0f},
                 kAccent);
        text(Rect{L.title.x + 4.0f, L.title.y, L.title.w - kCloseW - 6.0f,
                  L.title.h},
             "EntityNbtKeys (looked-at / nearest entity)", kText,
             kTitleSize, Align::Left, false);
        const bool closeHover = L.close.contains(in.mouseX, in.mouseY);
        if (closeHover)
            fillRoundedRect(L.close, kHover, uikit::kRadiusControl);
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
                 status_.empty() ? "表示できる現在値がありません"
                                 : status_,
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
            fillRoundedRect(Rect{trackX, thumbY, 4.0f, thumbH}, kAccent,
                            2.0f);
        }

        fillRoundedRect(L.footer, kTitle, uikit::kRadiusControl);
        const bool flashOn =
            !flash_.empty() && GetTickCount64() < flashUntil_;
        text(Rect{L.footer.x + 4.0f, L.footer.y, L.footer.w - 8.0f,
                  L.footer.h},
             flashOn ? flash_
                     : std::string("Esc: CLOSE / Wheel, Up/Down: Scroll"),
             flashOn ? kAccent : kDim, kTextSize - 1.0f, Align::Left,
             false);
    }

    void EntityNbtKeys::onRenderPost() {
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
                scroll_ = static_cast<int>(
                    t * static_cast<float>(maxScroll()) + 0.5f);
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
