//
// Moonlit NBT Client - the `.nbt` / `.eject` command layer (see commands.hpp)
//
#include "commands.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "../core/msvc_string.hpp"
#include "binds.hpp"
#include "clipboard.hpp"
#include "creative_label.hpp"
#include "diagout.hpp"
#include "eject.hpp"
#include "gamechat.hpp"
#include "game.hpp"
#include "hotkeys.hpp"
#include "item_finder.hpp"
#include "itemreg.hpp"

#include "overlay.hpp"
#include "player.hpp"
#include "transfer.hpp"
#include "uilink.hpp"

#include <windows.h>

#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <vector>

namespace mc::commands {
    namespace {

        std::mutex               g_queueMutex;
        std::vector<std::string> g_queue;

        // Installed by the client (see commands.hpp): the parser itself must not
        // link the module system, because the tests link this file without it.
        std::function<bool(const std::string&)> g_moduleChecker;

        // Trim ASCII whitespace from both ends.
        std::string trim(std::string s) {
            const auto notSpace = [](unsigned char c) { return c != ' ' && c != '\t' && c != '\r' && c != '\n'; };
            while (!s.empty() && !notSpace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
            while (!s.empty() && !notSpace(static_cast<unsigned char>(s.back()))) s.pop_back();
            return s;
        }

        std::string lower(std::string s) {
            for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        // --------------------------------------------------------------- item
        // Shared precondition for save/load/snbt: the player must be holding a
        // REAL inventory stack.
        //
        // Two distinct mistakes are caught, and both used to be silent: a pointer
        // that is not an ItemStack at all (this crashed the game once), and the
        // game's STATIC empty stack, which an empty hand returns and which must
        // never be written to.
        void* requireHeldItem(const char* what) {
            void* item = player::selectedItem();
            if (!item) {
                sayFail(std::format("{}: 手持ちアイテムを取得できません "
                                    "(ワールドに入っていますか?)", what));
                return nullptr;
            }
            if (!player::isHeapItemStack(item)) {
                sayFail(std::format("{}: 手にアイテムを持っていません", what));
                return nullptr;
            }
            log::info("[cmd] {}: selectedItem={:p}", what, item);
            return item;
        }

        // Splits "a b c" into {"a","b","c"}.
        std::vector<std::string> words(const std::string& s) {
            std::vector<std::string> out;
            std::string cur;
            for (char c : s) {
                if (c == ' ' || c == '\t') {
                    if (!cur.empty()) { out.push_back(cur); cur.clear(); }
                } else {
                    cur.push_back(c);
                }
            }
            if (!cur.empty()) out.push_back(cur);
            return out;
        }

    } // namespace

    // ------------------------------------------------------------------ output
    //
    // The CHAT is the primary channel (the objective). The overlay stays as the
    // fallback so the player is never left without an answer -- reporting a
    // failure as "no output at all" is the one outcome that must not happen.
    void say(const std::string& msg) {
        log::info("[cmd] {}", msg);
        diagout::write(msg);
        if (!chat::post(msg)) ui::toast(msg);
    }

    void sayOk(const std::string& msg) {
        log::info("[cmd] {}", msg);
        diagout::write(msg);
        if (!chat::post("§a[Moonlit] " + msg)) ui::ok(msg);
    }

    void sayFail(const std::string& msg) {
        log::error("[cmd] {}", msg);
        diagout::write(msg);
        if (!chat::post("§c[Moonlit] " + msg)) ui::fail(msg);
    }

    // ---------------------------------------------------------------- prefixes
    //
    // Builds a canonical form of a chat line: trimmed, lower-cased, and with a
    // leading chat-opener artifact removed.
    //
    // THE ARTIFACT: the game's chat opens on 'T', and the opener keystroke can
    // land INSIDE the text box when the box and the keystroke race (the test
    // harness drives both with synthetic input, but a fast typist hits the same
    // race). The result is a line like `t.nbt help`, which is not our prefix and
    // WOULD be forwarded to the server -- exactly what must never happen.
    //
    // Stripping leading 't' or '/' before the prefix check is therefore a
    // SAFETY measure, not a convenience. It can only ever move a line INTO the
    // intercepted set, never out of it, so it cannot leak a command. A player who
    // genuinely wants to send the literal text `t.nbt help` to the server is
    // unaffected in practice because the client owns the `.nbt` namespace.
    // The chat prefixes this client owns. Everything here is intercepted and
    // never reaches the server, so the list must stay in one place: the same
    // predicate is used by `canonical`, `isClientCommand` and the packet hook.
    //
    // WORD BOUNDARY. A prefix matches only when the character after it is a
    // separator (or the line ends there). Without that, `.giveaway` was owned by
    // `.give`, swallowed, and then silently dropped because `executeNow` matches
    // the whole word. Unknown `.` commands are deliberately NOT owned: they are
    // ordinary chat and are allowed through (fail-open), while every KNOWN
    // prefix is fail-closed (never forwarded, even if execution fails).
    bool ownsPrefix(const std::string& t) {
        // Longer prefixes first, so `.itemlist` is not shadowed by `.item`.
        for (const char* prefix : {".itemlist", ".items", ".item", ".nbt", ".give",
                                   ".bind", ".help", ".eject"}) {
            const std::string_view p{prefix};
            if (t.rfind(p, 0) != 0) continue;
            if (t.size() == p.size()) return true;
            const char next = t[p.size()];
            if (next == ' ' || next == '\t' || next == '\r' || next == '\n') return true;
        }
        return false;
    }

    std::string canonical(const std::string& line) {
        std::string t = lower(trim(line));
        // Skip a leading chat-opener artifact: at most ONE 't' (which opens the
        // chat box) and at most ONE '/' (which starts a slash command), in either
        // order. That is exactly what the race can produce.
        //
        // The bound matters: 'tt.nbt' is a plausible thing for a player to type
        // and must survive, while 't/.nbt' is a clear artifact and must not be
        // forwarded. Allowing an arbitrary run of opener characters would wrongly
        // capture the former.
        std::size_t i = 0;
        bool sawT = false, sawSlash = false;
        while (i < t.size() && i < 2) {
            if (t[i] == 't' && !sawT) { sawT = true; ++i; continue; }
            if (t[i] == '/' && !sawSlash) { sawSlash = true; ++i; continue; }
            break;
        }
        if (i > 0) {
            const std::string rest = t.substr(i);
            if (ownsPrefix(rest)) return rest;
        }
        return t;
    }

    bool isClientCommand(const std::string& line) {
        return ownsPrefix(canonical(line));
    }

    void setModuleChecker(std::function<bool(const std::string&)> checker) {
        g_moduleChecker = std::move(checker);
    }

    void actionHelp() {
        // One line per command: a single multi-line message is rendered as one
        // log entry, which would be unreadable in the chat.
        for (const auto& line : {std::string("§b[Moonlit] §fコマンド一覧"),
                                 std::string("§7.help§f          この一覧"),
                                 std::string("§7.nbt save§f     手持ちの NBT をチャットへ + コピー"),
                                 std::string("§7.nbt load§f     クリップボードの SNBT を手持ちへ適用"),
                                 std::string("§7.items [検索]§f アイテム一覧 (.item も同じ / もう一度で閉じる)"),
                                 std::string("§7.give <item>§f  空きスロットへアイテムを出す"),
                                 std::string("§7.bind <mod> <key>§f モジュールをキーに割り当て (例: .bind clickgui insert / none で解除)"),
                                 std::string("§7.eject§f        クライアントを外す")}) {
            say(line);
        }
    }

    // ----------------------------------------------------------------- actions
    bool actionSave() {
        void* item = requireHeldItem(".nbt save");
        if (!item) return false;

        if (!transfer::saveLive(item)) {
            const auto& s = transfer::saved();
            sayFail(".nbt save 失敗: " +
                    (s.note.empty() ? std::string("原因不明") : s.note));
            return false;
        }
        const auto& s = transfer::saved();

        // Horion's `.nbt save` puts the SNBT on the CLIPBOARD; keep that contract
        // so the text can be pasted anywhere.
        const bool copied = clipboard::setText(s.snbt);

        sayOk(std::format(".nbt save OK (項目数 {} / {} バイト){}", s.entries,
                          s.snbt.size(),
                          copied ? " / クリップボードへコピー"
                                 : " / クリップボードは使用中"));

        // The NBT itself goes to the chat in slices: a chat line has a practical
        // length limit, and a chest's NBT can be several KB.
        if (s.snbt.empty()) {
            say("§7(このアイテムは NBT を持っていません)");
        } else {
            constexpr std::size_t kSlice = 220;
            for (std::size_t i = 0; i < s.snbt.size(); i += kSlice) {
                say("§7" + s.snbt.substr(i, kSlice));
            }
        }
        return true;
    }

    bool actionLoad() {
        if (!transfer::saved().have) {
            sayFail(".nbt load: 先に .nbt save で保存してください");
            return false;
        }
        // Write to the item the PLAYER holds. Writing to a hook-captured stack
        // silently did nothing: the game refills those from the inventory.
        void* item = requireHeldItem(".nbt load");
        if (!item) return false;

        // `setCount64=false`: the count comes from the save, because load replaces
        // the WHOLE stack rather than just the `tag` compound.
        if (!transfer::loadLive(item, /*setCount64=*/false)) {
            sayFail(".nbt load 失敗: 適用できませんでした (ログ参照)");
            return false;
        }
        // Authoritative side: re-apply the SAME saved SNBT to the ServerPlayer's
        // selected stack. `loadFromSnbt` parses a fresh tag, so the cached save
        // data is not consumed twice (loadLive's internal copy is not reused).
        bool authApplied = false;
        if (player::authoritativeAvailable()) {
            if (void* auth = player::authoritativeSelectedItem()) {
                std::string authNote;
                authApplied = transfer::loadFromSnbt(auth, transfer::saved().snbt, &authNote);
                log::info("[cmd] .nbt load: 権威側 {:p} に{}", auth,
                          authApplied ? "適用" : "適用失敗");
                if (!authApplied) log::warn("[cmd] .nbt load: 権威側失敗: {}", authNote);
            } else {
                log::info("[cmd] .nbt load: 権威側の手持ちを取得できず表示のみ");
            }
        }
        const std::string mirror =
            authApplied ? "・実体反映あり"
                        : (player::authoritativeAvailable() ? "・表示のみ" : std::string{});
        sayOk(".nbt load OK (アイテムを丸ごと置き換え)" + mirror);
        return true;
    }

    bool actionLoadSnbt() {
        const std::string snbt = clipboard::getText();
        if (snbt.empty()) {
            sayFail(".nbt snbt: クリップボードが空です");
            return false;
        }
        void* item = requireHeldItem(".nbt snbt");
        if (!item) return false;

        std::string note;
        if (!transfer::loadFromSnbt(item, snbt, &note)) {
            sayFail(".nbt snbt 失敗: " + note);
            return false;
        }
        // Authoritative side: the same clipboard SNBT to the ServerPlayer's
        // selected stack (a fresh parse, no shared tag state).
        bool authApplied = false;
        if (player::authoritativeAvailable()) {
            if (void* auth = player::authoritativeSelectedItem()) {
                std::string authNote;
                authApplied = transfer::loadFromSnbt(auth, snbt, &authNote);
                log::info("[cmd] .nbt snbt: 権威側 {:p} に{}", auth,
                          authApplied ? "適用" : "適用失敗");
                if (!authApplied) log::warn("[cmd] .nbt snbt: 権威側失敗: {}", authNote);
            } else {
                log::info("[cmd] .nbt snbt: 権威側の手持ちを取得できず表示のみ");
            }
        }
        const std::string mirror =
            authApplied ? "・実体反映あり"
                        : (player::authoritativeAvailable() ? "・表示のみ" : std::string{});
        sayOk(".nbt snbt OK: " + note + mirror);
        return true;
    }

    bool actionDump() {
        const auto s = transfer::saved();
        if (!s.have) {
            sayFail(".nbt dump: 保存された NBT はありません (.nbt save)");
            return false;
        }
        const bool copied = clipboard::setText(s.snbt);
        sayOk(std::format(".nbt dump OK: entries={} count={} / クリップボード {}",
                          s.entries, s.sourceCount, copied ? "OK" : "使用中"));
        // Write it in slices so a very large tag stays readable in the file.
        constexpr std::size_t kSlice = 900;
        for (std::size_t i = 0; i < s.snbt.size(); i += kSlice) {
            diagout::write(s.snbt.substr(i, kSlice));
        }
        return true;
    }

    bool actionToggleCapture() {
        if (item::capturing()) {
            const int hits = item::capturedHits();
            item::stopCapture();
            sayOk(std::format(".nbt capture OFF (捕捉 {} 件)", hits));
            return true;
        }
        if (!item::startCapture(1000000)) {
            sayFail(".nbt capture: フック設置に失敗しました (ログ参照)");
            return false;
        }
        sayOk(".nbt capture ON - アイテムを持ち替えてください");
        return true;
    }

    bool actionEject() {
        // Tell the player BEFORE the code that draws the chat disappears.
        say("§e[Moonlit] クライアントを外します (再注入可能になります)");
        Sleep(300);
        mc::client::handleEjectHotkey();
        return true;
    }

    bool actionItems(const std::string& filter) {
        // The item browser is its own window now (not a panel inside the
        // ClickGui). `uilink::openItemList` is the callback the module layer
        // installs, so the command layer stays free of UI/render dependencies.
        //
        // The opener TOGGLES: `.items` with the window already open closes it,
        // which is one of the three close paths the brief requires.
        if (!itemreg::available()) {
            sayFail(std::format("アイテム一覧はこのビルド ({}) では使えません", game::P().id));
            return false;
        }
        if (!uilink::openItemList(filter)) {
            sayFail("アイテム一覧を開けません (UI が初期化されていません)");
            return false;
        }
        return true;
    }

    // ------------------------------------------------------- variant give
    //
    // The item browser hands over the EXACT variant (id + aux + tag). The chat
    // line cannot carry that, so it is queued as data and executed on the worker
    // thread by `drain()` -- the render thread never enters the give path.
    namespace {
        struct GiveJob {
            std::string id;
            std::string tagSnbt;
            int         aux{0};
            int         count{1};
        };

        std::mutex            g_giveMutex;
        std::vector<GiveJob>  g_giveQueue;

        std::string giveVariantNow(const GiveJob& job) {
            // WHERE the item goes: an EMPTY inventory slot, the way the game's own
            // /give behaves. The old implementation rewrote the HELD stack through
            // the NBT load path, which replaced whatever the player was holding and
            // made the panel hitch on every click.
            void* target = nullptr;
            std::string where;
            const int slot = player::findEmptyInventorySlot();
            if (slot >= 0) {
                target = player::inventoryItem(slot);
                if (target && !player::isHeapItemStack(target)) target = nullptr;
                if (target) where = std::format("空きスロット {}", slot);
            }
            if (!target) {
                // No free slot: fall back to the held stack (old behaviour), so the
                // feature still works with a full inventory.
                target = player::selectedItem();
                if (target && player::isHeapItemStack(target)) {
                    where = "手持ち";
                } else {
                    target = nullptr;
                }
            }
            if (!target) {
                return "空きスロットも手持ちも無いため付与できません "
                       "(インベントリを空けるかアイテムを持ってください)";
            }
            const std::string snbt =
                mc::creative_ui::makeGiveSnbt(job.id, job.count, job.aux, job.tagSnbt);
            std::string note;
            if (!transfer::loadFromSnbt(target, snbt, &note)) {
                return std::format("{} の付与に失敗: {}", job.id, note);
            }
            // Authoritative (integrated-server) write. The stack written above is
            // the CLIENT COPY: it is what the UI shows, and it is replaced on the
            // next inventory update. The same SNBT goes to the ServerPlayer's
            // inventory at the SAME slot number (only available on builds whose
            // ServerPlayer chain is pinned).
            bool authApplied = false;
            if (player::authoritativeAvailable()) {
                void* auth = (slot >= 0) ? player::authoritativeInventoryItem(slot)
                                         : player::authoritativeSelectedItem();
                if (auth) {
                    std::string authNote;
                    authApplied = transfer::loadFromSnbt(auth, snbt, &authNote);
                    log::info("[cmd] give: 権威側 {:p} (slot={}) に{}", auth, slot,
                              authApplied ? "適用" : "適用失敗");
                    if (!authApplied) {
                        log::warn("[cmd] give: 権威側の適用に失敗: {}", authNote);
                    }
                } else {
                    log::info("[cmd] give: 権威側の ItemStack を取得できないため表示のみ");
                }
            }
            const std::string variant =
                (job.aux != 0 || !job.tagSnbt.empty())
                    ? std::format(" (aux={}{})", job.aux,
                                  job.tagSnbt.empty() ? "" : ", tag付き")
                    : std::string{};
            log::info("[cmd] give: {} x{} -> {}", job.id, job.count, where);
            const std::string mirror =
                authApplied ? "・実体反映あり"
                            : (player::authoritativeAvailable() ? "・表示のみ"
                                                                : std::string{});
            return std::format("§a{} x{}{} を{}{}{}", job.id, job.count, variant, where,
                               note.empty() ? std::string{} : std::format(" ({})", note),
                               mirror);
        }
    } // namespace

    std::string giveItem(const std::string& itemName, int count) {
        if (itemName.empty()) return "アイテム名がありません";
        if (count < 1) count = 1;
        if (count > 64) count = 64;

        // Accept both "diamond_sword" and "minecraft:diamond_sword".
        std::string id = lower(itemName);
        if (id.find(':') == std::string::npos) id = "minecraft:" + id;

        GiveJob job;
        job.id = std::move(id);
        job.count = count;
        return giveVariantNow(job);
    }

    void enqueueGive(std::string id, int aux, std::string tagSnbt, int count) {
        if (id.empty()) return;
        if (count < 1) count = 1;
        if (count > 64) count = 64;
        GiveJob job;
        job.id = std::move(id);
        job.tagSnbt = std::move(tagSnbt);
        job.aux = aux;
        job.count = count;
        std::scoped_lock lock(g_giveMutex);
        if (g_giveQueue.size() >= 16) {
            log::warn("[cmd] give キューが満杯のため破棄: {}", job.id);
            return;
        }
        g_giveQueue.push_back(std::move(job));
    }


    // ------------------------------------------------------- entity spawn
    //
    // Direct call of the game's /summon spawn entry point instead of a chat
    // line (user request 2026-12-19: no ChatScreen capture, and types the
    // command parser rejects still spawn when they have a factory fn).
    //
    // ABI (static analysis 2026-12-19, findings-entity-types.md; 71 RVAs,
    // 70 identical in shape):
    //   Actor* spawn(Dimension* dim, const Vec3* pos,
    //                const ActorDefinitionIdentifier* id,
    //                ActorUniqueID* outUniqueId, Actor* spawner)
    //   0x2702810 forwards all five to the core 0x2702900 and then runs the
    //   post-spawn notification. The /summon command (0xa688740) and two
    //   game-internal callers (0xa7bf263 / 0xa7bf8d3) call it exactly this
    //   way, with outUniqueId pre-set to -1.
    //
    // Argument derivation, mirroring those callers (offsets are the
    // profile's EntityOffsets; the values below are the 71 defaults,
    // Preview/Education override the ones measured to differ):
    //   * Dimension: the internal callers take the shared_ptr at
    //     Actor+0x1f0 and call vtable slot 0x68 on it to get the Dimension*.
    //     We do the same from the ServerPlayer, then VALIDATE the result:
    //     Dimension vtable slot 0x160 is getLevel (the spawn core itself
    //     calls it), and it must return the ServerPlayer's Level
    //     (player+0x200). Anything else refuses the spawn.
    //   * Position: the internal callers pass the Vec3* stored at
    //     Actor+0x248. We copy it out, sanity-check it, and offset +1 in x
    //     so the entity does not spawn inside the player.
    //   * Identifier: the definition node itself. The server factory map
    //     (Level+0x5b8 -- Education: Level vtable+0x8f8 getter -- sentinel
    //     +0x40, node key string +0x10) is walked for the id and node+0x30
    //     -- the ActorDefinitionIdentifier -- is passed as-is; the core
    //     copies it before use, so the definition is never mutated. Alias
    //     nodes are fine: the factory core re-looks-up the alias target.
    //     A node with no factory function (node+0x1a8 null, not an alias)
    //     can NEVER spawn, here or via /summon -- the core returns
    //     failure for it. Preview pins the core directly (no entry
    //     wrapper), so no post-spawn notification runs there.
    //
    // THREADING: this runs on the GAME (render) thread from
    // drainSpawn(), NOT the worker thread. The spawn path resolves
    // items through the TLS ItemRegistry context (gs TLS slot ->
    // context+0x28f8); the worker thread has no such context, so the
    // lookup returned a null shared_ptr and the game hit its deadc0de
    // assert (2026-12-19 allay crash, exe+0x31de8f9, caller
    // exe+0x327709e). The game thread has the TLS context (the item
    // enumeration reads it there). Server-side objects are still
    // touched off the server thread, the same accepted exposure as
    // the authoritative give write.
    namespace {
        std::mutex               g_spawnMutex;
        std::vector<std::string> g_spawnQueue;

        // CodeBuilder MultiAgent cap (see commands.hpp). Copied out
        // under the mutex before calling, so a module teardown on
        // another thread cannot race the invocation.
        std::mutex                                  g_agentCapMutex;
        std::function<bool(std::string& refusal)>   g_agentCapCheck;
        std::function<void()>                       g_agentSpawned;

        [[nodiscard]] bool agentCapAllows(std::string& refusal) {
            std::function<bool(std::string&)> check;
            {
                std::scoped_lock lock(g_agentCapMutex);
                check = g_agentCapCheck;
            }
            return !check || check(refusal);
        }

        void agentSpawned() {
            std::function<void()> onSpawned;
            {
                std::scoped_lock lock(g_agentCapMutex);
                onSpawned = g_agentSpawned;
            }
            if (onSpawned) onSpawned();
        }

        [[nodiscard]] void* spawnReadPtr(const void* base, std::ptrdiff_t off) {
            void* v = nullptr;
            if (!base) return nullptr;
            const auto* p = static_cast<const std::uint8_t*>(base) + off;
            if (!mem::safeRead(p, &v, sizeof(v))) return nullptr;
            return v;
        }

        // Virtual call gate: object vtable and the slot target must both
        // live in the main module, or the call is refused.
        [[nodiscard]] void* spawnVirtual(void* obj, std::ptrdiff_t slotOff) {
            void* vtable = spawnReadPtr(obj, 0);
            if (!vtable || !mem::inMainModule(vtable)) return nullptr;
            void* fn = spawnReadPtr(vtable, slotOff);
            if (!fn || !mem::inMainModule(fn)) return nullptr;
            return fn;
        }

        std::string spawnNow(const std::string& id) {
            if (id == "minecraft:player") {
                // The core special-cases the player type (0x138) into a
                // spawner-teleport path; that is never what a click means.
                return "§e[Moonlit] minecraft:player は生成できません";
            }
            const std::uintptr_t spawnVa = game::P().entitySpawn;
            if (!spawnVa) {
                return std::format(
                    "§e[Moonlit] このビルド ({}) では直接生成は未対応です",
                    game::P().id);
            }
            void* spawnFn = game::va(spawnVa);
            const auto& e = game::P().entity;
            // Prologue pin (per profile: the entry wrapper on
            // 70/71/Education, the core itself on Preview). A mismatch
            // means the profile address is wrong for this binary -- refuse.
            std::uint8_t head[e.spawnPrologue.size()]{};
            if (!spawnFn || !mem::safeRead(spawnFn, head, sizeof(head)) ||
                std::memcmp(head, e.spawnPrologue.data(), sizeof(head)) != 0) {
                log::error("[cmd] spawn: 生成関数のプロローグ不一致 ({:p})",
                           spawnFn);
                return "§c[Moonlit] 生成関数の検証に失敗しました (ログ参照)";
            }

            void* serverPlayer = player::authoritativePlayer();
            if (!serverPlayer) {
                return "§e[Moonlit] ServerPlayer が未捕捉です "
                       "(ローカルワールドに入ってください)";
            }
            void* level = spawnReadPtr(serverPlayer, e.actorLevel);
            void* factory = game::entityFactory(level, game::P());
            void* headNode = spawnReadPtr(factory, e.factoryMapHead);
            if (!level || !factory || !headNode) {
                log::warn("[cmd] spawn: Level/factory を読めません "
                          "(level={:p} factory={:p})", level, factory);
                return "§c[Moonlit] エンティティ定義を読めません";
            }

            // Walk the server definition map for the clicked id. The node
            // pointer is used only inside this call, never kept.
            const auto* headBytes = static_cast<const std::uint8_t*>(headNode);
            const auto* node = headBytes;
            const std::uint8_t* found = nullptr;
            for (std::size_t i = 0; i < 10000; ++i) {
                void* next = nullptr;
                if (!mem::safeRead(node, &next, sizeof(next)) || !next) break;
                node = static_cast<const std::uint8_t*>(next);
                if (node == headBytes) break;
                std::string key;
                if (msvc::read(node + e.nodeKey, &key) && key == id) {
                    found = node;
                    break;
                }
            }
            if (!found) {
                return std::format("§e[Moonlit] {} の定義が見つかりません", id);
            }
            // MultiAgent cap (CodeBuilder module): refuse before any
            // gate patching so a blocked spawn touches nothing.
            if (id == "minecraft:agent") {
                std::string refusal;
                if (!agentCapAllows(refusal)) {
                    log::warn("[cmd] spawn: agent 上限のため生成を拒否");
                    return refusal.empty()
                               ? std::string("§e[Moonlit] agent の上限に"
                                             "達しています")
                               : refusal;
                }
            }
            void* factoryFn = spawnReadPtr(found, e.nodeSpawnFn);
            std::uint8_t aliasFlag = 0;
            mem::safeRead(found + e.nodeAliasFlag, &aliasFlag,
                          sizeof(aliasFlag));
            // minecraft:agent is the one exception: its node has no
            // factory fn, but the spawn core routes its type (0x138)
            // into the agent spawn path before the factory lookup,
            // provided spawner is the owning player (below).
            if (!factoryFn && aliasFlag != 1 &&
                id != "minecraft:agent") {
                // No factory function: the spawn core returns failure for
                // this node no matter who calls it. Say so plainly.
                return std::format(
                    "§e[Moonlit] {} は生成関数が無いため生成できません", id);
            }

            // Dimension via the Actor shared_ptr holder -> its lock slot,
            // exactly like the game's own spawn callers.
            void* dimHolder = spawnReadPtr(serverPlayer, e.actorDimension);
            void* getDimension = spawnVirtual(dimHolder, e.dimensionLockSlot);
            if (!dimHolder || !getDimension) {
                log::warn("[cmd] spawn: Dimension 取得経路を検証できません "
                          "(holder={:p})", dimHolder);
                return "§c[Moonlit] Dimension を取得できません (ログ参照)";
            }
            using GetDimensionFn = void*(__fastcall*)(void*);
            void* dimension =
                reinterpret_cast<GetDimensionFn>(getDimension)(dimHolder);
            void* getLevel = spawnVirtual(dimension, e.dimensionGetLevelSlot);
            if (!dimension || !getLevel) {
                log::warn("[cmd] spawn: Dimension={:p} を検証できません",
                          dimension);
                return "§c[Moonlit] Dimension を検証できません (ログ参照)";
            }
            using GetLevelFn = void*(__fastcall*)(void*);
            void* dimLevel =
                reinterpret_cast<GetLevelFn>(getLevel)(dimension);
            if (dimLevel != level) {
                log::warn("[cmd] spawn: Dimension の Level {:p} が "
                          "ServerPlayer の Level {:p} と不一致",
                          dimLevel, level);
                return "§c[Moonlit] Dimension が一致しません (ログ参照)";
            }

            // Position: the Vec3* the internal callers pass straight
            // through. Copy + sanity-check before use.
            void* posPtr = spawnReadPtr(serverPlayer, e.actorPosition);
            float pos[3]{};
            if (!posPtr || !mem::safeRead(posPtr, pos, sizeof(pos)) ||
                !std::isfinite(pos[0]) || !std::isfinite(pos[1]) ||
                !std::isfinite(pos[2]) || std::fabs(pos[0]) > 3.0e7f ||
                std::fabs(pos[2]) > 3.0e7f || pos[1] < -512.0f ||
                pos[1] > 1024.0f) {
                log::warn("[cmd] spawn: プレイヤー位置を読めません "
                          "(posPtr={:p} {}, {}, {})",
                          posPtr, pos[0], pos[1], pos[2]);
                return "§c[Moonlit] プレイヤー位置を取得できません (ログ参照)";
            }
            pos[0] += 1.0f;   // beside the player, not inside them

            using SpawnFn = void*(__fastcall*)(void*, const float*,
                                               const void*, std::int64_t*,
                                               void*);
            std::int64_t uniqueId = -1;
            // Agent spawn requires the owning player as spawner; the
            // core rejects a null spawner for that type. Other types
            // keep the existing behaviour (ServerPlayer, as shipped).
            void* spawner = serverPlayer;
            // Agent gates: isEducationEditionLevel() and
            // isCodeBuilderEnabled are both false in a normal world,
            // so the agent spawn body rejects the call there. NOP
            // its two je branches for this call only (byte-verified,
            // restored right after); the education flags themselves
            // are never touched. Builds without pinned gate sites
            // (Preview/Education) skip this -- Education passes
            // natively, Preview stays gated.
            struct GatePatch {
                void* at = nullptr;
                std::uint8_t orig[6]{};
                bool applied = false;
                ~GatePatch() {
                    if (applied) write(at, orig);
                }
                static bool write(void* dst, const std::uint8_t* src) {
                    DWORD oldProtect = 0;
                    if (!VirtualProtect(dst, 6, PAGE_EXECUTE_READWRITE,
                                        &oldProtect)) {
                        return false;
                    }
                    std::memcpy(dst, src, 6);
                    FlushInstructionCache(GetCurrentProcess(), dst, 6);
                    DWORD tmp = 0;
                    VirtualProtect(dst, 6, oldProtect, &tmp);
                    return true;
                }
                bool apply(std::uintptr_t va,
                           const std::uint8_t (&expected)[6]) {
                    if (!va) return false;
                    at = game::va(va);
                    if (!at || !mem::safeRead(at, orig, sizeof(orig)) ||
                        std::memcmp(orig, expected, sizeof(orig)) != 0) {
                        log::warn("[cmd] spawn: agent gate bytes mismatch "
                                  "at {:p}, not patching",
                                  at);
                        at = nullptr;
                        return false;
                    }
                    static constexpr std::uint8_t kNop[6] = {
                        0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
                    applied = write(at, kNop);
                    return applied;
                }
            };
            GatePatch gate1, gate2;
            if (id == "minecraft:agent") {
                static constexpr std::uint8_t kGate1[6] = {
                    0x0f, 0x84, 0xfa, 0x01, 0x00, 0x00};
                static constexpr std::uint8_t kGate2[6] = {
                    0x0f, 0x84, 0xc8, 0x01, 0x00, 0x00};
                bool g1 = gate1.apply(game::P().agentGate1, kGate1);
                bool g2 = gate2.apply(game::P().agentGate2, kGate2);
                if (!g1 || !g2) {
                    // Preview 1.27.0.22 gate displacements differ.
                    static constexpr std::uint8_t kPvGate1[6] = {
                        0x0f, 0x84, 0x06, 0x02, 0x00, 0x00};
                    static constexpr std::uint8_t kPvGate2[6] = {
                        0x0f, 0x84, 0x85, 0x01, 0x00, 0x00};
                    if (!g1)
                        g1 = gate1.apply(game::P().agentGate1, kPvGate1);
                    if (!g2)
                        g2 = gate2.apply(game::P().agentGate2, kPvGate2);
                }
                log::info("[cmd] spawn: minecraft:agent special path "
                          "(spawner=ServerPlayer {:p}, gates patched "
                          "{}/{})",
                          spawner, g1, g2);
            }
            void* actor = reinterpret_cast<SpawnFn>(spawnFn)(
                dimension, pos, found + e.nodeIdentifier, &uniqueId,
                spawner);
            if (!actor) {
                log::warn("[cmd] spawn: {} の生成が失敗を返しました "
                          "(dim={:p} pos={:.1f},{:.1f},{:.1f})",
                          id, dimension, pos[0], pos[1], pos[2]);
                return std::format("§e[Moonlit] {} の生成に失敗しました", id);
            }
            log::info("[cmd] spawn: {} を生成 actor={:p} uniqueId={} "
                      "pos={:.1f},{:.1f},{:.1f}",
                      id, actor, uniqueId, pos[0], pos[1], pos[2]);
            if (id == "minecraft:agent") agentSpawned();
            return std::format("§a[Moonlit] {} を生成しました", id);
        }
    } // namespace

    void setAgentCapCheck(
        std::function<bool(std::string& refusal)> check,
        std::function<void()> onSpawned) {
        std::scoped_lock lock(g_agentCapMutex);
        g_agentCapCheck = std::move(check);
        g_agentSpawned = std::move(onSpawned);
    }

    void enqueueSummon(std::string id) {
        if (id.empty()) return;
        std::scoped_lock lock(g_spawnMutex);
        if (g_spawnQueue.size() >= 16) {
            log::warn("[cmd] spawn キューが満杯のため破棄: {}", id);
            return;
        }
        g_spawnQueue.push_back(std::move(id));
    }

    // ---------------------------------------------------------------- dispatch
    bool executeNow(const std::string& line) {
        const std::string t = canonical(line);
        const auto parts = words(t);
        if (parts.empty()) return false;

        // `.eject` takes no subcommand.
        if (parts[0] == ".eject") return actionEject();

        // `.items [filter]` / `.item [filter]` / `.itemlist [filter]` open the
        // same ClickGui panel (all three are aliases; `.item` was missing from
        // ownsPrefix before, which is why it silently went to the server).
        //
        // The line is CLAIMED even when opening fails: `executeNow`'s return value
        // means "this line is ours" (so the caller must not forward it), not "the
        // action succeeded". The failure is reported through `sayFail`.
        if (parts[0] == ".items" || parts[0] == ".item" || parts[0] == ".itemlist") {
            std::string filter;
            for (std::size_t i = 1; i < parts.size(); ++i) {
                if (!filter.empty()) filter.push_back(' ');
                filter += parts[i];
            }
            (void)actionItems(filter);
            return true;
        }

        // `.give <item> [count]`
        if (parts[0] == ".give") {
            if (parts.size() < 2) {
                sayFail(".give: アイテム名を指定してください (.give diamond_sword 1)");
                return true;
            }
            int count = 1;
            if (parts.size() >= 3) {
                try { count = std::stoi(parts[2]); } catch (...) { count = 1; }
            }
            say(giveItem(parts[1], count));
            return true;
        }

        // `.bind <module> <key>` / `.bind <module> none`
        if (parts[0] == ".bind") {
            if (parts.size() < 3) {
                sayFail(std::format(".bind: .bind <module> <key> の形で指定してください "
                                    "(例: .bind clickgui insert) 現在: {}",
                                    binds::list()));
                return true;
            }
            if (g_moduleChecker && !g_moduleChecker(parts[1])) {
                sayFail(std::format(".bind: そのモジュールはありません: {}", parts[1]));
                return true;
            }
            const int vk = binds::parseKeyName(parts[2]);
            if (vk < 0) {
                sayFail(std::format(".bind: キー名が分かりません: '{}' "
                                    "(例: insert / f4 / tab / k / none)",
                                    parts[2]));
                return true;
            }
            binds::set(parts[1], vk);
            if (vk == 0) {
                say(std::format("§a{} のバインドを解除しました", parts[1]));
            } else {
                say(std::format("§a{} をキー {} に割り当てました (現在: {})", parts[1],
                                parts[2], binds::list()));
            }
            return true;
        }

        // `.help` - the one-line-per-command list (also `.nbt` with no argument).
        if (parts[0] == ".help") {
            actionHelp();
            return true;
        }

        if (parts[0] != ".nbt") return false;

        // TWO subcommands only (2026-12-11 request):
        //   .nbt save  the held item's NBT -> chat + clipboard (unchanged)
        //   .nbt load  the CLIPBOARD's SNBT -> the held item (the old `.nbt snbt`,
        //              i.e. the Horion `.nbt` file format; it replaces the stack)
        // The old `snbt` / `dump` / `capture` / `help` subcommands are gone,
        // and so are the F5-F9 NBT hotkeys: save/load are chat commands only.
        const std::string sub = parts.size() >= 2 ? parts[1] : "";
        if (sub == "save") { actionSave(); return true; }
        if (sub == "load") { actionLoadSnbt(); return true; }

        sayFail(".nbt: 使い方は .nbt save / .nbt load です");
        return true;
    }

    void enqueue(std::string line) {
        std::scoped_lock lock(g_queueMutex);
        // Bound the queue: the hook runs on the game thread, and an unbounded
        // vector there is a memory-growth path we do not control.
        if (g_queue.size() >= 16) {
            log::warn("[cmd] キューが満杯のため破棄: {}", line);
            return;
        }
        g_queue.push_back(std::move(line));
    }

    int drainSpawn() {
        int n = 0;
    std::vector<std::string> spawns;
    {
        std::scoped_lock lock(g_spawnMutex);
        if (!g_spawnQueue.empty()) spawns.swap(g_spawnQueue);
    }
    for (const auto& id : spawns) {
        try {
            say(spawnNow(id));
            ++n;
        } catch (const std::exception& e) {
            log::error("[cmd] spawn 中に例外: {} ({})", e.what(), id);
        } catch (...) {
            log::error("[cmd] spawn 中に不明な例外: {}", id);
        }
    }

        return n;
    }

    int drain() {
        // Give jobs first: the UI expects the clicked variant to arrive promptly.
        std::vector<GiveJob> gives;
        {
            std::scoped_lock lock(g_giveMutex);
            if (!g_giveQueue.empty()) gives.swap(g_giveQueue);
        }
        int n = 0;
        for (const auto& job : gives) {
            try {
                say(giveVariantNow(job));
                ++n;
            } catch (const std::exception& e) {
                log::error("[cmd] give 中に例外: {} ({})", e.what(), job.id);
            } catch (...) {
                log::error("[cmd] give 中に不明な例外: {}", job.id);
            }
        }

        std::vector<std::string> take;
        {
            std::scoped_lock lock(g_queueMutex);
            if (g_queue.empty()) return n;
            take.swap(g_queue);
        }
        for (const auto& line : take) {
            try {
                if (executeNow(line)) ++n;
            } catch (const std::exception& e) {
                log::error("[cmd] 実行中に例外: {} ({})", e.what(), line);
            } catch (...) {
                log::error("[cmd] 実行中に不明な例外: {}", line);
            }
        }
        return n;
    }

} // namespace mc::commands
