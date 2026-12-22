//
// Moonlit NBT Client - chat command interception via a keyboard hook
// (see inputhook.hpp for the reasoning)
//
#include "inputhook.hpp"

#include "../core/log.hpp"
#include "../core/perf.hpp"
#include "chatinput.hpp"
#include "commands.hpp"
#include "draw/input.hpp"
#include "flags.hpp"
#include "window.hpp"

#include <windows.h>
#include <windowsx.h>   // GET_X_LPARAM / GET_Y_LPARAM / GET_WHEEL_DELTA_WPARAM

#include <atomic>
#include <cstdint>
#include <format>
#include <mutex>
#include <string>

namespace mc::inputhook {
    namespace {

        HHOOK             g_hook{};
        HHOOK             g_mouseHook{};
        std::atomic<bool> g_mouseWanted{false};
        std::atomic<bool> g_active{false};
        std::atomic<unsigned long long> g_intercepted{0};
        std::atomic<unsigned long long> g_seenKeys{0};
        std::atomic<unsigned long long> g_wheelEvents{0};
        // Left-button events taken away from the game while one of our windows is
        // open (they are fed to the UI instead).
        std::atomic<unsigned long long> g_leftEvents{0};
        // Cursor updates fed from the hook (our-UI mode only).

        // Guards `g_pending` / `g_chatOpen` / `g_lastKeyTick`.
        //
        // THE CRASH THIS FIXES: the hook callback runs on the thread that pumps
        // messages, while `status()` and `pendingText()` are called from the worker
        // loop and from any logging path. `pendingText()` took this lock but the
        // CALLBACK DID NOT, so the callback could be reallocating `g_pending` while
        // another thread read it -- a use-after-free on the string buffer. A crash
        // dump traced it to `mc::inputhook::pendingText` at +0xbc, i.e. exactly the
        // copy-out, and the game reported it through its own assert handler.
        std::mutex g_mutex;
        std::string g_pending;
        bool        g_chatOpen = false;
        DWORD       g_lastKeyTick = 0;

        // Lock-free mirror of the chat state for the keybind paths (render
        // thread drain + worker hotkey poll), which must not take g_mutex
        // on every key / poll. Updated wherever g_chatOpen changes.
        std::atomic<bool>  g_chatOpenAtomic{false};
        std::atomic<DWORD> g_chatOpenedTick{0};
        std::atomic<DWORD> g_chatClosedTick{0};
        std::atomic<DWORD> g_lastKeyTickAtomic{0};

        void noteChatOpen(bool open) {
            g_chatOpenAtomic.store(open, std::memory_order_relaxed);
            if (open) {
                g_chatOpenedTick.store(GetTickCount(),
                                       std::memory_order_relaxed);
            } else {
                g_chatClosedTick.store(GetTickCount(),
                                       std::memory_order_relaxed);
            }
        }

        // Chat is opened by 'T' (and '/' opens it pre-filled with a slash). Both
        // are handled, but '/' is not tracked into `g_pending` because the game
        // inserts the slash itself.
        bool isChatOpenKey(DWORD vk) {
            return vk == 'T' || vk == 't' || vk == VK_OEM_2 /* '/' and '?' */;
        }

        // A key becomes a printable character. The layout of the
        // FOREGROUND (game) window thread decides, not this hook
        // thread's: GetKeyboardLayout(0) here is the worker pump
        // thread's layout, which inside the game can be an en-US
        // HKL that was never loaded into the process -- ToUnicodeEx
        // then yields nothing and the old US-only fallback turned
        // the JIS colon key (VK_OEM_1, unshifted ':') into ';', so
        // every "key:Type=value" tag-add was rejected for a missing
        // colon (log 2026-12-22 18:48, twice), and Shift+\ never
        // became '_'. Try the foreground layout first, then this
        // thread's; if neither yields a character, fall back to a
        // map matching the layout language (JIS vs US), because the
        // OEM virtual keys mean different legends on each.
        char translate(DWORD vk, DWORD scanCode, bool shift) {
            // Both JIS backslash keys give '_' with Shift in our
            // inputs: the ro key (VK_OEM_102, legend \ _) and the
            // yen key (VK_OEM_5, legend yen |, typed as \ in game).
            // '|' stays available by paste; '_' is what NBT keys
            // actually need (reported 2026-12-22).
            if (shift && (vk == VK_OEM_102 || vk == VK_OEM_5))
                return '_';
            BYTE state[256] = {};
            if (shift) {
                state[VK_SHIFT] = 0x80;
                state[VK_LSHIFT] = 0x80;
                state[VK_RSHIFT] = 0x80;
            }
            if (GetKeyState(VK_CAPITAL) & 1) state[VK_CAPITAL] = 1;
            HKL layouts[2] = {};
            if (HWND fg = GetForegroundWindow()) {
                const DWORD tid = GetWindowThreadProcessId(fg, nullptr);
                if (tid) layouts[0] = GetKeyboardLayout(tid);
            }
            layouts[1] = GetKeyboardLayout(0);
            bool japanese = false;
            for (HKL hkl : layouts) {
                if (!hkl) continue;
                if ((reinterpret_cast<std::uintptr_t>(hkl) & 0xFFFF) ==
                    0x0411)
                    japanese = true;
                wchar_t buf[4] = {};
                const int n =
                    ToUnicodeEx(vk, scanCode, state, buf, 4, 0, hkl);
                if (n == 1 && buf[0] >= 0x20 && buf[0] < 0x7F) {
                    return static_cast<char>(buf[0]);
                }
                if (n < 0) {
                    // Dead key: flush so the next key is not
                    // composed with it.
                    wchar_t flush[4] = {};
                    (void)ToUnicodeEx(VK_SPACE, 0, state, flush, 4, 0,
                                      hkl);
                }
            }
            // A JIS-only key proves the physical layout even when
            // both HKLs above were unusable.
            if (vk == VK_OEM_102 || scanCode == 0x73 ||
                scanCode == 0x7D)
                japanese = true;
            if (vk >= 'A' && vk <= 'Z') {
                return static_cast<char>(shift ? vk : (vk - 'A' + 'a'));
            }
            if (vk >= '0' && vk <= '9') {
                if (!shift) return static_cast<char>(vk);
                // JIS shifted digits: 1! 2" 3# 4$ 5% 6& 7' 8( 9)
                // and Shift+0 yields nothing.
                static const char* shiftedJis = "\0!\"#$%&'()";
                static const char* shiftedUs = ")!@#$%^&*(";
                return (japanese ? shiftedJis : shiftedUs)[vk - '0'];
            }
            if (japanese) {
                switch (vk) {
                case VK_SPACE:      return ' ';
                case VK_OEM_PERIOD: return shift ? '>' : '.';
                case VK_OEM_COMMA:  return shift ? '<' : ',';
                case VK_OEM_1:      return shift ? '*' : ':';
                case VK_OEM_2:      return shift ? '?' : '/';
                case VK_OEM_3:      return shift ? '`' : '@';
                case VK_OEM_4:      return shift ? '{' : '[';
                case VK_OEM_5:      return shift ? '_' : '\\';
                case VK_OEM_6:      return shift ? '}' : ']';
                case VK_OEM_7:      return shift ? '~' : '^';
                case VK_OEM_MINUS:  return shift ? '=' : '-';
                case VK_OEM_PLUS:   return shift ? '+' : ';';
                case VK_OEM_102:    return shift ? '_' : '\\';
                case VK_ADD:        return '+';
                case VK_SUBTRACT:   return '-';
                case VK_MULTIPLY:   return '*';
                case VK_DIVIDE:     return '/';
                default:            return 0;
                }
            }
            switch (vk) {
            case VK_SPACE:  return ' ';
            case VK_OEM_PERIOD: return shift ? '>' : '.';
            case VK_OEM_COMMA:  return shift ? '<' : ',';
            case VK_OEM_1:      return shift ? ':' : ';';
            case VK_OEM_2:      return shift ? '?' : '/';
            case VK_OEM_3:      return shift ? '~' : '`';
            case VK_OEM_4:      return shift ? '{' : '[';
            case VK_OEM_5:      return shift ? '|' : '\\';
            case VK_OEM_6:      return shift ? '}' : ']';
            case VK_OEM_7:      return shift ? '"' : '\'';
            case VK_OEM_MINUS:  return shift ? '_' : '-';
            case VK_OEM_PLUS:   return shift ? '+' : '=';
            case VK_OEM_102:    return shift ? '_' : '\\';
            case VK_ADD:        return '+';
            case VK_SUBTRACT:   return '-';
            case VK_MULTIPLY:   return '*';
            case VK_DIVIDE:     return '/';
            default:            return 0;
            }
        }

        // Modifier state tracked from the hook events themselves.
        // While our UI owns the keyboard every key -- Shift included --
        // is swallowed (return 1) so the game does not sneak, and a
        // swallowed modifier does not reliably show up in
        // GetAsyncKeyState by the time the next key arrives: live
        // 2026-12-22, Shift+\\ still typed '\\' instead of '_'.
        // The hook sees the physical down/up either way, so record it
        // there and OR with the async state (covers a modifier already
        // held before inject / before the UI opened).
        std::atomic<int> g_shiftKeys{0};  // 1=L 2=R 4=generic
        std::atomic<int> g_ctrlKeys{0};

        void noteModifier(DWORD vk, bool isDown) {
            int bit = 0;
            std::atomic<int>* keys = nullptr;
            switch (vk) {
            case VK_LSHIFT:   bit = 1; keys = &g_shiftKeys; break;
            case VK_RSHIFT:   bit = 2; keys = &g_shiftKeys; break;
            case VK_SHIFT:    bit = 4; keys = &g_shiftKeys; break;
            case VK_LCONTROL: bit = 1; keys = &g_ctrlKeys; break;
            case VK_RCONTROL: bit = 2; keys = &g_ctrlKeys; break;
            case VK_CONTROL:  bit = 4; keys = &g_ctrlKeys; break;
            default: return;
            }
            if (isDown) keys->fetch_or(bit);
            else keys->fetch_and(~bit);
        }

        bool shiftDown() {
            return g_shiftKeys.load() != 0 ||
                   (GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0 ||
                   (GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0 ||
                   (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
        }

        bool ctrlDown() {
            return g_ctrlKeys.load() != 0 ||
                   (GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0 ||
                   (GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0 ||
                   (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
        }

        // Retained only so an accidentally-queued close request is visibly dropped
        // instead of silently ignored. NOTHING sets it any more: see `serviceClose`.
        std::atomic<bool> g_closeRequested{false};

        // Measures one hook callback (only while the perf flag is on: the enabled
        // check itself is a relaxed load).
        struct HookTimer {
            std::uint64_t start{mc::perf::enabled() ? mc::perf::nowUs() : 0};
            ~HookTimer() {
                if (start != 0) mc::perf::inputHook(mc::perf::nowUs() - start);
            }
        };

        // Handles Enter: this is where a client command is INTERCEPTED.
        //
        // Returns the value the hook must return (1 to swallow the keystroke, or
        // the chained result to let it through).
        LRESULT handleEnter(int code, WPARAM wparam, LPARAM lparam) {
            // STAGE A: with the send detour installed and intercepting
            // (`sendhook>=2`) this whole path must stay OUT of the way. It used
            // to enqueue the line itself AND swallow Enter, which (a) executed
            // every command twice once the detour was enabled and (b) prevented
            // the detour from ever seeing the send, because the game never
            // received the keystroke. Letting Enter through makes sendChat the
            // single choke point.
            //
            // P1-5: the bypass is conditional on the detour ACTUALLY being
            // installed. On 1.26.63.01 the signature table is absent, so
            // `active()` is false and this keyboard path remains the interceptor
            // instead of leaving the command fail-open.
            if (mc::flags::get().sendHook >= 2 && mc::chatinput::active()) {
                g_chatOpen = false;
                noteChatOpen(false);
                g_pending.clear();
                return CallNextHookEx(g_hook, code, wparam, lparam);
            }

            // TWO SOURCES, AND EITHER ONE IS ENOUGH.
            //
            // `g_pending` is what this hook watched the player type. The box is
            // what the game will actually send. Neither is trustworthy alone:
            //
            //   * the accumulation only starts once the hook has SEEN the key that
            //     opened the chat, so a chat opened another way (the on-screen
            //     button, a different key, an IME, a paste that arrived before the
            //     box was noticed) leaves it empty;
            //   * the box is located by scanning the heap, and that search cannot
            //     always single the real box out. When it cannot, the client holds
            //     NO box at all (see chatinput::ensureBoxObject), so there is no
            //     wrong string to mistake for the truth.
            //
            // The decision is therefore the UNION: if EITHER source is a client
            // command, the keystroke is swallowed. That is deliberately one-sided.
            // Failing to intercept is a real leak -- the line reaches the server --
            // while over-intercepting a line that starts with our own prefix costs
            // nothing, because `.nbt` and `.eject` are names the client owns.
            std::string fromBox;
            const bool boxRead = chatinput::readBoxText(&fromBox);

            std::string line;
            if (boxRead && commands::isClientCommand(fromBox)) {
                line = fromBox;
            } else if (commands::isClientCommand(g_pending)) {
                line = g_pending;
            } else if (!fromBox.empty()) {
                // Neither source is a command; the box is the better text to
                // report, but nothing is swallowed here.
                line = fromBox;
            } else {
                line = g_pending;
            }

            const bool ours = commands::isClientCommand(line);

            // Capture the raw sources BEFORE clearing the accumulation, so the log
            // reports what was actually seen rather than what was left after the
            // reset.
            const std::string typedSoFar = g_pending;
            const bool fromBoxIsCommand = boxRead && commands::isClientCommand(fromBox);
            const bool fromTypingIsCommand = commands::isClientCommand(typedSoFar);

            g_chatOpen = false;
            noteChatOpen(false);
            g_pending.clear();

            if (ours) {
                // THE INTERCEPTION. Swallowing Enter means the game never builds a
                // packet for this line; the chat is then closed to discard what was
                // typed, and the command runs locally. Nothing can reach the server.
                g_intercepted.fetch_add(1);
                // Report BOTH raw sources, not just the verdict. The live failure
                // this replaces was a run where the intercepted line was `.nbt` --
                // the rest of `.nbt help` was missing -- and the log could not say
                // whether the box or the accumulation had lost it.
                log::info("[inputhook] 遮断して実行: '{}' (入力欄='{}' / 自前の記録='{}' / "
                          "判定: 入力欄={} 記録={})",
                          line, boxRead ? fromBox : std::string("(読めず)"), typedSoFar,
                          fromBoxIsCommand, fromTypingIsCommand);
                // THE SECOND HALF OF THE INTERCEPTION: EMPTY THE BOX.
                //
                // Swallowing the keystroke is NOT enough on this build. The game does
                // not take its keyboard input from window messages -- it polls the key
                // state directly -- so the swallowed Enter still looks pressed to it
                // and it goes ahead and sends whatever the box holds. Live proof:
                // `.nbt help` reached the integrated server (and came back as a real
                // `<player> .nbt help` chat line) even though the hook had returned 1
                // and logged 遮断して実行.
                //
                // Clearing the text is what actually stops the leak: the hook runs
                // BEFORE the game reads the box, so it then has nothing to send.
                // Only memory writes happen here (no input API, no I/O), which is
                // what keeps this legal inside the callback.
                //
                // It is done unconditionally -- not only when the box happened to hold
                // exactly the intercepted line -- because a command was recognised from
                // the OTHER source and discarding the typed line is the intent. It is
                // still skipped when no box is held at all, since writing into an
                // unidentified object would corrupt some other widget.
                if (chatinput::boxObjectKnown()) {
                    if (!chatinput::clearBoxText()) {
                        log::warn("[inputhook] 入力欄のテキストを消去できませんでした "
                                  "(送信される可能性)");
                    } else {
                        log::info("[inputhook] 入力欄を空にしました (送信を止めるため)");
                    }
                } else {
                    // No box means the only thing standing between this line and the
                    // server is the swallowed keystroke, which this build ignores.
                    log::warn("[inputhook] 入力欄が未特定のため消去できません "
                              "('{}' が送信される可能性)", line);
                }
                // DO NOT CLOSE THE CHAT HERE.
                //
                // An earlier version asked the worker to send Escape so the UI would
                // look like a real send. That is a LANDMINE: the worker thread is the
                // one that services WH_KEYBOARD_LL, and AttachThreadInput from it
                // leaves the low-level hook dead. Measured live: the first `.nbt help`
                // was intercepted, and from then on NOTHING was intercepted again --
                // `.nbt save` and a second `.nbt help` produced no log line at all,
                // i.e. every later command would have been sent to the server.
                //
                // The input box is emptied instead (below), and the chat is left open.
                commands::enqueue(line);
                return 1;
            }
            // Not ours: let it through untouched.
            return CallNextHookEx(g_hook, code, wparam, lparam);
        }

        LRESULT CALLBACK keyboardProc(int code, WPARAM wparam, LPARAM lparam) {
            const HookTimer timer;
            if (code != HC_ACTION) return CallNextHookEx(g_hook, code, wparam, lparam);

            const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam);
            const DWORD vk = kb->vkCode;
            const bool isDown = (wparam == WM_KEYDOWN || wparam == WM_SYSKEYDOWN);
            // Track modifiers even for key-up / non-foreground events so
            // the state can never stick after a release outside the game.
            noteModifier(vk, isDown);

            // Count every key so `status()` can prove the hook is alive, but do NOT
            // log them: the first 12 keys used to be logged for diagnosis, and that
            // noise pushed the important chat-side lines out of the log tail during
            // testing. A counter is enough to answer "did the hook run at all".
            g_seenKeys.fetch_add(1);

            // Only observe while the GAME owns the foreground window: a hook is
            // process-wide, and eating keys while the user types elsewhere would
            // be an obvious bug. See window.hpp for the identity rule.
            if (!mc::window::isGameForeground()) {
                return CallNextHookEx(g_hook, code, wparam, lparam);
            }

            if (!isDown) {
                return CallNextHookEx(g_hook, code, wparam, lparam);
            }

            // ---- OUR WINDOW OWNS THE KEYBOARD ------------------------------
            //
            // While the ClickGui or the Items window is open every key is
            // swallowed and fed to the client's own queue instead. Without this
            // the game reacted to typing in the search box ("T" opened the chat),
            // which made the search unusable. It also means the game cannot move
            // the player or open its own screens while one of our windows is up.
            //
            // The queue is drained by the render bridge (drainKeyEvents), which is
            // where the UI and the keybinds read keys. `pollGameSource` skips the
            // game's key array while this mode is active, so no key is delivered
            // twice.
            if (gameinput::hookInputActive()) {
                // Windows / system shortcuts must keep working while our UI
                // is open. Swallowing every key here also swallowed the Win
                // key itself, Win+Shift+S, Alt+Tab and Alt+F4, because a
                // low-level hook returning 1 stops the key before the shell
                // sees it. Pass the modifier keys and anything pressed while
                // Win or Alt is held straight through; the UI does not use
                // those combinations. PrintScreen is likewise the shell's.
                const bool winDown =
                    (GetAsyncKeyState(VK_LWIN) & 0x8000) != 0 ||
                    (GetAsyncKeyState(VK_RWIN) & 0x8000) != 0;
                const bool altDown =
                    (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
                if (vk == VK_LWIN || vk == VK_RWIN || vk == VK_APPS ||
                    vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
                    vk == VK_SNAPSHOT || winDown || altDown ||
                    wparam == WM_SYSKEYDOWN) {
                    return CallNextHookEx(g_hook, code, wparam, lparam);
                }
                // Ctrl+V pastes into the search box instead of typing "v".
                // Other Ctrl combinations are swallowed without producing a
                // character, so they neither pollute the search nor reach
                // the game as movement/action keys.
                if (ctrlDown()) {
                    if (vk == 'V' || vk == 'v') {
                        if (OpenClipboard(nullptr)) {
                            if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                                if (const auto* w =
                                        static_cast<const wchar_t*>(
                                            GlobalLock(h))) {
                                    int pushed = 0;
                                    for (const wchar_t* q = w;
                                         *q && pushed < 100; ++q) {
                                        if (*q == L'\r' || *q == L'\n') break;
                                        if (*q >= 0x20 && *q != 0x7F) {
                                            gameinput::pushChar(
                                                static_cast<std::uint32_t>(*q));
                                            ++pushed;
                                        }
                                    }
                                    GlobalUnlock(h);
                                }
                            }
                            CloseClipboard();
                        }
                    }
                    return 1;
                }
                gameinput::pushKey(static_cast<int>(vk), isDown);
                if (const char c = translate(vk, kb->scanCode, shiftDown()); c) {
                    gameinput::pushChar(
                        static_cast<std::uint32_t>(static_cast<unsigned char>(c)));
                }
                return 1;
            }

            // ---- CHARACTERS for the ClickGui / item search.
            //
            // The item list used to be MODAL here because it was an OS window of
            // its own: every key was swallowed and forwarded to it. It is now a
            // panel inside the ClickGui, so key handling follows the §4 path (the
            // game's own key array is polled in the render bridge and the ClickGui
            // consumes the keys there). What the key array cannot provide is the
            // CHARACTER (keyboard layout, Shift, IME), so printable keys are also
            // pushed into the character queue that the render bridge drains into
            // the search box.
            //
            // Nothing is swallowed here: the game keeps receiving its own input,
            // exactly as before the item list was opened.
            if (const char c = translate(vk, kb->scanCode, shiftDown()); c) {
                gameinput::pushChar(
                    static_cast<std::uint32_t>(static_cast<unsigned char>(c)));
            }

            // Everything below reads and writes the shared chat state, so it runs
            // under the same lock that `pendingText()` takes. This is the fix for the
            // use-after-free described at `g_mutex`.
            std::scoped_lock lock(g_mutex);

            const DWORD now = GetTickCount();
            // A chat opened more than ~2 minutes ago and never sent is treated as
            // closed; otherwise a forgotten box would capture unrelated input.
            if (g_chatOpen && now - g_lastKeyTick > 120000) {
                g_chatOpen = false;
                noteChatOpen(false);
                g_pending.clear();
            }
            g_lastKeyTick = now;
            g_lastKeyTickAtomic.store(now, std::memory_order_relaxed);

            // ---- VK_PACKET: a character delivered directly, not a virtual key.
            //
            // This is how Unicode input arrives (the Windows on-screen keyboard,
            // an IME, and tools that inject with KEYEVENTF_UNICODE - which is
            // exactly how the live test harness types). The character is in
            // `scanCode` as a UTF-16 code unit; there is no virtual key to
            // translate, so without this branch the typed text is invisible to the
            // hook and the accumulated line stays empty.
            if (vk == VK_PACKET) {
                if (!g_chatOpen) return CallNextHookEx(g_hook, code, wparam, lparam);
                const wchar_t wc = static_cast<wchar_t>(kb->scanCode);
                if (wc == L'\r' || wc == L'\n') {
                    // Fall through to the Enter handling below by faking VK_RETURN.
                    // Some injection paths deliver the newline this way.
                    return handleEnter(code, wparam, lparam);
                }
                if (wc == L'\b') {
                    if (!g_pending.empty()) {
                        // Backspace over a UTF-8 continuation byte as well, so a
                        // multi-byte character is removed whole.
                        while (!g_pending.empty() &&
                               (static_cast<unsigned char>(g_pending.back()) & 0xC0) == 0x80) {
                            g_pending.pop_back();
                        }
                        if (!g_pending.empty()) g_pending.pop_back();
                    }
                    return CallNextHookEx(g_hook, code, wparam, lparam);
                }
                if (wc >= 0x20 && wc != 0x7F) {
                    // Also feed the search box: a Unicode character delivered this
                    // way never produces a virtual key the render bridge could
                    // translate.
                    gameinput::pushChar(static_cast<std::uint32_t>(wc));
                    // Encode as UTF-8 so the accumulated line matches what the game
                    // will have in its text box.
                    const unsigned int c = static_cast<unsigned int>(wc);
                    if (c < 0x80) {
                        g_pending.push_back(static_cast<char>(c));
                    } else if (c < 0x800) {
                        g_pending.push_back(static_cast<char>(0xC0 | (c >> 6)));
                        g_pending.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                    } else {
                        g_pending.push_back(static_cast<char>(0xE0 | (c >> 12)));
                        g_pending.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
                        g_pending.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                    }
                }
                return CallNextHookEx(g_hook, code, wparam, lparam);
            }

            // ---- paste keeps the accumulation in sync.
            //
            // Ctrl+V inserts text WITHOUT producing key events, so without this the
            // client's idea of the box (g_pending) would be a PREFIX of what the
            // box really holds. That gap is a leak: a pasted `.nbt save` would look
            // like a non-command and be allowed through to the server.
            //
            // Reading the clipboard here and appending it keeps the two in step.
            if (g_chatOpen && ctrlDown() && (vk == 'V' || vk == 'v')) {
                if (OpenClipboard(nullptr)) {
                    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                        if (const auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
                            std::string utf8;
                            for (const wchar_t* p = w; *p; ++p) {
                                const unsigned int c = *p;
                                if (c == L'\r' || c == L'\n') break;   // one line only
                                if (c < 0x80) {
                                    utf8.push_back(static_cast<char>(c));
                                } else if (c < 0x800) {
                                    utf8.push_back(static_cast<char>(0xC0 | (c >> 6)));
                                    utf8.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                                } else {
                                    utf8.push_back(static_cast<char>(0xE0 | (c >> 12)));
                                    utf8.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
                                    utf8.push_back(static_cast<char>(0x80 | (c & 0x3F)));
                                }
                            }
                            g_pending += utf8;
                            GlobalUnlock(h);
                        }
                    }
                    CloseClipboard();
                }
                // Do not swallow Ctrl+V: the game must still paste it.
                return CallNextHookEx(g_hook, code, wparam, lparam);
            }

            // ---- opening the chat
            // A game screen already owning the cursor (pause / inventory /
            // container / code_screen) means T or '/' does NOT open the
            // chat there. Tracking it as open anyway left chatTextInputActive
            // stuck on -- every later key refreshed the stale timer -- so
            // Insert and the .bind keys stayed suppressed until an Esc
            // happened to clear it (2026-12-20).
            if (!g_chatOpen && isChatOpenKey(vk) && !ctrlDown() &&
                !gameinput::gameScreenActive()) {
                g_chatOpen = true;
                noteChatOpen(true);
                g_pending.clear();
                // '/' pre-fills a slash; the game adds it, so mirror that.
                if (vk == VK_OEM_2) g_pending = "/";
                return CallNextHookEx(g_hook, code, wparam, lparam);
            }

            if (!g_chatOpen) {
                return CallNextHookEx(g_hook, code, wparam, lparam);
            }

            // ---- editing keys while the box is open
            switch (vk) {
            case VK_ESCAPE:
                g_chatOpen = false;
                noteChatOpen(false);
                g_pending.clear();
                return CallNextHookEx(g_hook, code, wparam, lparam);

            case VK_BACK:
                if (!g_pending.empty()) g_pending.pop_back();
                return CallNextHookEx(g_hook, code, wparam, lparam);

            case VK_RETURN:
                return handleEnter(code, wparam, lparam);

            default:
                break;
            }

            // ---- ordinary character
            const char c = translate(vk, kb->scanCode, shiftDown());
            if (c) g_pending.push_back(c);
            return CallNextHookEx(g_hook, code, wparam, lparam);
        }

    } // namespace

    namespace {
        // ------------------------------------------------------------ mouse hook
        //
        // WHY A HOOK AND NOT A GAME GLOBAL.
        //
        // The key array, the cursor and the left button are readable .data globals
        // in the game (offline analysis notes). The WHEEL and the RIGHT
        // BUTTON are not: the wheel appears only as an event-queue entry, and the
        // byte that the previous investigation marked as "the wheel"
        // (0x138e2fdc) was re-checked with a RIP-relative xref scan
        // (offline analysis) and turns out to be an INDEX used while walking a
        // 40-byte event record vector -- not a delta. The right-button globals
        // (0x13acf74c..4e) are the case-function's `sete` results, i.e. an
        // inference, never proven.
        //
        // A low-level mouse hook observes the real WM_MOUSEWHEEL/WM_RBUTTON*
        // messages without consuming them, on the thread that already pumps for the
        // keyboard hook. It adds no guessed game address, which is what the brief
        // asks for: no unverified game call.
        //
        // Only the state that the game globals cannot supply is written: the wheel
        // delta and the right button. Nothing is swallowed, so the game's own
        // mouse handling is untouched.
        // Is the foreground application the game we are injected into?
        //
        // A PID test alone fails for a packaged (UWP) launch, where the visible
        // top-level window belongs to ApplicationFrameHost.exe. The shared rule
        // in window.hpp handles that without the "title contains Minecraft"
        // substring test this used to carry (C-06).

        // Is a SCREEN point inside the published panel rectangle? Converts
        // through the foreground window's client area, the same conversion
        // the menu frame polls the cursor with.
        [[nodiscard]] bool insideBlockedPanel(POINT screenPt) {
            if (!gameinput::blockedRectActive()) return false;
            HWND fg = GetForegroundWindow();
            if (!fg) return false;
            POINT pt = screenPt;
            if (!ScreenToClient(fg, &pt)) return false;
            return gameinput::pointInBlockedRectClient(pt.x, pt.y);
        }

        LRESULT CALLBACK mouseProc(int code, WPARAM wparam, LPARAM lparam) {
            if (code != HC_ACTION) return CallNextHookEx(g_mouseHook, code, wparam, lparam);
            // Mouse-move is by far the hottest LL-hook event (up to
            // 1000/s) and this hook never uses it -- the render loop
            // polls the cursor. Return before ANY foreground/window
            // query: doing that work per move event is what made
            // Insert-open feel heavy (2026-12-21, detour rate
            // 57/s -> 0.7/s in the log).
            if (wparam == WM_MOUSEMOVE)
                return CallNextHookEx(g_mouseHook, code, wparam, lparam);
            const HookTimer timer;
            if (!mc::window::isGameForeground()) {
                // Not our game: never feed UI state from another application.
                return CallNextHookEx(g_mouseHook, code, wparam, lparam);
            }

            switch (wparam) {
            case WM_MOUSEMOVE:
                // The render loop polls GetCursorPos() once per frame instead.
                // Doing GetForegroundWindow/ScreenToClient for every low-level
                // mouse event (up to 1000/s) made the ClickGui feel heavy.
                break;
            case WM_MOUSEWHEEL: {
                const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam);
                const auto delta = static_cast<short>((m->mouseData >> 16) & 0xFFFF);
                if (delta != 0) {
                    // One notch = one unit, sign preserved. The UI decides how
                    // many rows that is (the item list uses 3).
                    gameinput::addWheel(delta > 0 ? 1.0f : -1.0f);
                    g_wheelEvents.fetch_add(1);
                }
                // SWALLOW it: the game would otherwise change the hotbar slot with
                // the same notch ("スクロールするとホットバーも動く").
                return 1;
            }
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP: {
                gameinput::setRightButton(wparam == WM_RBUTTONDOWN);
                // Inside the settings panel the click is ours: swallow it
                // so it cannot press a game menu button behind the panel.
                // Outside keeps the previous pass-through.
                const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam);
                if (insideBlockedPanel(m->pt)) return 1;
                break;
            }
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP: {
                // The hook only exists while one of our windows is open (see
                // setMouseCapture). SWALLOW the click: the game would otherwise
                // treat it as an attack and our UI would lose it. The UI reads the
                // button from gameinput instead.
                //
                // ONLY when the click really is over the game: swallowing the
                // click that activates ANOTHER window left that window unusable
                // ("別タブでマウスが反応しない").
                const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(lparam);
                if (gameinput::blockedRectActive()) {
                    // Menu settings panel open: consume clicks INSIDE the
                    // panel (they must not press the game's buttons behind
                    // it); outside clicks keep their previous handling and
                    // pass through to the game.
                    gameinput::setLeftButton(wparam == WM_LBUTTONDOWN);
                    if (insideBlockedPanel(m->pt)) return 1;
                    return CallNextHookEx(g_mouseHook, code, wparam, lparam);
                }
                HWND target = WindowFromPoint(m->pt);
                DWORD targetPid = 0;
                if (target) GetWindowThreadProcessId(target, &targetPid);
                if (targetPid != GetCurrentProcessId()) {
                    return CallNextHookEx(g_mouseHook, code, wparam, lparam);
                }
                gameinput::setLeftButton(wparam == WM_LBUTTONDOWN);
                const auto n = g_leftEvents.fetch_add(1) + 1;
                // A few lines are enough to prove the hook really sees the click;
                // logging from a low-level hook on every event would add lag.
                if (n <= 4 || (n % 100) == 0) {
                    log::info("[inputhook] UIクリックを横取り ({}, 計 {} 回)",
                              wparam == WM_LBUTTONDOWN ? "down" : "up", n);
                }
                return 1;
            }
            default:
                break;
            }
            return CallNextHookEx(g_mouseHook, code, wparam, lparam);
        }
    } // namespace

    // Defined with the game-window subclass further down; `remove()` below must be
    // able to call it, and it must run before the keyboard hook goes.
    void removeUiSubclass();

    bool install() {
        if (g_hook) return true;
        // A low-level keyboard hook must be installed from a thread that pumps
        // messages, which the client worker loop does not. The hook is therefore
        // installed with a NULL module and serviced by the thread that installed
        // it; the client pumps messages on its own thread below.
        g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardProc, nullptr, 0);
        if (!g_hook) {
            log::error("inputhook: SetWindowsHookExW に失敗しました (err={})", GetLastError());
            return false;
        }
        // The wheel and the right button come from the mouse hook (see mouseProc);
        // the game globals only carry keys / cursor / left button.
        //
        // NOT installed here: a WH_MOUSE_LL hook is delivered to this thread's
        // message queue, and this thread sleeps between loop iterations, so an
        // always-on mouse hook turned every mouse movement on the desktop into a
        // multi-frame stall. It is installed by `serviceMouseHook()` only while the
        // ClickGui is open (see inputhook.hpp).
        g_active.store(true);
        log::info("inputhook: キーボードフックを設置しました (.nbt/.eject を送信前に遮断)");
        return true;
    }

    void remove() {
        // The subclass calls INTO this module: it must be gone before the module
        // can be freed, and before the keyboard hook goes.
        removeUiSubclass();
        if (g_mouseHook) {
            UnhookWindowsHookEx(g_mouseHook);
            g_mouseHook = nullptr;
        }
        if (!g_hook) return;
        if (UnhookWindowsHookEx(g_hook)) {
            log::info("inputhook: キーボードフックを解除しました");
        } else {
            log::warn("inputhook: UnhookWindowsHookEx に失敗しました (err={})", GetLastError());
        }
        g_hook = nullptr;
        g_active.store(false);
    }

    bool active() { return g_active.load(); }

    bool chatTextInputActive() {
        const DWORD now = GetTickCount();
        if (g_chatOpenAtomic.load(std::memory_order_relaxed)) {
            // Self-heal a stuck "chat open": a real chat is a game screen
            // (free cursor), so once the opening grace has passed and no
            // game screen is up, the box was closed without Enter/Esc
            // (mouse click, death, disconnect) or never opened at all.
            // Without this the flag survived until an Esc cleared it and
            // suppressed every keybind meanwhile (2026-12-20).
            const DWORD opened =
                g_chatOpenedTick.load(std::memory_order_relaxed);
            if (opened != 0 && now - opened > 500 &&
                !gameinput::gameScreenActive()) {
                std::unique_lock lock(g_mutex, std::try_to_lock);
                if (lock.owns_lock()) {
                    g_chatOpen = false;
                    g_pending.clear();
                }
                g_chatOpenAtomic.store(false, std::memory_order_relaxed);
            } else {
                // Same ~2 minute stale-box rule as the hook itself: a chat
                // closed by mouse / disconnect never sends Enter or Esc.
                const DWORD last =
                    g_lastKeyTickAtomic.load(std::memory_order_relaxed);
                if (last == 0 || now - last <= 120000) return true;
            }
        }
        // Grace after Enter/Esc closed the box: that key event is still
        // in the render bridge's queue and must not fire a keybind.
        const DWORD closed =
            g_chatClosedTick.load(std::memory_order_relaxed);
        return closed != 0 && now - closed < 350;
    }

    void serviceClose() {
        // DISABLED ON PURPOSE -- see the note in `handleEnter`.
        //
        // This used to send Escape through `discardChat`. Measured live: doing that
        // from the worker thread (the thread that services the keyboard hook) with
        // AttachThreadInput left the hook dead, so only the FIRST command was ever
        // intercepted and everything after it went to the server.
        //
        // The chat is now deliberately left open and only the input box is emptied.
        if (g_closeRequested.exchange(false)) {
            log::info("[inputhook] チャットを閉じる要求を破棄しました "
                      "(フックが死ぬため無効化しています)");
        }
    }

    // ------------------------------------------------ game window subclass
    //
    // Everything the game does with the mouse ultimately arrives at its WINDOW,
    // including the paths no hook can see (WM_POINTER*, or a button read that does
    // not come from WM_LBUTTONDOWN at all). While one of our windows is open the
    // window procedure is swapped for this one: it feeds the client's UI and
    // swallows the mouse, so the world cannot attack and the hotbar cannot scroll.
    std::atomic<bool> g_uiOwned{false};
    // EVERY top-level window of this process is subclassed: the live test showed
    // the foreground window receiving only WM_MOUSEMOVE while the game still
    // attacked, so the input is delivered to a window other than the one we had.
    constexpr int     kMaxSubclass = 32;
    HWND              g_subclassHwnd[kMaxSubclass]{};
    WNDPROC           g_oldWndProc[kMaxSubclass]{};
    int               g_subclassCount{0};
    int               g_uiMsgLogs[16]{};
    std::atomic<unsigned long long> g_uiMsgCount{0};

    [[nodiscard]] const char* mouseMsgName(UINT msg) {
        switch (msg) {
        case WM_MOUSEMOVE: return "MOUSEMOVE";
        case WM_LBUTTONDOWN: return "LBUTTONDOWN";
        case WM_LBUTTONUP: return "LBUTTONUP";
        case WM_LBUTTONDBLCLK: return "LBUTTONDBLCLK";
        case WM_RBUTTONDOWN: return "RBUTTONDOWN";
        case WM_RBUTTONUP: return "RBUTTONUP";
        case WM_MOUSEWHEEL: return "MOUSEWHEEL";
        case WM_POINTERDOWN: return "POINTERDOWN";
        case WM_POINTERUP: return "POINTERUP";
        case WM_POINTERUPDATE: return "POINTERUPDATE";
        case WM_INPUT: return "INPUT";
        default: return nullptr;
        }
    }

    [[nodiscard]] int mouseMsgSlot(UINT msg) {
        switch (msg) {
        case WM_MOUSEMOVE: return 0;
        case WM_LBUTTONDOWN: return 1;
        case WM_LBUTTONUP: return 2;
        case WM_LBUTTONDBLCLK: return 3;
        case WM_RBUTTONDOWN: return 4;
        case WM_RBUTTONUP: return 5;
        case WM_MOUSEWHEEL: return 6;
        case WM_POINTERDOWN: return 7;
        case WM_POINTERUP: return 8;
        case WM_POINTERUPDATE: return 9;
        case WM_INPUT: return 10;
        default: return -1;
        }
    }

    void handleOurWindowMessage(UINT msg, WPARAM wparam, LPARAM lparam) {
        const char* name = mouseMsgName(msg);
        const int slot = mouseMsgSlot(msg);
        const auto n = g_uiMsgCount.fetch_add(1) + 1;
        if (slot >= 0 && slot < static_cast<int>(std::size(g_uiMsgLogs)) &&
            g_uiMsgLogs[slot] < 3) {
            ++g_uiMsgLogs[slot];
            log::info("[inputhook] UI保持中の {} (計 {})", name, n);
        }
        switch (msg) {
        case WM_MOUSEMOVE:
            gameinput::setMousePixels(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam));
            break;
        case WM_LBUTTONDOWN:
            gameinput::setLeftButton(true);
            break;
        case WM_LBUTTONUP:
        case WM_LBUTTONDBLCLK:
            gameinput::setLeftButton(false);
            break;
        case WM_MOUSEWHEEL: {
            const auto delta = static_cast<short>(GET_WHEEL_DELTA_WPARAM(wparam));
            if (delta != 0) gameinput::addWheel(delta > 0 ? 1.0f : -1.0f);
            break;
        }
        default:
            break;
        }
    }

    // Finds the subclass entry for `hwnd`, or -1.
    [[nodiscard]] int subclassIndex(HWND hwnd) {
        for (int i = 0; i < g_subclassCount; ++i) {
            if (g_subclassHwnd[i] == hwnd) return i;
        }
        return -1;
    }

    LRESULT CALLBACK uiWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        const int idx = subclassIndex(hwnd);
        if (g_uiOwned.load(std::memory_order_relaxed) && mouseMsgName(msg) != nullptr) {
            if (gameinput::blockedRectActive() && msg != WM_INPUT) {
                // Menu settings panel: consume only clicks inside the
                // panel; outside clicks pass to the game as before.
                // WM_POINTER* carries SCREEN coordinates, the rest client.
                POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                if (msg == WM_POINTERDOWN || msg == WM_POINTERUP ||
                    msg == WM_POINTERUPDATE) {
                    ScreenToClient(hwnd, &pt);
                }
                if (!gameinput::pointInBlockedRectClient(pt.x, pt.y)) {
                    if (msg == WM_MOUSEMOVE) {
                        gameinput::setMousePixels(pt.x, pt.y);
                    }
                    return CallWindowProcW(
                        idx >= 0 ? g_oldWndProc[idx] : DefWindowProcW, hwnd,
                        msg, wparam, lparam);
                }
            }
            handleOurWindowMessage(msg, wparam, lparam);
            return 0;   // swallowed while one of our windows owns the mouse
        }
        return CallWindowProcW(idx >= 0 ? g_oldWndProc[idx] : DefWindowProcW, hwnd, msg,
                               wparam, lparam);
    }

    BOOL CALLBACK enumGameWindows(HWND hwnd, LPARAM) {
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid != GetCurrentProcessId()) return TRUE;
        if (subclassIndex(hwnd) >= 0) return TRUE;
        if (g_subclassCount >= kMaxSubclass) return FALSE;
        const LONG_PTR old =
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&uiWndProc));
        if (!old) return TRUE;
        g_oldWndProc[g_subclassCount] = reinterpret_cast<WNDPROC>(old);
        g_subclassHwnd[g_subclassCount] = hwnd;
        ++g_subclassCount;
        wchar_t cls[64]{};
        GetClassNameW(hwnd, cls, 63);
        char narrow[128]{};
        WideCharToMultiByte(CP_UTF8, 0, cls, -1, narrow, 127, nullptr, nullptr);
        log::info("[inputhook] ウィンドウをサブクラス化しました (hwnd={:p} class='{}')",
                  static_cast<void*>(hwnd), narrow);
        return TRUE;
    }

    void installUiSubclass() {
        // Re-scanned periodically while owned (throttled): the game creates
        // child windows (CoreWindow / swapchain surface) that receive the
        // pointer messages the top-level window never sees, and they can
        // appear after the panel opens. enumGameWindows dedups.
        static std::uint64_t s_lastScan = 0;
        const std::uint64_t now = GetTickCount64();
        if (g_subclassCount != 0 && now - s_lastScan < 2000) return;
        s_lastScan = now;
        EnumWindows(&enumGameWindows, 0);
        // Child windows of every subclassed top-level window: pointer
        // input for the menu UI is delivered there, bypassing the
        // top-level subclass entirely (click-through behind the panel).
        const int topCount = g_subclassCount;
        for (int i = 0; i < topCount && g_subclassCount < kMaxSubclass; ++i) {
            if (g_subclassHwnd[i]) {
                EnumChildWindows(g_subclassHwnd[i], &enumGameWindows, 0);
            }
        }
        // EnumWindows only reports TOP-LEVEL windows. A raw-input / input-queue
        // window is very often MESSAGE-ONLY (a child of HWND_MESSAGE), which that
        // enumeration never sees -- and the live test's WM_INPUT traffic had to
        // come from somewhere. Walk the message-only chain explicitly.
        HWND msgOnly = nullptr;
        while (g_subclassCount < kMaxSubclass) {
            msgOnly = FindWindowExW(HWND_MESSAGE, msgOnly, nullptr, nullptr);
            if (!msgOnly) break;
            DWORD pid = 0;
            GetWindowThreadProcessId(msgOnly, &pid);
            if (pid != GetCurrentProcessId()) continue;
            if (subclassIndex(msgOnly) >= 0) continue;
            const LONG_PTR old = SetWindowLongPtrW(msgOnly, GWLP_WNDPROC,
                                                   reinterpret_cast<LONG_PTR>(&uiWndProc));
            if (!old) continue;
            g_oldWndProc[g_subclassCount] = reinterpret_cast<WNDPROC>(old);
            g_subclassHwnd[g_subclassCount] = msgOnly;
            ++g_subclassCount;
            wchar_t cls[64]{};
            GetClassNameW(msgOnly, cls, 63);
            char narrow[128]{};
            WideCharToMultiByte(CP_UTF8, 0, cls, -1, narrow, 127, nullptr, nullptr);
            log::info("[inputhook] メッセージ専用ウィンドウをサブクラス化 "
                      "(hwnd={:p} class='{}')", static_cast<void*>(msgOnly), narrow);
        }
        if (g_subclassCount == 0) {
            log::warn("[inputhook] サブクラス化できるゲームウィンドウがありません");
        }
    }

    void removeUiSubclass() {
        g_uiOwned.store(false, std::memory_order_relaxed);
        for (int i = 0; i < g_subclassCount; ++i) {
            if (g_subclassHwnd[i]) {
                SetWindowLongPtrW(g_subclassHwnd[i], GWLP_WNDPROC,
                                  reinterpret_cast<LONG_PTR>(g_oldWndProc[i]));
            }
            g_subclassHwnd[i] = nullptr;
            g_oldWndProc[i] = nullptr;
        }
        if (g_subclassCount != 0) {
            log::info("[inputhook] サブクラス化を解除しました ({} 窓, msg {} 件)",
                      g_subclassCount, g_uiMsgCount.load());
        }
        g_subclassCount = 0;
    }

    void setMouseCapture(bool wanted) { g_mouseWanted.store(wanted); }

    void setUiWindowOwned(bool owned) {
        const bool was = g_uiOwned.exchange(owned, std::memory_order_relaxed);
        if (owned) {
            installUiSubclass();   // throttled re-scan for new child windows
        } else if (owned != was) {
            removeUiSubclass();
        }
    }

    bool uiWindowOwned() { return g_uiOwned.load(std::memory_order_relaxed); }

    bool mouseCaptureWanted() { return g_mouseWanted.load(); }
    bool mouseHookInstalled() { return g_mouseHook != nullptr; }

    void serviceMouseHook() {
        const bool wanted = g_mouseWanted.load();
        if (wanted == (g_mouseHook != nullptr)) return;
        if (wanted) {
            g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, mouseProc, nullptr, 0);
            if (!g_mouseHook) {
                log::warn("inputhook: マウスフックを設置できませんでした (err={}) "
                          "- ホイールと右クリックは使えません", GetLastError());
                g_mouseWanted.store(false);
            } else {
                log::info("inputhook: マウスフックを設置しました (ClickGui 表示中のみ)");
            }
        } else {
            UnhookWindowsHookEx(g_mouseHook);
            g_mouseHook = nullptr;
            log::info("inputhook: マウスフックを解除しました");
        }
    }

    unsigned long long interceptedCount() { return g_intercepted.load(); }

    std::string pendingText() {
        std::scoped_lock lock(g_mutex);
        return g_pending;
    }
    std::string status() {
        if (!g_active.load()) return "キーボードフック未設置";
        return std::format("遮断 {} 件 / 観測 {} キー / ホイール {} / UI左クリック {} / "
                           "マウスフック {}", g_intercepted.load(), g_seenKeys.load(),
                           g_wheelEvents.load(), g_leftEvents.load(),
                           g_mouseHook ? "on" : "off");
    }

} // namespace mc::inputhook
