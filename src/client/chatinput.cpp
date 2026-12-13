//
// Moonlit NBT Client - chat text box reading and the chat send choke point
// (see chatinput.hpp)
//
// TWO jobs live here:
//   1. read/clear the live chat text box, so the keyboard hook can decide
//      "is this a client command?" from what the game is actually about to
//      send (the box), not only from what it watched being typed;
//   2. the optional `sendChat` detour, which is the send-side choke point for
//      builds where `sig::chatSendTarget()` resolves (sendhook>=2).
//
// The two game-code hooks that used to live here were REMOVED: the text-box
// textOut slot hook and the TextPacket builder hook. Both were disabled in
// shipping code (the textOut slot crashed the game when hooked, and the packet
// builder's guessed ABI crashed on a plain chat send), so they were dead code
// that still carried profile entries. The keyboard hook plus the detour below
// cover interception.
//
#include "chatinput.hpp"

#include "../core/heap.hpp"
#include "../core/hooks.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "commands.hpp"
#include "flags.hpp"
#include "gamechat.hpp"
#include "game.hpp"
#include "sig.hpp"

#include <windows.h>

#include <atomic>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace mc::chatinput {
    namespace {

        // The chat text box (`chatBoxVtable` / `boxString`) is the send-side
        // truth this file reads. `chatBoxVtable == 0` means the box was not
        // pinned for that build; the chat-command path then falls back to the
        // keyboard hook's own accumulation and must never guess an object.
        //
        // MSVC std::string: buffer-or-pointer, size, capacity.
        struct MsvcString {
            char          buf[16];
            std::uint64_t size;
            std::uint64_t capacity;
        };
        static_assert(sizeof(MsvcString) == 32);

        // Reads an MSVC std::string, whichever representation it uses.
        //
        // `strict` additionally requires the REAL MSVC invariants, which is what
        // tells a genuine string apart from 32 bytes of unrelated data that happen
        // to be readable:
        //
        //   inline (SSO) form : capacity is EXACTLY 15 and size <= 15
        //   heap form         : capacity >= 16, buffer pointer outside the string,
        //                       and size < capacity + 1
        //
        // MSVC never reports any other capacity for an inline string -- it is the
        // array size, `_BUF_SIZE - 1`. Loose mode (used when reading text we have
        // already committed to) accepts anything readable so a small layout
        // difference on a future build degrades instead of breaking.
        bool readStringImpl(const void* p, std::string* out, bool strict) {
            if (!p || !mem::isReadable(p, sizeof(MsvcString))) return false;
            MsvcString s{};
            std::memcpy(&s, p, sizeof(s));
            if (s.size > 4096) return false;
            out->clear();
            if (s.size == 0) {
                // An empty string is legal in both forms, but the capacity still has
                // to be one of the two legal shapes.
                if (strict && s.capacity != 15 && s.capacity < 16) return false;
                return true;
            }
            if (s.capacity >= 0x10) {
                std::uint64_t ptr = 0;
                std::memcpy(&ptr, s.buf, sizeof(ptr));
                if (ptr < 0x10000 || ptr >= 0x7FFFFFFFFFFF) return false;
                if (!mem::isReadable(reinterpret_cast<void*>(ptr), s.size)) return false;
                if (strict) {
                    if (s.size >= s.capacity + 1) return false;
                    // The buffer must not overlap the header itself.
                    const auto lo = reinterpret_cast<std::uint64_t>(p);
                    if (ptr >= lo && ptr < lo + sizeof(MsvcString)) return false;
                }
                out->resize(s.size);
                std::memcpy(out->data(), reinterpret_cast<void*>(ptr), s.size);
            } else {
                if (strict && (s.capacity != 15 || s.size > 15)) return false;
                const std::size_t n = s.size < sizeof(s.buf) ? s.size : sizeof(s.buf);
                out->assign(s.buf, n);
            }
            return true;
        }

        bool readString(const void* p, std::string* out) {
            return readStringImpl(p, out, /*strict=*/false);
        }

        // ------------------------------------------------ chat SEND detour
        //
        // `bool sendChat(void* this, std::string& message)` resolved from its call
        // site (see sig::chatSendTarget / table entry ChatScreen::sendChat_call).
        // It is testable one step at a time (`sendhook=1` logs only,
        // `sendhook=2` intercepts).
        using SendChatFn = bool (*)(void* self, void* message);
        SendChatFn                      g_sendChatOriginal{};
        hook::InlineHook*               g_sendChat{};
        std::atomic<unsigned long long> g_sendSeen{0};
        std::atomic<unsigned long long> g_sendBlocked{0};

        // Reads an MSVC std::string living in game memory. Returns "" when the
        // object cannot be read; never faults (safeRead only).
        std::string readMsvcString(void* object) {
            if (!object) return {};
            char buf[16]{};
            std::uint64_t size = 0;
            std::uint64_t capacity = 0;
            if (!mem::safeRead(object, buf, sizeof(buf))) return {};
            if (!mem::safeRead(static_cast<std::uint8_t*>(object) + 0x10, &size,
                               sizeof(size))) {
                return {};
            }
            if (!mem::safeRead(static_cast<std::uint8_t*>(object) + 0x18, &capacity,
                               sizeof(capacity))) {
                return {};
            }
            if (size > 8192) return {};   // not a chat line
            // MSVC invariant: size <= capacity, and SSO (capacity <= 15) also
            // means size <= 15. Without these checks a corrupt/foreign object
            // could make us read past buf[16] or past the heap allocation.
            if (size > capacity) return {};
            if (capacity <= 15) {
            if (size > 15) return {};
                return std::string(buf, static_cast<std::size_t>(size));
            }
            void* data = nullptr;
            std::memcpy(&data, buf, sizeof(data));
            if (!data || !mem::isReadable(data, static_cast<std::size_t>(size))) return {};
            std::string out(static_cast<std::size_t>(size), '\0');
            if (!mem::safeRead(data, out.data(), out.size())) return {};
            return out;
        }

        // Empties an MSVC std::string IN PLACE (size = 0, first char = NUL, the
        // allocation is left alone so the game's own destructor still frees it).
        //
        // Why: the send detour stops the send, but the chat screen keeps its text,
        // so the NEXT Enter sends the SAME line again -- measured live as "whatever
        // I type, the command that runs is the previous one".
        void blankMsvcString(void* object) {
            if (!object) return;
            auto* b = static_cast<std::uint8_t*>(object);
            std::uint64_t size = 0;
            std::uint64_t capacity = 0;
            if (!mem::safeRead(b + 0x10, &size, sizeof(size)) ||
                !mem::safeRead(b + 0x18, &capacity, sizeof(capacity))) {
                return;
            }
            if (size == 0) return;
            std::uint8_t* data = b;
            if (capacity > 15) {
                void* heap = nullptr;
                if (!mem::safeRead(b, &heap, sizeof(heap)) || !heap) return;
                data = static_cast<std::uint8_t*>(heap);
            }
            const std::uint8_t zero = 0;
            if (!mem::safeWrite(data, &zero, 1)) return;
            const std::uint64_t newSize = 0;
            (void)mem::safeWrite(b + 0x10, &newSize, sizeof(newSize));
        }

        // The send choke point. `message` is an MSVC std::string&.
        bool detourSendChat(void* self, void* message) {
            const unsigned long long n = ++g_sendSeen;
            const std::string text = readMsvcString(message);
            const auto& flags = mc::flags::get();
            const bool ours = !text.empty() && commands::isClientCommand(text);

            if (flags.probe || n <= 12 || ours) {
                log::info("[chatsend] #{} '{}' ({} bytes) ours={} mode={}", n, text,
                          text.size(), ours, flags.sendHook);
            }

            if (flags.sendHook >= 2 && ours) {
                // Intercept: the original never runs, so no packet is built for
                // this line and nothing can reach the server. Execution goes to
                // the existing worker queue -- never run a save on this thread.
                commands::enqueue(text);
                ++g_sendBlocked;
                log::info("[chatsend] 遮断してローカル実行へ: '{}'", text);
                // Clear the box so the next Enter does not resend this line.
                blankMsvcString(message);
                return false;
            }
            return g_sendChatOriginal ? g_sendChatOriginal(self, message) : false;
        }
        // (this, message*, int channel, bool flag)
        using ChatSendFn = void (*)(void* self, void* msg, int channel, bool flag);

        // ---- the live chat text box object
        //
        // WHAT WENT WRONG BEFORE
        // ----------------------
        // `vt_owner.py` once reported that exactly ONE object in the process
        // carries `game::P().chatBoxVtable`. That is true only on a fresh process with the
        // chat closed. Live logs showed the scan finding 13, then 125, then 422
        // hits within twenty seconds, and the cache landing on a DIFFERENT object
        // each time:
        //
        //     0x275a12723c0 -> 0x275e6a89bf8 -> 0x275e68350c8
        //
        // Part of that growth is the search finding ITSELF: every `VtableHit` it
        // returns stores the searched vtable address (`h.vtable`), so each scan
        // leaves thousands of fresh copies of that qword in this DLL's heap for the
        // NEXT scan to find. There is no way to remove the needle from our own
        // memory entirely, which is exactly why the result can never be trusted on
        // hit count alone.
        //
        // The old code took the FIRST hit whose +0x18 looked like a string.
        // `boxObjectValid` could not filter anything either, because the scan had
        // already proved the first qword equals the vtable -- the filter was a
        // tautology. So whichever heap address happened to be walked first won,
        // and it was usually not the chat box.
        //
        // That is worse than "the command sometimes does not work": a wrong box
        // yields SOME OTHER string, that string is not `.nbt ...`, and the line is
        // then allowed through to the server. A wrong object LEAKS.
        //
        // WHAT IS DONE NOW
        // ----------------
        //   * a validated object is cached and kept; it is never re-scanned on a
        //     timer (that periodic re-scan is what kept moving the address)
        //   * a new search runs ONLY when the cached object stops validating
        //   * the search must narrow to EXACTLY ONE candidate; anything else is a
        //     refusal, and refusal is safe because the hook sees the line twice and
        //     keeps it if EITHER source says it is a client command
        //
        // Both threads touch this: the worker writes it, and the keyboard callback
        // reads it on every Enter. Atomic so a torn pointer can never be followed.
        std::atomic<std::uintptr_t> g_boxObject{0};

        // Backoff for the (seconds-long) heap walk. Without it an unknown box would
        // be hunted on every worker pass and the worker would spend its life inside
        // `findObjectsWithVtable`, never servicing commands. The interval doubles on
        // each failed attempt, so a client that simply cannot identify the box stops
        // costing anything.
        std::atomic<long long> g_lastScanTick{0};
        std::atomic<long long> g_lastRequestTick{0};
        std::atomic<int>       g_scanBackoff{0};   // 0..kBackoffSteps
        std::atomic<int>       g_foregroundSkips{0};
        constexpr long long    kScanBaseMs = 15000;
        constexpr int          kBackoffSteps = 5;

        // ---------------------------------------------------- the scanner thread
        //
        // WHY THE SCAN GOT ITS OWN THREAD
        // ------------------------------
        // THE LIVE LEAK THIS FIXES
        //   The worker loop installs `WH_KEYBOARD_LL` and therefore IS the thread
        //   that services it (a low-level hook is delivered to the message queue of
        //   the thread that installed it). The worker loop is also where the box
        //   search was called from. One walk is 2.3 GB and took 7.5 s -- measured:
        //
        //       22:04:16.124  ヒープ走査: 901/901 リージョン / 2285 MB
        //       22:04:23.610  ヒープ走査完了: 2284 MB を検査, 13 ヒット
        //       22:04:23.611  入力欄を 1 件に絞れません (入力 '.' と一致 0 件)
        //
        //   The typed hint was `'.'` -- ONE character -- because the hook stopped
        //   being serviced as soon as the walk started. Enter was then delivered
        //   straight to the game and `.nbt help` appeared in the chat as a REAL
        //   player message. The scan was not just slow, it disabled the guard.
        //
        // So the walk lives here, on a thread that does nothing else. The worker
        // requests a scan and returns immediately; the hook keeps being pumped at
        // full speed throughout.
        //
        // COALESCING: many requests arrive while one walk runs (one per keypress).
        // They all collapse into a single "wanted, with this hint" slot, and the
        // newest hint wins -- the newest is the one closest to what the box holds.
        std::thread             g_scannerThread;
        std::atomic<bool>       g_scannerStop{false};
        std::atomic<bool>       g_scanWanted{false};
        std::mutex              g_hintMutex;
        std::string             g_wantedHint;
        HANDLE                  g_scanWake{};   // auto-reset event

        // Self-consistency of the std::string at +0x18, WITH bounds and with the
        // strict MSVC invariants. This is the "文字列バッファが妥当" condition.
        bool stringFieldLooksValid(std::uintptr_t obj) {
            std::string probe;
            if (!readStringImpl(reinterpret_cast<const void*>(obj + game::P().boxString),
                                &probe, /*strict=*/true)) {
                return false;
            }
            // A chat line is at most a few hundred characters; anything larger is
            // some other text widget's buffer.
            return probe.size() <= 512;
        }

        // Every reason the cached address could stop being the chat box.
        bool boxObjectValid(std::uintptr_t obj) {
            if (!obj) return false;
            const void* vt = game::va(game::P().chatBoxVtable);
            if (!vt) return false;
            if (!mem::isReadable(reinterpret_cast<const void*>(obj), 0x40)) return false;
            std::uint64_t got = 0;
            std::memcpy(&got, reinterpret_cast<const void*>(obj), sizeof(got));
            if (reinterpret_cast<void*>(got) != vt) return false;
            return stringFieldLooksValid(obj);
        }

        // The game window must own the foreground for a search to mean anything:
        // the chat screen (and therefore the box) only exists while the player is
        // in the game, and scanning megabytes of some other app's heap would be
        // pointless work.
        bool gameIsForeground() {
            const HWND fg = GetForegroundWindow();
            if (!fg) return false;
            DWORD pid = 0;
            GetWindowThreadProcessId(fg, &pid);
            return pid == GetCurrentProcessId();
        }

        // Slot 4 of the chat box vtable used to be hooked here (onTextOut); the
        // hook crashed the game when a line was sent and was disabled in
        // shipping code, so the hook and its profile slot are gone.

    } // namespace

    // The scanner thread body, defined at the bottom of this file. Internal
    // linkage: it drives the anonymous-namespace state above and is not part of
    // the module's API.
    static void scannerMain();

    bool init() {
        if (!mc::mem::mainModule().valid()) return false;

        // ---- THE CHAT SEND DETOUR (send-side choke point where it resolves)
        //
        // Resolved from the call site; sig::chatSendTarget() verifies that the hit
        // and target RVAs are the ones measured on 1.26.70.3 and refuses otherwise.
        // `sendhook=1` only observes (always calls the original), `2` intercepts.
        const int mode = mc::flags::get().sendHook;
        if (mode <= 0) {
            log::info("chatinput: 送信デツアーは無効です (sendhook=0)");
        } else if (void* sendTarget = sig::chatSendTarget()) {
            g_sendChat = &hook::HookManager::get().addInline(
                "ChatScreen::sendChat", sendTarget,
                reinterpret_cast<void*>(&detourSendChat));
            if (g_sendChat && g_sendChat->installed()) {
                g_sendChatOriginal = reinterpret_cast<SendChatFn>(g_sendChat->original());
                log::info("chatinput: チャット送信デツアーを設置しました ({:p}) mode={}",
                          sendTarget, mode);
            } else {
                log::error("chatinput: 送信デツアーの設置に失敗しました");
                g_sendChat = nullptr;
            }
        } else {
            log::warn("chatinput: 送信関数を解決できませんでした "
                      "(このビルドはキーボードフックで遮断します)");
        }
        if (!g_sendChat) {
            log::info("chatinput: ゲーム側チャットフックは無効です "
                      "(遮断はキーボードフックで行います)");
        }

        // ---- the box scanner thread
        //
        // Started here and NOT lazily, so a scan can never race the first keypress.
        // It blocks on an event while idle (see scannerMain) and is joined by
        // `shutdown()` before the module is freed.
        if (!g_scannerThread.joinable()) {
            g_scanWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);   // auto-reset
            if (!g_scanWake) {
                log::warn("chatinput: 入力欄スキャナ用イベントを作成できませんでした "
                          "(入力欄の特定は行いません)");
            } else {
                g_scannerStop.store(false);
                g_scannerThread = std::thread(&scannerMain);
                log::info("chatinput: 入力欄スキャナを開始しました "
                          "(キーボードフックとは別スレッド)");
            }
        }
        return true;
    }

    bool active() {
        return g_sendChat && g_sendChat->installed();
    }

    static void noteScanTime() {
        g_lastScanTick.store(static_cast<long long>(GetTickCount64()));
    }

    // True while the backoff says "do not walk the heap yet".
    static bool scanCoolingDown() {
        const long long last = g_lastScanTick.load();
        if (last == 0) return false;
        const long long wait = kScanBaseMs << g_scanBackoff.load();
        return static_cast<long long>(GetTickCount64()) - last < wait;
    }

    bool ensureBoxObject(const std::string& typedHint) {
        // 1. A validated object is kept forever. The vtable and string checks above
        //    are the only way it is ever dropped.
        const std::uintptr_t cached = g_boxObject.load();
        if (boxObjectValid(cached)) return true;

        // 2. It failed. Publish the loss before doing anything expensive, so a
        //    concurrent reader (the keyboard callback) sees "unknown" rather than
        //    the stale address.
        g_boxObject.store(0);
        if (cached) {
            log::warn("chatinput: 入力欄オブジェクト {:p} の検証が外れました。再取得します",
                      reinterpret_cast<void*>(cached));
        }

        // 3. WITHOUT A TYPED LINE the search still has one usable discriminator: the
        //    strict MSVC string check. It is far narrower than "the first qword is
        //    the vtable" -- measured live, a walk that produced 13 vtable hits left
        //    exactly ONE structurally valid text box. So an empty hint means
        //    "structural only, and only if that leaves a single object".
        //
        //    This exists so the box can be known BEFORE the first command: the hook
        //    must be able to EMPTY the box on the first `.nbt`, otherwise that first
        //    line is still sent (see inputhook). The text-match path below then
        //    confirms or rejects this object the moment the player types.
        const bool structuralOnly = typedHint.empty();

        // 4. Never walk the heap twice inside the backoff window: the walk is 2.3 GB
        //    and several seconds, and an ambiguous result would otherwise be retried
        //    on every worker pass.
        if (scanCoolingDown()) return false;

        if (!gameIsForeground()) {
            // The box only means anything while the game owns the foreground.
            //
            // THIS COUNTS AS AN ATTEMPT for the backoff. It used to return without
            // noting the time, and the worker re-requested every 60 ms, so the log
            // filled with one line per pass (observed live: hundreds of
            // 「ゲームが前面ではない」 lines in ten seconds).
            noteScanTime();
            if (g_foregroundSkips.fetch_add(1) < 3) {
                log::info("chatinput: ゲームが前面ではないため入力欄の走査を見送ります "
                          "(前面になってから再試行します)");
            }
            return false;
        }

        const void* vt = game::va(game::P().chatBoxVtable);
        if (!vt) return false;

        noteScanTime();

        // The walk can be abandoned on unload. It runs on the scanner thread, so
        // without this an eject during a scan would be joined after ~8 s; with it
        // the scan stops at the next 4 MB chunk.
        mem::ScanBudget budget;
        budget.cancel = &g_scannerStop;

        const auto hits = mem::findObjectsWithVtable(
            reinterpret_cast<std::uintptr_t>(vt), budget);

        // 5. Narrow to a SINGLE object that also HOLDS THE TEXT BEING TYPED. The scan
        //    only proves "this qword equals the vtable address", which is satisfied
        //    by:
        //      * the real box,
        //      * older copies of the box the game has not freed yet,
        //      * any stack or heap value that happens to hold that address
        //        (our own scan output contains thousands of them).
        //
        //    A previous version accepted the FIRST plausible hit and therefore
        //    changed its mind between passes (13 -> 125 -> 422 hits, three different
        //    winners in one session). Grabbing the wrong object is NOT harmless: the
        //    hook would read someone else's string, decide "not a client command",
        //    and let `.nbt ...` through to the server.
        //
        //    The text match is the discriminator that actually works, because it is
        //    the one property a stale copy cannot have: those are frozen with
        //    whatever was typed LAST time, while exactly one object is being updated
        //    as the player types now. This is also why a caller must supply the
        //    typed line -- without it there is nothing to match and the search is
        //    skipped entirely (see step 4).
        //
        //    The comparison allows the box to have GROWN since the hint was taken:
        //    the walk takes seconds, and a real player keeps typing through it, so
        //    an exact-only test would reject the genuine box for being ahead.
        const auto matches = [&](const std::string& box) {
            if (box.empty() || typedHint.empty()) return false;
            if (box == typedHint) return true;
            return box.size() > typedHint.size() &&
                   box.compare(0, typedHint.size(), typedHint) == 0;
        };

        struct Candidate { std::uintptr_t obj; std::string text; };
        std::vector<Candidate> matching;
        std::size_t plausible = 0;
        for (const auto& h : hits) {
            const auto obj = reinterpret_cast<std::uintptr_t>(h.object);
            if (!boxObjectValid(obj)) continue;
            ++plausible;
            Candidate c{obj, {}};
            readString(reinterpret_cast<const void*>(obj + game::P().boxString), &c.text);
            // Structural-only: every valid text box is a candidate. The
            // exactly-one rule below is then what makes this safe.
            if (structuralOnly || matches(c.text)) matching.push_back(std::move(c));
        }

        if (matching.size() != 1) {
            log::warn("chatinput: 入力欄を 1 件に絞れません "
                      "(走査 {} ヒット / 構造的に妥当 {} 件 / 入力 '{}' と一致 {} 件)。"
                      "掴みません",
                      hits.size(), plausible, typedHint, matching.size());
            for (std::size_t i = 0; i < matching.size() && i < 8; ++i) {
                log::info("  候補[{}] {:p} text='{}'", i,
                          reinterpret_cast<void*>(matching[i].obj),
                          matching[i].text);
            }
            // Ambiguity is a FAILURE, and it stays one for longer each time: the
            // heap is not going to become less ambiguous by being walked again
            // sooner.
            const int next = g_scanBackoff.load() + 1;
            g_scanBackoff.store(next > kBackoffSteps ? kBackoffSteps : next);
            return false;
        }

        g_scanBackoff.store(0);   // a clean identification resets the backoff
        g_boxObject.store(matching.front().obj);
        log::info("chatinput: チャット入力欄のオブジェクト {:p} を特定しました "
                  "(走査 {} ヒット / 一致 1 件 / 内容 '{}')",
                  reinterpret_cast<void*>(matching.front().obj), hits.size(),
                  matching.front().text);
        return true;
    }

    bool readBoxText(std::string* out) {
        if (!out) return false;
        const std::uintptr_t box = g_boxObject.load();
        if (!boxObjectValid(box)) return false;
        return readString(reinterpret_cast<const void*>(box + game::P().boxString), out);
    }

    bool boxObjectKnown() { return boxObjectValid(g_boxObject.load()); }

    bool clearBoxText() {
        const std::uintptr_t box = g_boxObject.load();
        if (!boxObjectValid(box)) return false;
        auto* hdr = reinterpret_cast<std::uint8_t*>(box + game::P().boxString);
        if (!mem::isReadable(hdr, sizeof(MsvcString))) return false;

        MsvcString s{};
        std::memcpy(&s, hdr, sizeof(s));
        if (s.capacity >= 0x10) {
            std::uint64_t ptr = 0;
            std::memcpy(&ptr, s.buf, sizeof(ptr));
            if (ptr < 0x10000) return false;
            auto* dst = reinterpret_cast<char*>(ptr);
            if (!mem::isReadable(dst, 1)) return false;
            *dst = '\0';
        } else {
            hdr[0] = '\0';
        }
        // size = 0 LAST: while size is non-zero the buffer must be readable, so the
        // order matters if the game thread reads it in between.
        const std::uint64_t zero = 0;
        std::memcpy(hdr + 16, &zero, sizeof(zero));
        return true;
    }

    void requestBoxScan(const std::string& typedHint) {
        // Nothing to ask for when the box is already good: this is the "only
        // re-acquire when validation failed" rule, enforced at the entry point.
        if (boxObjectValid(g_boxObject.load())) return;
        if (!g_scanWake) return;   // init() has not run (or shutdown has)

        // An EMPTY hint is a valid request: it asks for a structural-only search,
        // which is how the box is known before the first command so the hook can
        // empty it. Coalescing is by "newest wins", so a typing request replaces a
        // pending structural one (and vice versa).
        //
        // THROTTLED, NOT "ONLY ON CHANGE". The worker calls this every 60 ms while
        // the box is unknown. Waking the scanner on every call produced a wakeup
        // storm (and, before the backoff covered the foreground check, hundreds of
        // log lines per second). A change-only test is wrong, because a scan that
        // legitimately failed -- the game was not foreground yet -- must be retried
        // with the SAME hint; this one-second floor allows that without hammering.
        const long long now = static_cast<long long>(GetTickCount64());
        const long long last = g_lastRequestTick.load();
        if (last != 0 && now - last < 1000) return;
        g_lastRequestTick.store(now);

        {
            std::scoped_lock lock(g_hintMutex);
            g_wantedHint = typedHint;
        }
        g_scanWanted.store(true);
        SetEvent(g_scanWake);
    }

    // The scanner thread body.
    //
    // Blocks on the wake event, so it costs nothing while idle, and performs at
    // most one walk per request. `ensureBoxObject` applies the backoff itself,
    // so a flapping request cannot turn into a hot loop of 2.3 GB walks.
    void scannerMain() {
        while (!g_scannerStop.load()) {
            const DWORD r = WaitForSingleObject(g_scanWake, 500);
            if (g_scannerStop.load()) break;
            if (r != WAIT_OBJECT_0) continue;
            if (!g_scanWanted.exchange(false)) continue;

            std::string hint;
            {
                std::scoped_lock lock(g_hintMutex);
                hint = g_wantedHint;
            }
            // An empty hint is meaningful (structural-only search), so it is NOT
            // skipped here.

            // Runs the same single-candidate logic; refuses on ambiguity.
            ensureBoxObject(hint);
        }
    }

    void shutdown() {
        if (!g_scannerThread.joinable()) {
            g_scannerStop.store(true);
            if (g_scanWake) {
                CloseHandle(g_scanWake);
                g_scanWake = nullptr;
            }
            return;
        }
        // Ask it to stop, wake it so it notices immediately, then JOIN: the thread
        // executes this module's code, so it must be gone before the caller frees
        // the module. A walk in flight aborts at its next chunk (see ScanBudget).
        g_scannerStop.store(true);
        if (g_scanWake) SetEvent(g_scanWake);
        g_scannerThread.join();
        if (g_scanWake) {
            CloseHandle(g_scanWake);
            g_scanWake = nullptr;
        }
    }

    std::string status() {
        const char* send = active() ? "送信デツアー有効" : "送信デツアー無効";
        return std::format("{} / 入力欄 {} / 送信観測 {} 件 / 遮断 {} 件", send,
                           boxObjectKnown() ? "特定済み" : "未特定",
                           g_sendSeen.load(), g_sendBlocked.load());
    }

} // namespace mc::chatinput

