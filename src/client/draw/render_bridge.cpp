//
// Moonlit Client - render bridge implementation
//
#include "render_bridge.hpp"

#include "../../core/funchook.hpp"
#include "../../core/heap.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../../core/perf.hpp"
#include "../modules/clickgui.hpp"
#include "../modules/settings_window.hpp"
#include "../modules/entitylist_module.hpp"
#include "../modules/hud_editor.hpp"
#include "../modules/itemlist_module.hpp"
#include "../modules/blocknbtkeys_module.hpp"
#include "../modules/entitynbtkeys_module.hpp"
#include "../modules/nbtkeys_module.hpp"
#include "../modules/flatlayers_module.hpp"
#include "../modules/module.hpp"
#include "../flags.hpp"
#include "../game.hpp"
#include "../gamechat.hpp"
#include "../education.hpp"
#include "../hotkeys.hpp"
#include "../commands.hpp"
#include "../inputhook.hpp"
#include "../instance.hpp"
#include "../player.hpp"
#include "../sig.hpp"
#include "../suppress.hpp"
#include "../window.hpp"
#include "draw.hpp"
#include "liquid/liquid_host.hpp"
#include "cursor_state.hpp"
#include "input.hpp"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <mutex>

namespace mc::renderbridge {
    namespace {

        using RenderSceneFn = void (*)(void* self, void* screenContext, void* frameObject);
        using UiContextCtorFn = void (*)(void* self, void* clientInstance,
                                         void* screenContext, void* currentScene);
        using FlushTextFn = void (*)(void* self, float deltaTime, std::uint64_t optional);

        RenderSceneFn   g_originalRender{};
        RenderSceneFn   g_originalUiScene{};
        UiContextCtorFn g_originalCtor{};
        FlushTextFn     g_originalFlushText{};
        hook::FuncHook* g_renderHook{};
        hook::FuncHook* g_eduUiSceneHook{};
        hook::FuncHook* g_ctorHook{};
        hook::FuncHook* g_flushHook{};

        std::atomic<bool>          g_active{false};
        std::atomic<bool>          g_inGame{false};
        std::atomic<std::uint64_t> g_frames{0};
        std::atomic<std::uint64_t> g_flushes{0};
        std::atomic<std::uint64_t> g_ctorCalls{0};
        std::atomic<void*>         g_context{nullptr};
        std::atomic<void*>         g_sceneScreenContext{nullptr};
        // The UIScene (menu) screen context, kept SEPARATE from the in-game
        // one: the ctor detour derives "world context" from the in-game
        // context, and a menu context must not publish its ClientInstance as
        // in-world (P1-8). flushText accepts either as ours.
        std::atomic<void*>         g_uiSceneScreenContext{nullptr};
        // Last InGamePlayScreen::render tick; inWorld() is derived from it.
        std::atomic<std::uint64_t> g_lastSceneMs{0};
        // Menu UI z-order state. menuFrame() only runs on the OUTERMOST
        // UIScene pass, but the game then renders its menu screens (and
        // their buttons) in nested passes whose flushText calls do not
        // match the outer screen context. Queueing the panel/button once
        // in menuFrame therefore flushed them UNDER those screens. The
        // fix is the Education Play button's trick, generalised: record
        // state in menuFrame, then re-queue the menu UI draw-only at
        // EVERY flushText inside the menu pass, so the last flush of the
        // pass paints it above everything the game drew.
        std::atomic<int>           g_uiSceneDepth{0};
        std::atomic<std::uint64_t> g_menuFrameMs{0};
        // First menuFrame tick since the last world scene frame. The world
        // windows are only closed once the menu has been up continuously
        // for a while (see menuFrame): a single stale frame after a long
        // blocking fetch must not read as "left the world".
        std::atomic<std::uint64_t> g_menuSinceMs{0};
        std::atomic<bool>          g_menuButtonHover{false};
        // A game screen (ESC pause / inventory / container) owns the
        // mouse inside a world. Sampled in the scene detour; module
        // keybinds are not dispatched while it is up, so Insert cannot
        // open the ClickGui over the pause screen (2026-12-19).
        std::atomic<bool>          g_gameScreen{false};
        std::atomic<bool>          g_ctorLogged{false};

        // ------------------------------------------------------- cursor grab
        //
        // The game keeps the mouse captured for camera look while a world is
        // running, so an in-game UI is unusable without releasing it. Horion does
        // this through the ClientInstance vtable:
        //     slot 281 (+0x8C8) = release  (called when the GUI OPENS)
        //     slot 280 (+0x8C0) = grab     (called when the GUI CLOSES)
        // Both take only `this`. The instance itself is owned by mc::instance
        // (it validates the CI and holds the grab/release slot targets); this
        // file only decides WHEN to call them.
        std::atomic<bool>         g_guiOpenLast{false};
        // Cursor ownership and release success are separate facts (P1-7); the
        // pure state machine lives in cursor_state.hpp so it can be unit-tested.
        std::mutex                g_cursorMutex;
        CursorState               g_cursor;

        // ------------------------------------------------- grab suppression
        //
        // Releasing the mouse once is not enough: the game calls its own grab
        // again while a world runs, which is why the OS cursor still did not
        // appear on 2026-12-11 even though slot 281 had been called. Horion's
        // answer (and now ours) is to detour the grab function and DROP the call
        // while one of our UIs is open.
        //
        // Defined below; the suppression is installed before the first UI opens.
        [[nodiscard]] bool executableInModule(const void* p);

        hook::FuncHook*           g_grabHook{nullptr};
        void*                     g_grabOriginal{nullptr};   // trampoline
        std::atomic<bool>         g_grabSuppress{false};
        std::atomic<std::uint64_t> g_grabSuppressedCount{0};

        void detourGrab(void* self) {
            if (g_grabSuppress.load(std::memory_order_relaxed)) {
                g_grabSuppressedCount.fetch_add(1, std::memory_order_relaxed);
                return;
            }
            if (g_grabOriginal) {
                reinterpret_cast<void (*)(void*)>(g_grabOriginal)(self);
            }
        }

        // ------------------------------------------------- raw input off/on
        //
        // MEASURED (2026-12-11): swallowing WM_LBUTTONDOWN in the low-level hook
        // did NOT stop the player attacking, and swallowing WM_MOUSEWHEEL did not
        // stop the hotbar scrolling. Both events still reached the game, and the
        // GetRawInputData detour below was never observed to run -- i.e. the game
        // consumes the mouse through RAW INPUT, which no message hook can filter.
        //
        // The reliable switch is to unregister the raw mouse device while one of
        // our windows is open and register it again when the last one closes. The
        // game then receives no WM_INPUT at all: no attacks, no hotbar scroll.
        [[nodiscard]] bool setRawMouseEnabled(bool enabled) {
            RAWINPUTDEVICE dev{};
            dev.usUsagePage = 0x01;   // Generic Desktop
            dev.usUsage = 0x02;       // Mouse
            dev.dwFlags = enabled ? 0u : static_cast<USHORT>(RIDEV_REMOVE);
            dev.hwndTarget = nullptr; // keyboard focus window, like the game does
            if (!RegisterRawInputDevices(&dev, 1, sizeof(dev))) {
                log::warn("input: Raw Input の{}に失敗しました ({})",
                          enabled ? "再登録" : "解除", GetLastError());
                return false;
            }
            log::info("input: マウスの Raw Input を{}しました", enabled ? "再登録" : "解除");
            return true;
        }
        // Menu settings panel click-through guard: while the cursor is
        // INSIDE the panel the raw mouse device is removed, exactly like
        // applyCursor does in-world. The LL hook and the window subclass
        // already swallow the click, yet the game's menu buttons still
        // pressed (2026-12-19 live report) -- its UI (cohtml) is fed by a
        // path neither sees, and raw removal is the switch that stops the
        // in-world attack. Outside the panel the device stays registered,
        // so outside clicks keep their previous handling.
        std::atomic<bool> g_panelRawOff{false};
        void reconcilePanelRaw(bool cursorInsidePanel) {
            if (cursorInsidePanel == g_panelRawOff.load(std::memory_order_relaxed))
                return;
            g_panelRawOff.store(cursorInsidePanel, std::memory_order_relaxed);
            (void)setRawMouseEnabled(!cursorInsidePanel);
            log::info("menu: パネル内クリック貫通防止で Raw Input を{}しました",
                      cursorInsidePanel ? "解除" : "再登録");
        }

        // The GetRawInputData detour is kept as a second line of defence (it also
        // blanks the raw deltas while a window is open). It was NOT observed to
        // run in the live test, so the device switch above is the one that must
        // work; this one costs nothing when it does not fire.
        using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
        hook::FuncHook*      g_rawHook{nullptr};
        GetRawInputDataFn    g_rawOriginal{nullptr};
        std::atomic<std::uint64_t> g_rawSuppressedCount{0};
        int                  g_rawLogs{0};

        // Menu mouse sinks (see game_profile.hpp / findings-menu-input-
        // path.md). GameInput polling feeds these directly, bypassing
        // every window-message filter, so they are hooked and panel-
        // inside events are dropped here. Separate down-latches per
        // sink: one physical click produces one event at EACH sink, in
        // an order we do not control, and each sink's up must be
        // dropped iff its own down was.
        using UiMouseButtonFn = void (*)(int buttonMinus1, int down);
        using InputFeedFn = void (*)(void* device, int button, int down,
                                     int x, int y, int dx, int dy, int data,
                                     int flag);
        hook::FuncHook*   g_uiButtonHook{nullptr};
        hook::FuncHook*   g_inputFeedHook{nullptr};
        hook::FuncHook*   g_inputFeedAHook{nullptr};
        UiMouseButtonFn   g_uiButtonOriginal{nullptr};
        InputFeedFn       g_inputFeedOriginal{nullptr};
        using InputFeedAFn = void (*)(int button, int down, int x, int y,
                                      int dx, int dy, int data);
        InputFeedAFn      g_inputFeedAOriginal{nullptr};
        std::atomic<std::uint32_t> g_uiButtonLatch{0};
        std::atomic<std::uint32_t> g_inputFeedLatch{0};
        std::atomic<std::uint32_t> g_inputFeedALatch{0};
        std::atomic<std::uint64_t> g_sinkSwallowed{0};

        // Removes the hooks THIS file owns. Never HookRegistry::removeAll():
        // suppress.cpp registers in the same registry, and a failed render-bridge
        // init must not disarm another subsystem.
        void removeOwnHooks() {
            for (hook::FuncHook** h : {&g_renderHook, &g_eduUiSceneHook, &g_ctorHook,
                                       &g_flushHook, &g_grabHook, &g_rawHook,
                                       &g_uiButtonHook, &g_inputFeedHook,
                                       &g_inputFeedAHook}) {
                if (*h) {
                    (*h)->remove();
                    *h = nullptr;
                }
            }
            g_originalRender = nullptr;
            g_originalUiScene = nullptr;
            g_originalCtor = nullptr;
            g_originalFlushText = nullptr;
            g_grabOriginal = nullptr;
            g_rawOriginal = nullptr;
            g_uiButtonOriginal = nullptr;
            g_inputFeedOriginal = nullptr;
            g_inputFeedAOriginal = nullptr;
        }

        UINT WINAPI detourGetRawInputData(HRAWINPUT rawInput, UINT command, LPVOID data,
                                          PUINT size, UINT headerSize) {
            const UINT got = g_rawOriginal
                                 ? g_rawOriginal(rawInput, command, data, size, headerSize)
                                 : 0;
            if (data && command == RID_INPUT && got != static_cast<UINT>(-1) &&
                gameinput::hookInputActive()) {
                auto* raw = static_cast<RAWINPUT*>(data);
                if (raw->header.dwType == RIM_TYPEMOUSE) {
                    const USHORT flags = raw->data.mouse.usButtonFlags;
                    if (flags != 0 && g_rawLogs < 5) {
                        ++g_rawLogs;
                        log::info("input: Raw Input のボタン {:#x} を落としました "
                                  "(lLast={},{})", flags, raw->data.mouse.lLastX,
                                  raw->data.mouse.lLastY);
                    }
                    // No attack, no camera movement: our UI owns the mouse.
                    raw->data.mouse.usButtonFlags = 0;
                    raw->data.mouse.lLastX = 0;
                    raw->data.mouse.lLastY = 0;
                    g_rawSuppressedCount.fetch_add(1, std::memory_order_relaxed);
                }
            }
            return got;
        }

        [[nodiscard]] bool installRawInputSuppression() {
            if (g_rawHook) return true;
            HMODULE user32 = GetModuleHandleW(L"user32.dll");
            if (!user32) return false;
            void* target = reinterpret_cast<void*>(
                GetProcAddress(user32, "GetRawInputData"));
            if (!target) {
                log::warn("input: GetRawInputData が解決できません");
                return false;
            }
            g_rawHook = hook::HookRegistry::get().add(
                "user32::GetRawInputData", target,
                reinterpret_cast<void*>(&detourGetRawInputData));
            if (!g_rawHook) {
                log::warn("input: Raw Input 抑制フックを作成できません");
                return false;
            }
            g_rawOriginal = g_rawHook->original<GetRawInputDataFn>();
            if (!g_rawHook->enable()) {
                log::warn("input: Raw Input 抑制フックを有効化できません ({})",
                          g_rawHook->lastError());
                g_rawHook->remove();
                g_rawHook = nullptr;
                g_rawOriginal = nullptr;
                return false;
            }
            log::info("input: Raw Input 抑制フックを設置しました "
                      "(UI表示中はマウスボタン/移動量を落とします)");
            return true;
        }

        // Is the OS cursor inside the published settings-panel rect?
        // Read at event time (not from the frame snapshot): the
        // GameInput poll that produces these events runs on its own
        // cadence relative to the render detour.
        [[nodiscard]] bool cursorInsidePanel() {
            if (!gameinput::blockedRectActive()) return false;
            HWND fg = GetForegroundWindow();
            POINT pt{};
            if (!fg || !GetCursorPos(&pt) || !ScreenToClient(fg, &pt)) {
                return false;
            }
            return gameinput::pointInBlockedRectClient(pt.x, pt.y);
        }

        // Down inside the panel: swallow and latch. Up with the latch
        // set: swallow and clear (even if the panel has since closed
        // or the cursor moved out -- the game never saw the down, so
        // it must not see the up either). Everything else passes.
        [[nodiscard]] bool sinkShouldSwallow(
            std::atomic<std::uint32_t>& latch, int button, bool down,
            bool inside) {
            if (button < 1 || button > 7) return false;
            const std::uint32_t bit = 1u << static_cast<unsigned>(button);
            if (down) {
                if (!inside) return false;
                latch.fetch_or(bit, std::memory_order_relaxed);
                return true;
            }
            return (latch.fetch_and(~bit, std::memory_order_relaxed) &
                    bit) != 0;
        }

        void logSinkSwallow(const char* sink, int button, bool down) {
            const auto n = g_sinkSwallowed.fetch_add(1) + 1;
            if (n <= 6) {
                log::info("menu: {} のボタン{} {} をパネル内で飲みました "
                          "(計 {} 件)", sink, button,
                          down ? "down" : "up", n);
            }
        }

        void detourUiMouseButton(int buttonMinus1, int down) {
            const int button = buttonMinus1 + 1;
            if (sinkShouldSwallow(g_uiButtonLatch, button, down != 0,
                                  cursorInsidePanel())) {
                logSinkSwallow("uiMouseButton", button, down != 0);
                return;
            }
            if (g_uiButtonOriginal) g_uiButtonOriginal(buttonMinus1, down);
        }

        void detourInputFeed(void* device, int button, int down, int x,
                             int y, int dx, int dy, int data, int flag) {
            // Only the menu device, only button events: move/wheel
            // (button == 0) and the grab device (in-world attack) pass
            // untouched. Coordinates are client pixels (i16).
            const auto& profile = game::profile();
            if (button != 0 && profile.inputDeviceA != 0 &&
                device == game::va(profile.inputDeviceA) &&
                sinkShouldSwallow(
                    g_inputFeedLatch, button, down != 0,
                    gameinput::pointInBlockedRectClient(
                        static_cast<std::int16_t>(x),
                        static_cast<std::int16_t>(y)))) {
                logSinkSwallow("inputFeed", button, down != 0);
                return;
            }
            if (g_inputFeedOriginal) {
                if (profile.inputFeedHasData) {
                    g_inputFeedOriginal(device, button, down, x, y, dx, dy,
                                        data, flag);
                } else {
                    // Education: no data argument, arg8 is the flag.
                    using Feed8Fn = void (*)(void*, int, int, int, int,
                                             int, int, int);
                    reinterpret_cast<Feed8Fn>(g_inputFeedOriginal)(
                        device, button, down, x, y, dx, dy, data);
                }
            }
        }

        // Preview's menu-side feed: deviceA-specialised, no device
        // argument, coordinates in r8d/r9d.
        void detourInputFeedA(int button, int down, int x, int y, int dx,
                              int dy, int data) {
            if (button != 0 &&
                sinkShouldSwallow(
                    g_inputFeedALatch, button, down != 0,
                    gameinput::pointInBlockedRectClient(
                        static_cast<std::int16_t>(x),
                        static_cast<std::int16_t>(y)))) {
                logSinkSwallow("inputFeedA", button, down != 0);
                return;
            }
            if (g_inputFeedAOriginal) {
                g_inputFeedAOriginal(button, down, x, y, dx, dy, data);
            }
        }

        void removeSinkHooks() {
            for (hook::FuncHook** h :
                 {&g_uiButtonHook, &g_inputFeedHook, &g_inputFeedAHook}) {
                if (*h) {
                    (*h)->remove();
                    *h = nullptr;
                }
            }
            g_uiButtonOriginal = nullptr;
            g_inputFeedOriginal = nullptr;
            g_inputFeedAOriginal = nullptr;
        }

        [[nodiscard]] bool installMenuMouseSinkHooks() {
            const auto& profile = game::profile();
            struct Sink {
                std::uintptr_t fileVa;
                const char*    name;
                void*          detour;
                hook::FuncHook** slot;
            };
            const Sink sinks[] = {
                {profile.uiMouseButton, "uiMouseButton",
                 reinterpret_cast<void*>(&detourUiMouseButton),
                 &g_uiButtonHook},
                {profile.inputFeed, "inputFeed",
                 reinterpret_cast<void*>(&detourInputFeed),
                 &g_inputFeedHook},
                {profile.inputFeedA, "inputFeedA",
                 reinterpret_cast<void*>(&detourInputFeedA),
                 &g_inputFeedAHook},
            };
            int wanted = 0;
            for (const auto& sink : sinks) {
                if (!sink.fileVa || *sink.slot) continue;
                ++wanted;
                void* target = game::va(sink.fileVa);
                if (!executableInModule(target)) {
                    log::warn("menu: {} のアドレスがモジュール外です",
                              sink.name);
                    removeSinkHooks();
                    return false;
                }
                *sink.slot = hook::HookRegistry::get().add(
                    sink.name, target, sink.detour);
                if (!*sink.slot) {
                    log::warn("menu: {} フックを作成できません", sink.name);
                    removeSinkHooks();
                    return false;
                }
                (*sink.slot)->setMaySkipOriginal(true);
            }
            if (wanted == 0) {
                log::info("menu: マウスシンク未特定ビルドのため貫通防止"
                          "フックは無効です (profile={})", profile.id);
                return false;
            }
            if (g_uiButtonHook) {
                g_uiButtonOriginal =
                    g_uiButtonHook->original<UiMouseButtonFn>();
            }
            if (g_inputFeedHook) {
                g_inputFeedOriginal =
                    g_inputFeedHook->original<InputFeedFn>();
            }
            if (g_inputFeedAHook) {
                g_inputFeedAOriginal =
                    g_inputFeedAHook->original<InputFeedAFn>();
            }
            hook::FuncHook* all[] = {g_uiButtonHook, g_inputFeedHook,
                                     g_inputFeedAHook};
            if (!hook::FuncHook::setEnabledBatch(all, true)) {
                log::warn("menu: マウスシンクフックを有効化できません");
                removeSinkHooks();
                return false;
            }
            log::info("menu: マウスシンクフックを設置しました "
                      "(uiMouseButton={} inputFeed={} inputFeedA={})",
                      g_uiButtonHook != nullptr,
                      g_inputFeedHook != nullptr,
                      g_inputFeedAHook != nullptr);
            return true;
        }

        [[nodiscard]] bool installGrabSuppression(void* grabFn) {
            if (!executableInModule(grabFn)) return false;
            if (g_grabHook) {
                if (g_grabHook->target() == grabFn) return true;
                g_grabHook->remove();
                g_grabHook = nullptr;
            }
            g_grabHook = hook::HookRegistry::get().add(
                "ClientInstance::grabMouse", grabFn, reinterpret_cast<void*>(&detourGrab));
            if (!g_grabHook) {
                log::warn("cursor: grab 抑制フックを作成できません");
                return false;
            }
            g_grabHook->setMaySkipOriginal(true);
            if (!g_grabHook->enable()) {
                log::warn("cursor: grab 抑制フックを有効化できません ({})",
                          g_grabHook->lastError());
                g_grabHook->remove();
                g_grabHook = nullptr;
                return false;
            }
            const auto& mod = mem::mainModule();
            g_grabOriginal = g_grabHook->originalAddress();
            log::info("cursor: grab 抑制フックを設置しました (slot{}={:#x})",
                      game::P().ciSlotGrab,
                      reinterpret_cast<std::uintptr_t>(grabFn) -
                          reinterpret_cast<std::uintptr_t>(mod.base));
            return true;
        }

        [[nodiscard]] bool executableInModule(const void* p) {
            return p && mem::inMainModule(p) && mem::isExecutable(p);
        }

        // Applies the cursor state for "one of our UIs is open". Called on
        // transitions only.
        void applyCursor(bool uiOpen) {
            void* ci = instance::clientInstance();
            if (!ci) return;
            const auto& p = game::P();
            bool released = false;
            if (uiOpen) {
                // Arm the suppression BEFORE releasing, otherwise the game grabs
                // again in the same frame and the cursor never appears.
                (void)installGrabSuppression(instance::grabFunction());
                g_grabSuppress.store(true, std::memory_order_relaxed);
                // No raw mouse at all while the UI owns it: this is what stops
                // the attack and the hotbar scroll, which no message hook could.
                (void)setRawMouseEnabled(false);
                released = instance::release();
                if (!released) {
                    // The slot is not callable (Trust::cursor object whose slot
                    // moved, or a build with no pinned release). Win32 is the
                    // safety net -- it is what Education used before slot 312
                    // was pinned. It counts as "system cursor may be visible".
                    ShowCursor(TRUE);
                    ClipCursor(nullptr);
                    ReleaseCapture();
                }
            } else {
                g_grabSuppress.store(false, std::memory_order_relaxed);
                // Restore the game's raw mouse BEFORE the grab, so it is fully
                // functional the moment the window closes.
                (void)setRawMouseEnabled(true);
                // Our OWN grab must go through the trampoline: the detour above
                // would otherwise drop it.
                void* grab = instance::grabFunction();
                if (g_grabOriginal && g_grabHook && grab &&
                    g_grabHook->target() == grab) {
                    reinterpret_cast<void (*)(void*)>(g_grabOriginal)(ci);
                } else {
                    (void)instance::grab();
                }
                const auto suppressed =
                    g_grabSuppressedCount.exchange(0, std::memory_order_relaxed);
                if (suppressed != 0) {
                    log::info("cursor: ゲームの grab を {} 回抑止しました", suppressed);
                }
            }
            {
                std::scoped_lock lock(g_cursorMutex);
                if (uiOpen) {
                    g_cursor.opened(released);
                } else {
                    g_cursor.closed();
                }
            }
            if (uiOpen && !released) {
                log::warn("cursor: release を呼べませんでした (Win32 フォールバックのみ。"
                          "UI 中は自前カーソルを描きません)");
            } else if (uiOpen) {
                log::info("cursor: {} を呼びました (uiOpen=true)",
                          instance::releaseFunction()
                              ? std::format("release(slot{})", p.ciSlotRelease)
                              : std::string("release(未固定)"));
            } else {
                log::info("cursor: {} を呼びました (uiOpen=false)",
                          instance::grabFunction()
                              ? std::format("grab(slot{})", p.ciSlotGrab)
                              : std::string("grab(未固定)"));
            }
        }

        // How long after the last world scene frame we still count as
        // in-world. Long enough that a frame hitch cannot flash the menu
        // button inside a world, short enough that it appears promptly
        // after leaving one.
        constexpr std::uint64_t kInWorldGraceMs = 750;

        // How long menuFrame must run continuously (no world scene frame
        // in between) before it closes the world windows. The first-open
        // fetch of ItemList / EntityList / NbtKeys blocks the scene frame
        // for seconds (measured 2.1-3.8 s on 2026-12-19); the UIScene pass
        // that ran right after it saw a stale last-scene tick and closed
        // the window it had just filled. A real leave-world keeps
        // menuFrame running, so it still closes, just this much later; a
        // stall-slip is a single frame and the next scene frame resets
        // the timer.
        constexpr std::uint64_t kMenuCloseConfirmMs = 750;

        [[nodiscard]] bool inWorldNow() {
            const std::uint64_t last =
                g_lastSceneMs.load(std::memory_order_relaxed);
            return last != 0 && GetTickCount64() - last < kInWorldGraceMs;
        }

        [[nodiscard]] bool anyUiOpen() {
            if (modules::SettingsWindow::instance().isOpen()) return true;
            auto* gui = modules::ClickGui::instance();
            if (gui && gui->isOpen()) return true;
            auto* list = modules::ItemList::instance();
            if (list && list->isOpen()) return true;
            auto* entities = modules::EntityList::instance();
            if (entities && entities->isOpen()) return true;
            auto* nbtkeys = modules::NbtKeys::instance();
            if (nbtkeys && nbtkeys->isOpen()) return true;
            auto* block = modules::BlockNbtKeys::instance();
            if (block && block->isOpen()) return true;
            auto* entity = modules::EntityNbtKeys::instance();
            if (entity && entity->isOpen()) return true;
            // The HUD editor is a window like the others. It was missing
            // here, so opening it (which closes the ClickGui) read as "no
            // UI open" and the bridge grabbed the cursor back, restored
            // Raw Input and dropped the input hooks in the same frame --
            // the editor was up but the mouse never appeared (2026-12-19).
            auto* editor = modules::HudEditor::instance();
            return editor && editor->isOpen();
        }

        // Key priority, highest first:
        //   1. the menu settings window (capture / Esc / Insert-to-close),
        //   2. the ClickGui's keybind CAPTURE (so Insert can be re-assigned while
        //      a keybind capture is listening; it is a normal key then),
        //   3. the Items UI (search box editing, scrolling, Esc),
        //   4. the module keybinds (Insert = ClickGui toggle by default,
        //      in-world only -- the menu frame routes Insert itself).
        //
        // There is deliberately NO key that opens an old "item panel": F4 was
        // removed. `.items` / `.item` and the ClickGui row are the only item
        // entry points, and they open the separate Items window -- which is why
        // Insert closing/opening the ClickGui cannot be shadowed here.
        // True while typed text owns the keyboard: the game chat, or a
        // focused ItemList / EntityList search box. Module keybinds are
        // not dispatched then -- a bound letter is just a letter.
        [[nodiscard]] bool textInputNow() {
            if (inputhook::chatTextInputActive()) return true;
            if (auto* list = modules::ItemList::instance();
                list && list->searchFocused()) {
                return true;
            }
            if (auto* entities = modules::EntityList::instance();
                entities && entities->searchFocused()) {
                return true;
            }
            if (auto* flat = modules::FlatLayers::instance();
                flat && flat->textEditing()) {
                return true;
            }
            if (liquidhost::textInputActive()) return true;
            return false;
        }

        // Is a GAME screen up inside the world? While playing, the game
        // grabs the mouse (OS cursor hidden, clipped to the window);
        // the pause / inventory / container screens release it. Our own
        // windows release it too, so this is only sampled while none of
        // ours is open (the scene detour owns that ordering).
        [[nodiscard]] bool gameScreenNow() {
            if (!mc::window::isGameForeground()) return false;
            CURSORINFO ci{};
            ci.cbSize = sizeof(ci);
            if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING)) {
                return true;
            }
            // Cursor hidden but unclipped also means the game let go:
            // grabbed play clips to (at most) the client area.
            RECT clip{};
            HWND fg = GetForegroundWindow();
            RECT client{};
            if (fg && GetClipCursor(&clip) && GetClientRect(fg, &client)) {
                const long clipW = clip.right - clip.left;
                const long clipH = clip.bottom - clip.top;
                const long clientW = client.right - client.left;
                const long clientH = client.bottom - client.top;
                if (clipW > clientW + 2 || clipH > clientH + 2) return true;
            }
            return false;
        }

        void drainKeyEvents() {
            // Publish for the worker-thread .bind poll (hotkeys.cpp).
            gameinput::setTextInputActive(textInputNow());
            gameinput::setGameScreenActive(
                g_gameScreen.load(std::memory_order_relaxed));
            int vk = 0;
            bool down = false;
            while (gameinput::popKey(vk, down)) {
                if (!down) continue;  // only act on the transition to down

                bool consumed = false;
                // The menu settings window first: its Esc/Insert close and
                // keybind capture must win over module keybinds, or Insert
                // would open the ClickGui on the menu behind it.
                if (modules::SettingsWindow::instance().handleKey(vk)) {
                    consumed = true;
                }
                if (!consumed) {
                    if (auto* gui = modules::ClickGui::instance();
                        gui && gui->isOpen() && gui->handleKey(vk)) {
                        consumed = true;
                    }
                }
                if (!consumed) {
                    if (auto* list = modules::ItemList::instance(); list &&
                        list->handleKey(vk)) {
                        consumed = true;
                    }
                }
                if (!consumed) {
                    if (auto* entities = modules::EntityList::instance(); entities &&
                        entities->handleKey(vk)) {
                        consumed = true;
                    }
                }
                if (!consumed) {
                    if (auto* nbtkeys = modules::NbtKeys::instance(); nbtkeys &&
                        nbtkeys->handleKey(vk)) {
                        consumed = true;
                    }
                }
                if (!consumed) {
                    if (auto* block = modules::BlockNbtKeys::instance();
                        block && block->handleKey(vk)) {
                        consumed = true;
                    }
                }
                if (!consumed) {
                    if (auto* entity = modules::EntityNbtKeys::instance();
                        entity && entity->handleKey(vk)) {
                        consumed = true;
                    }
                }
                if (!consumed) {
                    // Esc closes the HUD editor (its handleKey was never
                    // called before, so Esc did nothing there).
                    if (auto* editor = modules::HudEditor::instance();
                        editor && editor->handleKey(vk)) {
                        consumed = true;
                    }
                }
                // Re-check per key: Esc/Enter may have just left the
                // search box, and the chat-open key (T / '/') must not
                // toggle a module bound to it either.
                // Re-check per key (see above); a game screen (ESC
                // pause etc.) also owns the keyboard for keybind
                // purposes -- Insert there must not open the ClickGui.
                // Closing one of OUR windows still works: its handleKey
                // ran above, and g_gameScreen is only sampled while
                // none of ours is open.
                if (!consumed && !textInputNow() &&
                    !g_gameScreen.load(std::memory_order_relaxed)) {
                    modules::ModuleMgr::get().keyPressed(vk);
                }
            }
        }

        // Typed CHARACTERS for the item search box.
        //
        // The key array gives virtual keys only, so the character queue is fed by
        // the keyboard hook (which sees the layout and Shift). Nothing is consumed
        // unless the search box has focus, and when nothing consumes the queue its
        // entries are simply dropped -- so a closed GUI cannot accumulate stale
        // characters.
        void drainCharEvents() {
            std::uint32_t cp = 0;
            while (gameinput::popChar(cp)) {
                if (liquidhost::handleChar(cp)) continue;
                if (auto* list = modules::ItemList::instance(); list && list->enabled()) {
                    (void)list->handleChar(cp);
                }
                if (auto* entities = modules::EntityList::instance();
                    entities && entities->enabled()) {
                    (void)entities->handleChar(cp);
                }
                if (auto* nbtkeys = modules::NbtKeys::instance();
                    nbtkeys && nbtkeys->enabled()) {
                    (void)nbtkeys->handleChar(cp);
                }
                if (auto* block = modules::BlockNbtKeys::instance();
                    block && block->enabled()) {
                    (void)block->handleChar(cp);
                }
                if (auto* entity = modules::EntityNbtKeys::instance();
                    entity && entity->enabled()) {
                    (void)entity->handleChar(cp);
                }
                if (auto* flat = modules::FlatLayers::instance();
                    flat && flat->textEditing()) {
                    (void)flat->handleChar(cp);
                }
            }
        }


        // ---------------------------------------------------- main menu frame
        //
        // The settings button on the main menu (top-left, opposite the game's
        // Social button in the top-right) and the SETTINGS WINDOW it opens
        // (modules/settings_window.hpp -- a single centred panel, not the
        // in-world ClickGui), driven from UIScene::render while no world
        // scene has rendered recently. The queued draw commands are flushed
        // by flushText inside the same UIScene pass, exactly like the
        // Education Play button.
        //
        // Input here is OS-polled (cursor + buttons, the Education button's
        // proven path): the game's input globals are written by its captured
        // -mouse path and are not trustworthy on the menu. The cursor pixels
        // are converted with the SAME metrics the draw layer records with
        // (draw::guiScale/uiScale, refreshed from the menu GuiData above),
        // so the button's hit rectangle is its drawn rectangle. Keys are
        // the one exception -- while the window is open the keyboard hook
        // owns them and drainKeyEvents() applies capture/Esc/Insert; while
        // it is closed only the ClickGui keybind is edge-polled, so Insert
        // opens the settings window from the menu (in a world Insert keeps
        // toggling the ClickGui through ModuleMgr, unchanged).
        void drawMenuButton(bool hover) {
            const draw::Rect button{6.0f, 6.0f, 60.0f, 18.0f};
            // Minecraft-style bevelled button: black outline, grey face
            // (blue-grey on hover), light top/left edge and dark
            // bottom/right edge.
            const auto face = draw::Color::rgba(hover ? 0x7A86A8FF : 0x6E6E6EFF);
            const auto light = draw::Color::rgba(hover ? 0xB9C5E2FF : 0xA8A8A8FF);
            const auto dark = draw::Color::rgba(hover ? 0x454F68FF : 0x3F3F3FFF);
            draw::fillRect(button, draw::Color::rgba(0x000000FF));
            draw::fillRect(
                draw::Rect{button.x + 1.0f, button.y + 1.0f,
                           button.w - 2.0f, button.h - 2.0f},
                face);
            draw::fillRect(
                draw::Rect{button.x + 1.0f, button.y + 1.0f,
                           button.w - 2.0f, 1.0f},
                light);
            draw::fillRect(
                draw::Rect{button.x + 1.0f, button.y + 1.0f, 1.0f,
                           button.h - 2.0f},
                light);
            draw::fillRect(
                draw::Rect{button.x + 1.0f, button.bottom() - 2.0f,
                           button.w - 2.0f, 1.0f},
                dark);
            draw::fillRect(
                draw::Rect{button.right() - 2.0f, button.y + 1.0f, 1.0f,
                           button.h - 2.0f},
                dark);
            draw::text(
                draw::Rect{button.x, button.y + 0.5f, button.w, button.h},
                "Moonlit Settings", draw::Color::rgba(0xFFFFFFFF), 8.5f,
                draw::Align::Center, true);
        }

        // Draw-only re-queue of the menu UI, called from detourFlushText
        // immediately before draw::flush (see g_uiSceneDepth above). The
        // settings window replaces the button while open, so the button
        // is never drawn over the panel either.
        //
        // The panel/button are BUILT once per menu frame in menuFrame
        // and snapshotted (draw::snapshotQueue); here the recorded
        // commands are only replayed. Rebuilding at every flushText
        // (the old behaviour) multiplied the build cost by the number
        // of flushText calls in the pass (~3/frame on the title
        // screen), and each build measured module names/descriptions
        // through ~1 ms game calls -- that was the "settings is heavy"
        // report of 2026-12-21. The fallback rebuild stays for the
        // first pass before any menuFrame ran.
        std::uint64_t g_menuBuilds = 0;
        std::uint64_t g_menuReplays = 0;
        // Menu-pass flush shape: how many flushText replays one
        // UIScene pass actually contains, and at what nesting depth.
        // The panel is replayed at every one of them for z-order;
        // whether that multiplier is ~3 or ~10 decides if replay
        // reduction is worth the z-order risk, and the log had no
        // way to tell (2026-12-21, main menu still heavy).
        std::atomic<std::uint64_t> g_menuPassFlushes{0};
        std::atomic<int> g_menuPassMaxDepth{0};
        std::uint64_t g_menuStatsLastMs = 0;
        std::uint64_t g_menuStatsBuilds = 0;
        std::uint64_t g_menuBuildUs = 0;
        std::uint64_t g_menuPerfLastMs = 0;
        bool g_menuLogNextBuild = false;
        std::uint64_t g_menuLastBuildUs = 0;

        void menuDrawOnly() {
            if (draw::replaySnapshot()) {
                ++g_menuReplays;
                return;
            }
            auto& settings = modules::SettingsWindow::instance();
            if (settings.isOpen()) {
                // Liquid draws the settings panel in Present; the
                // old panel is retired and never rebuilt here.
            } else {
                drawMenuButton(g_menuButtonHover.load(std::memory_order_relaxed));
            }
        }

        // Snapshot whatever menuFrame just queued (panel or button),
        // then clear the live queue: flushText replays the snapshot.
        // Also the settings-build measurement: one always-on log line
        // on open, and a 5 s summary behind the perf flag.
        void snapshotMenuUi(bool settingsOpen) {
            const std::size_t commands = draw::queuedCount();
            draw::snapshotQueue();
            draw::clearQueue();
            if (settingsOpen && g_menuLogNextBuild) {
                g_menuLogNextBuild = false;
                log::info("settings: パネル構築 {:.3f}ms commands={} "
                          "(flushTextでは再利用、再構築しない)",
                          static_cast<double>(g_menuLastBuildUs) / 1000.0,
                          commands);
            }
            if (settingsOpen) {
                const std::uint64_t nowMs = GetTickCount64();
                if (g_menuStatsLastMs == 0) {
                    g_menuStatsLastMs = nowMs;
                    g_menuStatsBuilds = g_menuBuilds;
                    g_menuPassFlushes.store(0, std::memory_order_relaxed);
                    g_menuPassMaxDepth.store(0, std::memory_order_relaxed);
                } else if (nowMs - g_menuStatsLastMs >= 5000) {
                    const std::uint64_t passes =
                        g_menuBuilds - g_menuStatsBuilds;
                    const std::uint64_t flushes =
                        g_menuPassFlushes.exchange(
                            0, std::memory_order_relaxed);
                    log::info("menu統計: passes={} flushes={} "
                              "flush/pass={:.2f} maxDepth={} commands={}",
                              passes, flushes,
                              passes ? static_cast<double>(flushes) /
                                           static_cast<double>(passes)
                                     : 0.0,
                              g_menuPassMaxDepth.exchange(
                                  0, std::memory_order_relaxed),
                              draw::snapshotCount());
                    g_menuStatsLastMs = nowMs;
                    g_menuStatsBuilds = g_menuBuilds;
                }
            } else {
                g_menuStatsLastMs = 0;
            }
            if (mc::perf::enabled()) {
                const std::uint64_t nowMs = GetTickCount64();
                if (g_menuPerfLastMs == 0) g_menuPerfLastMs = nowMs;
                if (nowMs - g_menuPerfLastMs >= 5000) {
                    log::info("perf/menu: builds={} replays={} "
                              "buildAvg={:.3f}ms commands={}",
                              g_menuBuilds, g_menuReplays,
                              g_menuBuilds
                                  ? static_cast<double>(g_menuBuildUs) /
                                        static_cast<double>(g_menuBuilds) /
                                        1000.0
                                  : 0.0,
                              draw::snapshotCount());
                    g_menuBuilds = 0;
                    g_menuReplays = 0;
                    g_menuBuildUs = 0;
                    g_menuPerfLastMs = nowMs;
                }
            }
        }

        void menuFrame(bool inputFedByEdu) {
            auto* gui = modules::ClickGui::instance();
            auto& settings = modules::SettingsWindow::instance();

            // Pause screen, not the main menu: the world scene can stop
            // rendering under the ESC screen, which used to read as
            // "left the world" here -- the settings button appeared on
            // the pause screen and Insert opened the settings window
            // over it. A live LocalPlayer means we are still in that
            // world, so no menu UI and no world-window closing. After
            // a real leave the player is gone and the menu works as
            // before. (Inventory/chat keep the scene rendering; the
            // scene detour's cursor sample covers those.)
            if (instance::snapshot().inWorld && instance::localPlayer()) {
                // Present keeps firing under the pause screen while
                // the scene render does not: hide the Liquid panel.
                liquidhost::menuFrame();
                g_gameScreen.store(true, std::memory_order_relaxed);
                gameinput::setGameScreenActive(true);
                if (settings.isOpen()) settings.setOpen(false);
                draw::clearSnapshot();
                g_menuSinceMs.store(0, std::memory_order_relaxed);
                return;
            }
            // Real menu: no game screen owns the mouse here. The
            // Liquid panel is fed below, once the mouse state for
            // this frame is known (menuSettingsFrame); it draws the
            // settings list when the style is Liquid, and hides
            // itself / the HUD otherwise.
            g_gameScreen.store(false, std::memory_order_relaxed);
            gameinput::setGameScreenActive(false);

            // A world window must not survive onto the menu (kick/disconnect
            // with it open): close it here instead of queueing a request
            // that only a world frame would apply. The ClickGui is in-world
            // only now, so it closes here too -- the menu has the settings
            // window instead.
            //
            // BUT only once the menu is CONFIRMED (kMenuCloseConfirmMs of
            // continuous menuFrame with no scene frame in between). One
            // stale frame after a blocking first-open fetch is not a
            // leave-world; closing there was the bug where the window was
            // already gone when the fetch finished. The settings button /
            // window below are NOT gated: they may appear on the first
            // stale frame as before.
            const std::uint64_t nowMs = GetTickCount64();
            std::uint64_t menuSince =
                g_menuSinceMs.load(std::memory_order_relaxed);
            if (menuSince == 0) {
                menuSince = nowMs;
                g_menuSinceMs.store(nowMs, std::memory_order_relaxed);
            }
            const bool menuConfirmed =
                nowMs - menuSince >= kMenuCloseConfirmMs;
            if (menuConfirmed) {
            if (auto* list = modules::ItemList::instance(); list && list->isOpen()) {
                list->closeWindow();
                log::info("menu: ワールド外のため Items UI を閉じました");
            }
            if (auto* entities = modules::EntityList::instance();
                entities && entities->isOpen()) {
                entities->closeWindow();
                log::info("menu: ワールド外のため Entities UI を閉じました");
            }
            if (auto* nbtkeys = modules::NbtKeys::instance();
                nbtkeys && nbtkeys->isOpen()) {
                nbtkeys->closeWindow();
                log::info("menu: ワールド外のため NbtKeys UI を閉じました");
            }
            if (auto* block = modules::BlockNbtKeys::instance();
                block && block->isOpen()) {
                block->closeWindow();
                log::info("menu: ワールド外のため BlockNbtKeys UI を閉じました");
            }
            if (auto* entity = modules::EntityNbtKeys::instance();
                entity && entity->isOpen()) {
                entity->closeWindow();
                log::info("menu: ワールド外のため EntityNbtKeys UI を閉じました");
            }
            if (gui && gui->isOpen()) {
                gui->setEnabled(false);
                log::info("menu: ワールド外のため ClickGui を閉じました "
                          "(設定は設定ウィンドウで)");
            }
            if (auto* editor = modules::HudEditor::instance();
                editor && editor->isOpen()) {
                editor->setEnabled(false);
                log::info("menu: ワールド外のため HUD Editor を閉じました");
            }
            }  // menuConfirmed

            draw::refreshMetrics();
            g_menuFrameMs.store(GetTickCount64(), std::memory_order_relaxed);
            const bool foreground = mc::window::isGameForeground();
            bool settingsOpen = settings.isOpen();

            // Leaving a world with a UI open had armed the grab suppression
            // and removed the raw mouse device (applyCursor in the scene
            // detour). Closing it here must undo that, or the next world
            // would start with no mouse. No grab call: the menu owns the
            // cursor. g_guiOpenLast is cleared so entering a world with a
            // UI open re-applies the release there.
            if (!settingsOpen && g_guiOpenLast.load(std::memory_order_relaxed)) {
                g_guiOpenLast.store(false, std::memory_order_relaxed);
                g_grabSuppress.store(false, std::memory_order_relaxed);
                (void)setRawMouseEnabled(true);
                {
                    std::scoped_lock lock(g_cursorMutex);
                    g_cursor.closed();
                }
                log::info("menu: カーソル所有を解除しました (Raw Input 再登録)");
            }

            gameinput::setTextInputActive(false);
            gameinput::useHookInput(settingsOpen);
            inputhook::setMouseCapture(settingsOpen);
            inputhook::setUiWindowOwned(settingsOpen);
            suppress::setActive(false);

            // Opening the window flips useHookInput on, which resets the left
            // button to "up" (input.cpp). The OS poll below would then report
            // the still-held button as a fresh press on the very next frame,
            // and that phantom click would land on the panel (or, on close,
            // re-open it from the button). On the first frame after an
            // open/close transition, re-sync the held state to the physical
            // buttons without counting an edge.
            static bool s_prevSettingsOpen = false;
            if (foreground) {
                gameinput::setScaleFactors(draw::guiScale(), draw::uiScale());
                if (HWND hwnd = GetForegroundWindow()) {
                    POINT pt{};
                    if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt)) {
                        gameinput::setMousePixels(pt.x, pt.y);
                    }
                }
                const bool leftDown =
                    (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
                const bool rightDown =
                    (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
                if (settingsOpen != s_prevSettingsOpen) {
                    gameinput::syncButtons(leftDown, rightDown);
                }
                gameinput::setLeftButton(leftDown);
                gameinput::setRightButton(rightDown);
                gameinput::setValid(true);
            }
            s_prevSettingsOpen = settingsOpen;
            // Education's beginUiFrame already began this input frame when its
            // Play button is showing; beginning again would eat the click edge
            // it just produced. Our feed above writes the same state, so the
            // snapshot it took stays correct.
            if (!inputFedByEdu) gameinput::beginFrame();

            if (foreground) {
                if (settingsOpen) {
                    // Hook-owned keys: keybind capture, Esc, Insert-to-close.
                    drainKeyEvents();
                    drainCharEvents();
                    if (liquidhost::takeMenuCloseRequest())
                        settings.setOpen(false);
                    settingsOpen = settings.isOpen();
                } else if (gui && gui->keybind() != 0) {
                    static bool s_keybindDown = false;
                    const bool down =
                        (GetAsyncKeyState(gui->keybind()) & 0x8000) != 0;
                    if (down && !s_keybindDown) {
                        settings.setOpen(true);
                        g_menuLogNextBuild = true;
                        settingsOpen = true;
                        log::info("menu: キーバインドで設定ウィンドウを開きました");
                    }
                    s_keybindDown = down;
                }
            }

            draw::beginFrame();
            const auto& in = gameinput::state();

            if (settingsOpen) {
                // Liquid only: the Present hook draws the settings
                // panel; feed it this frame's mouse and snapshot an
                // EMPTY queue so flushText replays nothing old over
                // it. No old-panel fallback (retired 2026-12-30).
                const std::uint64_t buildStart = mc::perf::nowUs();
                (void)liquidhost::menuSettingsFrame(true);
                ++g_menuBuilds;
                g_menuLastBuildUs = mc::perf::nowUs() - buildStart;
                g_menuBuildUs += g_menuLastBuildUs;
                if (liquidhost::takeMenuCloseRequest()) {
                    // Close button: snapshot the menu button instead.
                    settings.setOpen(false);
                    (void)liquidhost::menuSettingsFrame(false);
                    draw::clearQueue();
                    drawMenuButton(false);
                    snapshotMenuUi(false);
                } else {
                    snapshotMenuUi(true);
                }
                reconcilePanelRaw(
                    foreground && in.valid &&
                    gameinput::pointInBlockedRect(in.mouseX, in.mouseY));
                return;
            }
            reconcilePanelRaw(false);
            // Settings closed: Liquid panel/HUD stay hidden on the
            // menu (its close animation still plays in Present).
            (void)liquidhost::menuSettingsFrame(false);

            // Settings button: top-left, opposite the Social button (top
            // -right). Design units, like every other module rectangle;
            // `in.mouseX/Y` are in the same units (pixels divided by the
            // guiScale/uiScale the draw layer just recorded with).
            const draw::Rect button{6.0f, 6.0f, 60.0f, 18.0f};
            const bool hover = foreground && in.valid &&
                               button.contains(in.mouseX, in.mouseY);
            g_menuButtonHover.store(hover, std::memory_order_relaxed);
            if (hover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                settings.setOpen(true);
                g_menuLogNextBuild = true;
                log::info("menu: 設定ボタンで設定ウィンドウを開きました");
                const std::uint64_t buildStart = mc::perf::nowUs();
                (void)liquidhost::menuSettingsFrame(true);
                ++g_menuBuilds;
                g_menuLastBuildUs = mc::perf::nowUs() - buildStart;
                g_menuBuildUs += g_menuLastBuildUs;
                snapshotMenuUi(true);
                return;
            }
            // Build the button here and snapshot it; detourFlushText
            // replays it above the game screens (same z-order reason
            // as the settings window above).
            drawMenuButton(hover);
            snapshotMenuUi(false);
        }

        // ---------------------------------------------------- detours
        // UIScene::render runs on the start/title screen (and every other
        // menu), where InGamePlayScreen::render does not. Two things are
        // driven from this pass: the Education Play button, and -- while no
        // world scene has rendered recently -- the main-menu settings button
        // + settings window (menuFrame). In-world the detour only records the UI
        // screen context; the scene detour drives everything there.
        void detourUiSceneRender(void* self, void* screenContext, void* frameObject) {
            static thread_local int s_depth = 0;
            ++s_depth;
            g_uiSceneDepth.fetch_add(1, std::memory_order_relaxed);
            const bool outer = (s_depth == 1);
            if (outer) {
                g_uiSceneScreenContext.store(screenContext,
                                             std::memory_order_relaxed);
                const bool fedByEdu = mc::edu::beginUiFrame(screenContext);
                if (!inWorldNow()) menuFrame(fedByEdu);
            }
            if (g_originalUiScene) g_originalUiScene(self, screenContext, frameObject);
            if (outer) {
                mc::edu::endUiFrame();
            }
            g_uiSceneDepth.fetch_sub(1, std::memory_order_relaxed);
            --s_depth;
        }

        void detourSceneRender(void* self, void* screenContext, void* frameObject) {
            ++g_frames;
            g_inGame.store(true, std::memory_order_relaxed);
            g_lastSceneMs.store(GetTickCount64(), std::memory_order_relaxed);
            // A world frame ran: any menu confirmation in progress is void.
            g_menuSinceMs.store(0, std::memory_order_relaxed);
            mc::edu::noteWorldFrame();
            if (game::isEducationVersion()) {
                static std::uint64_t s_lastMs = 0;
                static std::uint64_t s_lastFrames = 0;
                const std::uint64_t nowMs = GetTickCount64();
                if (s_lastMs && nowMs - s_lastMs >= 5000) {
                    const auto frames = g_frames.load(std::memory_order_relaxed);
                    log::info("edu: render {:.1f} fps (frames +{} / {} ms)",
                              static_cast<double>(frames - s_lastFrames) * 1000.0 /
                                  static_cast<double>(nowMs - s_lastMs),
                              frames - s_lastFrames, nowMs - s_lastMs);
                    s_lastMs = nowMs;
                    s_lastFrames = frames;
                } else if (!s_lastMs) {
                    s_lastMs = nowMs;
                    s_lastFrames = g_frames.load(std::memory_order_relaxed);
                }
            }
            const bool perfOn = mc::perf::enabled();
            // Always timed (two QPC reads/frame): the slow-frame log
            // below must work without the perf flag, or "Insertが
            // 重い" leaves nothing in the log to diagnose from.
            const std::uint64_t perfStart = mc::perf::nowUs();

            // The settings window is menu-only: entering a world closes it
            // (Insert in-world opens the ClickGui, as before). Done before
            // uiOpen is read so the cursor is grabbed for the world, not
            // released for a panel that is no longer there.
            if (modules::SettingsWindow::instance().isOpen()) {
                modules::SettingsWindow::instance().setOpen(false);
                log::info("menu: ワールド入場のため設定ウィンドウを閉じました");
            }
            draw::clearSnapshot();
            // The panel may have removed the raw mouse device; entering a
            // world must not inherit that (applyCursor only runs on UI
            // transitions, and this is not one).
            reconcilePanelRaw(false);

            // Refresh the game's UI metrics FIRST: the input bridge divides the
            // cursor pixels by the GUI scale.
            draw::refreshMetrics();

            // LocalPlayer is fed from the ClientInstance slot on this thread;
            // the heap scan inside player is only the fallback (see player.hpp).
            player::observeClientInstancePlayer();
            // "Open" = ClickGui OR the Items window (they are separate windows and
            // either one needs the mouse). It is read here so the input bridges can
            // be told BEFORE this frame's input snapshot: while a window is open
            // the mouse hook owns the left button (and swallows the click), and the
            // game's own grab is suppressed.
            bool uiOpen = anyUiOpen();

            // MODAL: the windows belong to the GAME, so when the game loses the
            // foreground (the player alt-tabs, clicks another app, opens the
            // launcher, ...) they close themselves. Otherwise every input bridge
            // would keep running -- keyboard swallowed, cursor released, game-side
            // suppression active -- for a window nobody is looking at.
            // GRACE PERIOD: closing on the FIRST unfocused frame made screenshots
            // impossible -- Win+Shift+S (and friends) steal the foreground with
            // their overlay, so the UI vanished before the shot. The close now
            // needs the foreground to stay away for kFocusLossGraceMs; coming
            // back inside the window cancels it. While unfocused the keyboard /
            // mouse hooks already pass everything through (they check the
            // foreground themselves), so keeping the panel up briefly is safe.
            static std::uint64_t s_focusLostSince = 0;
            constexpr std::uint64_t kFocusLossGraceMs = 10000;
            const bool gameForeground = mc::window::isGameForeground();
            if (!uiOpen || gameForeground) s_focusLostSince = 0;
            if (uiOpen && !gameForeground && s_focusLostSince == 0) {
                s_focusLostSince = GetTickCount64();
            }
            if (uiOpen && !gameForeground && s_focusLostSince != 0 &&
                GetTickCount64() - s_focusLostSince >= kFocusLossGraceMs) {
                s_focusLostSince = 0;
                auto* gui = modules::ClickGui::instance();
                auto* list = modules::ItemList::instance();
                auto* entities = modules::EntityList::instance();
                auto* nbtkeys = modules::NbtKeys::instance();
                auto* block = modules::BlockNbtKeys::instance();
                auto* entity = modules::EntityNbtKeys::instance();
                auto* editor = modules::HudEditor::instance();
                const bool guiWasOpen = gui && gui->isOpen();
                const bool listWasOpen = list && list->isOpen();
                const bool entitiesWasOpen = entities && entities->isOpen();
                const bool nbtkeysWasOpen = nbtkeys && nbtkeys->isOpen();
                const bool blockWasOpen = block && block->isOpen();
                const bool entityWasOpen = entity && entity->isOpen();
                const bool editorWasOpen = editor && editor->isOpen();
                if (guiWasOpen) gui->setEnabled(false);
                if (listWasOpen) list->requestClose();
                if (entitiesWasOpen) entities->requestClose();
                if (nbtkeysWasOpen) nbtkeys->requestClose();
                if (blockWasOpen) block->requestClose();
                if (entityWasOpen) entity->requestClose();
                if (editorWasOpen) editor->setEnabled(false);
                log::info("ui: ゲームが前面でなくなったため UI を閉じます "
                          "(ClickGui={}, Items={}, Entities={}, NbtKeys={}, "
                          "HudEditor={})",
                          guiWasOpen, listWasOpen, entitiesWasOpen,
                          nbtkeysWasOpen, editorWasOpen);
                uiOpen = anyUiOpen();
            }

            // Sample the game-screen state BEFORE draining keys: with
            // none of our windows open, a free OS cursor means the
            // pause / inventory screen is up. With one of ours open
            // the cursor is free because WE released it, so the flag
            // clears instead (closing ours must stay possible).
            g_gameScreen.store(!uiOpen && gameScreenNow(),
                               std::memory_order_relaxed);

            gameinput::useHookInput(uiOpen);
            gameinput::pollGameSource();
            gameinput::beginFrame();
            draw::beginFrame();
            g_sceneScreenContext.store(screenContext, std::memory_order_relaxed);

            drainKeyEvents();
            drainCharEvents();

            // The wheel / right / left button are only needed while one of our UIs
            // is open; the mouse hook is installed on demand from the worker thread.
            inputhook::setMouseCapture(uiOpen);
            // The window subclass is what actually keeps the click and the wheel
            // away from the world (no hook and no raw-device switch managed that).
            inputhook::setUiWindowOwned(uiOpen);
            // GAME-SIDE suppression: attacks, the arm swing and the hotbar wheel are
            // driven by the game's own input path, so the only reliable switch is to
            // disable the functions themselves while our UI owns the mouse.
            suppress::setActive(uiOpen);

            // Cursor grab/release follows the UI state. Without this the game
            // keeps the mouse captured for camera look, so a panel is unusable:
            // "the cursor is not visible and the view turns slowly".
            if (instance::clientInstance()) {
                if (uiOpen != g_guiOpenLast.load(std::memory_order_relaxed)) {
                    g_guiOpenLast.store(uiOpen, std::memory_order_relaxed);
                    applyCursor(uiOpen);
                }
            }

            auto& mgr = modules::ModuleMgr::get();
            mgr.renderPre();

            const std::uint64_t preDone = mc::perf::nowUs();
            if (g_originalRender) g_originalRender(self, screenContext, frameObject);
            const std::uint64_t renderDone = mc::perf::nowUs();

            mgr.renderPost();
            // Liquid GUI: apply panel toggles/actions on this (game)
            // thread and feed the Present-side panel input/open
            // state. No-op until Liquid is selected in Insert UI.
            liquidhost::frame();
            // No dedicated game-tick hook is pinned for this build. The scene
            // render is a stable 60 Hz game-thread callback, so it also drives
            // onTick; the distinction only matters for timer work, which is out
            // of scope.
            mgr.tick();
            commands::drainSpawn();

            {
                const std::uint64_t postDone = mc::perf::nowUs();
                const std::uint64_t ownUs =
                    (preDone - perfStart) + (postDone - renderDone);
                if (ownUs > 30000) {
                    static std::uint64_t s_lastSlowMs = 0;
                    const std::uint64_t nowMs = GetTickCount64();
                    if (nowMs - s_lastSlowMs >= 1000) {
                        s_lastSlowMs = nowMs;
                        log::info(
                            "scene: 自前処理 {:.1f}ms (pre {:.1f} / post "
                            "{:.1f}, game render {:.1f}ms, uiOpen={})",
                            static_cast<double>(ownUs) / 1000.0,
                            static_cast<double>(preDone - perfStart) / 1000.0,
                            static_cast<double>(postDone - renderDone) /
                                1000.0,
                            static_cast<double>(renderDone - preDone) /
                                1000.0,
                            uiOpen);
                    }
                }
            }
            if (perfOn) {
                const std::uint64_t postDone = mc::perf::nowUs();
                // "own" = everything this client does around the game's render.
                mc::perf::ownTime((preDone - perfStart) + (postDone - renderDone));
                auto* gui = modules::ClickGui::instance();
                auto* list = modules::ItemList::instance();
                const bool guiOpen = gui && gui->isOpen();
                const bool listOpen = list && list->isOpen();
                mc::perf::tick(!guiOpen && !listOpen ? "none" : (guiOpen ? "clickgui" : "items"));
            }

            // `.bind` toggles are requested by the worker (the thread that polls
            // the keyboard) but applied HERE, where module state is read.
            hotkeys::applyPendingBinds();

            // Stamp the scene tick at frame COMPLETION as well as at the
            // start. The first-open fetch of the list windows runs inside
            // renderPost and blocks this frame for seconds; with only the
            // start stamp, the UIScene pass right after it saw a last-scene
            // tick older than kInWorldGraceMs, ran menuFrame, and closed
            // the window the fetch had just filled. The world was never
            // left -- the frame was just long.
            g_lastSceneMs.store(GetTickCount64(), std::memory_order_relaxed);
            g_inGame.store(false, std::memory_order_relaxed);
        }

        void detourUiContextCtor(void* self, void* clientInstance, void* screenContext,
                                 void* currentScene) {
            if (g_originalCtor) g_originalCtor(self, clientInstance, screenContext, currentScene);

            const auto n = ++g_ctorCalls;
            g_context.store(self, std::memory_order_relaxed);

            if (n <= 2) {
                void** vt = nullptr;
                void* fontCandidate = nullptr;
                std::uint8_t* ctxBytes = static_cast<std::uint8_t*>(self);
                mem::safeRead(self, &vt, sizeof(vt));
                mem::safeRead(ctxBytes + 0x100, &fontCandidate, sizeof(fontCandidate));
                log::info("renderbridge: UI context ctor #{} self={:p} client={:p} screen={:p} "
                          "scene={:p} vt={:p} ctx+0x100={:p} inGame={}",
                          n, self, clientInstance, screenContext, currentScene,
                          static_cast<void*>(vt), fontCandidate, g_inGame.load());
            }

            // The context constructor is only used to observe the context; the
            // actual drawing happens in flushText (see detourFlushText). It is
            // also the earliest point at which a real Font* can be captured, which
            // removes the old dependency on the game queueing text in the same
            // frame.
            draw::backend::observeContext(self);

            // Publish the ClientInstance in the ONE module that owns it. The ctor
            // argument is authoritative; ctx+0x08 is the fallback the static
            // analysis pinned. observe() revalidates even when the pointer is
            // unchanged, so an address reuse cannot keep a stale trust level.
            //
            // Everything downstream is keyed on the GENERATION, not the pointer:
            // a world switch (or an invalidation after a failed validation) drops
            // the LocalPlayer/GuiData/SceneStack caches and forgets the cursor
            // state, so the next frame re-applies release if a UI is open.
            if (clientInstance) {
                bool had = false;
                {
                    std::scoped_lock lock(g_cursorMutex);
                    had = g_cursor.uiOwns;
                }
                // The old cursorContext gate (P1-8): only a context that belongs
                // to the running world may publish/replace the data instance. A
                // menu/title-screen context is marked worldContext=false and is
                // ignored while a different instance is published.
                const bool worldContext =
                    g_inGame.load(std::memory_order_relaxed) ||
                    screenContext == g_sceneScreenContext.load(
                                         std::memory_order_relaxed);
                if (!instance::observe(clientInstance, worldContext)) {
                    (void)instance::observeContext(self, worldContext);
                }
                const instance::Snapshot snap = instance::snapshot();

                static bool          s_haveGeneration = false;
                static std::uint64_t s_lastGeneration = 0;
                const bool first = !s_haveGeneration;
                const bool changed = !first && snap.generation != s_lastGeneration;
                if (first || changed) {
                    s_haveGeneration = true;
                    s_lastGeneration = snap.generation;
                    if (first && !snap.ci) {
                        // Nothing published yet: nothing to forget.
                    } else {
                        {
                            std::scoped_lock lock(g_cursorMutex);
                            g_cursor.closed();
                        }
                        g_guiOpenLast.store(false, std::memory_order_relaxed);
                        player::reset();
                        chat::invalidate();
                        edu::resetSceneStack();
                        if (snap.ci) {
                            log::info("cursor: ClientInstance={:p} を採用しました "
                                      "(信頼={}, 世代={}, LocalPlayer slot={})",
                                      snap.ci, instance::trustName(snap.trust),
                                      snap.generation, game::P().ciSlotLocalPlayer);
                            if (had) {
                                log::info("cursor: ワールド切替のためカーソル状態を"
                                          "再適用します");
                            }
                            if (snap.trust == instance::Trust::full && snap.inWorld) {
                                (void)edu::observeSceneStack(snap.ci, snap.generation);
                            }
                        } else {
                            log::warn("cursor: ClientInstance を無効化しました "
                                      "(世代={})。player/GuiData キャッシュを破棄し、"
                                      "grab/release は行いません", snap.generation);
                        }
                    }
                }
            }
            const bool ours = g_inGame.load(std::memory_order_relaxed) ||
                              screenContext == g_sceneScreenContext.load(
                                                   std::memory_order_relaxed);
            if (!ours) return;

            // fillmode=2: the rectangles are painted HERE, at the start of the UI
            // pass, instead of inside flushText. This is a diagnostic path: the
            // in-game test of 2026-12-10 showed the game dying during the first
            // fill executed from flushText, so the two halves of the queue can be
            // separated to find out which call is responsible.
            const auto& flags = mc::flags::get();
            if (flags.fill && flags.fillMode == 2) {
                if (draw::flushFills(self)) {
                    log::info("draw: fillmode=2 で UI パス先頭に矩形を描きました");
                }
            }
        }

        // Flush our commands at the START of the game's own flushText: the UI
        // pass is fully set up and the context is alive. The game then renders
        // its text and ours in the same batch.
        void dumpTextQueue(void* self);

        void detourFlushText(void* self, float deltaTime, std::uint64_t optional) {
            void* screen = nullptr;
            mem::safeRead(static_cast<std::uint8_t*>(self) + 0x10, &screen, sizeof(screen));

            // Menu pass: any flushText while a UIScene render is on the
            // stack and menuFrame ran recently. The nested menu screens
            // have their own screen contexts, so the outer-context check
            // below alone flushed the panel before those screens drew
            // their buttons over it.
            const std::uint64_t menuMs =
                g_menuFrameMs.load(std::memory_order_relaxed);
            const bool menuFlush =
                g_uiSceneDepth.load(std::memory_order_relaxed) > 0 &&
                !inWorldNow() && menuMs != 0 &&
                GetTickCount64() - menuMs < 1000;
            const bool ours = menuFlush ||
                              g_inGame.load(std::memory_order_relaxed) ||
                              (screen != nullptr &&
                               (screen == g_sceneScreenContext.load(
                                              std::memory_order_relaxed) ||
                                screen == g_uiSceneScreenContext.load(
                                              std::memory_order_relaxed)));
            const std::uint64_t flushStart =
                ours ? mc::perf::nowUs() : 0;
            // Education's direct Play button is queued HERE, immediately before
            // the game consumes the text queue, so it is drawn above the screen
            // the game just rendered. It is a no-op on every other build.
            // On the menu the settings panel/button are re-queued after it,
            // draw-only, at EVERY flushText of the pass: the last flush
            // paints them above every game screen/button of the pass.
            // clearQueue drops the input pass's commands (and any stale
            // button from before the panel opened) so nothing older can
            // paint over the panel.
            if (menuFlush) {
                g_menuPassFlushes.fetch_add(1, std::memory_order_relaxed);
                const int depth =
                    g_uiSceneDepth.load(std::memory_order_relaxed);
                int seen = g_menuPassMaxDepth.load(std::memory_order_relaxed);
                while (depth > seen &&
                       !g_menuPassMaxDepth.compare_exchange_weak(
                           seen, depth, std::memory_order_relaxed)) {
                }
                draw::clearQueue();
                edu::draw();
                menuDrawOnly();
            } else if (ours) {
                edu::draw();
            }
            const bool flushed = ours && draw::flush(self);
            if (flushStart != 0) {
                const std::uint64_t flushUs =
                    mc::perf::nowUs() - flushStart;
                mc::perf::flushTime(flushUs);
                if (flushUs > 30000) {
                    static std::uint64_t s_lastSlowFlushMs = 0;
                    const std::uint64_t nowMs = GetTickCount64();
                    if (nowMs - s_lastSlowFlushMs >= 1000) {
                        s_lastSlowFlushMs = nowMs;
                        log::info("flushText: 自前flush {:.1f}ms "
                                  "commands={}",
                                  static_cast<double>(flushUs) / 1000.0,
                                  draw::lastCommandCount());
                    }
                }
            }
            if (flushed) {
                ++g_flushes;
                const auto n = g_flushes.load();
                if (n == 1) {
                    log::info("renderbridge: ゲーム UI レンダラへ初回描画に成功しました "
                              "(commands={})", draw::lastCommandCount());
                }
                if (n <= 3) dumpTextQueue(self);
            }
            if (g_originalFlushText) g_originalFlushText(self, deltaTime, optional);
        }

        void dumpTextQueue(void* self) {
            void* begin = nullptr;
            void* end = nullptr;
            mem::safeRead(static_cast<std::uint8_t*>(self) + 0x80, &begin, sizeof(begin));
            mem::safeRead(static_cast<std::uint8_t*>(self) + 0x88, &end, sizeof(end));
            if (!begin || !end || end < begin) {
                log::warn("flushText: text vector unreadable (begin={:p} end={:p})", begin, end);
                return;
            }
            const auto bytes = static_cast<std::size_t>(
                static_cast<std::uint8_t*>(end) - static_cast<std::uint8_t*>(begin));
            const auto& p = game::P();
            const std::size_t stride = p.textItemStride;
            log::info("flushText: {} bytes / {} items queued (stride 0x{:X}, build {})",
                      bytes, stride ? bytes / stride : 0, stride, p.id);
            if (!stride) return;
            const std::size_t n = std::min<std::size_t>(bytes / stride, 12);
            for (std::size_t i = 0; i < n; ++i) {
                std::uint8_t item[0x68]{};
                if (!mem::safeRead(static_cast<std::uint8_t*>(begin) + i * stride, item,
                                   std::min<std::size_t>(stride, sizeof(item)))) {
                    break;
                }
                float rect[4]{};
                std::memcpy(rect, item + 0x08, sizeof(rect));
                float rgba[4]{};
                std::memcpy(rgba, item + p.textItemColor, sizeof(rgba));
                std::uint64_t font = 0, s0 = 0, s1 = 0, size = 0, cap = 0, tm = 0;
                std::memcpy(&font, item + 0x00, 8);
                std::memcpy(&s0, item + 0x18, 8);
                std::memcpy(&s1, item + 0x20, 8);
                std::memcpy(&size, item + 0x28, 8);
                std::memcpy(&cap, item + 0x30, 8);
                std::memcpy(&tm, item + p.textItemMeasure, 8);
                const int variant = p.textItemVariant > 0
                                        ? static_cast<int>(item[p.textItemVariant])
                                        : 0;
                std::string shown;
                if (variant == 1) {
                    // string_view: {data, size}. Safe-read the characters.
                    const auto* data = reinterpret_cast<const char*>(
                        static_cast<std::uintptr_t>(s0));
                    const std::size_t len = static_cast<std::size_t>(s1);
                    if (data && len <= 96 && mem::isReadable(data, len)) {
                        shown.assign(data, len);
                    }
                } else {
                    std::string inl(item + 0x18, item + 0x28);
                    shown = inl.c_str();
                }
                log::info("  text[{}] font={:#x} rect=({:.1f},{:.1f},{:.1f},{:.1f}) "
                          "variant={} data={:#x} len={} size={} color=({:.2f},{:.2f},"
                          "{:.2f},{:.2f}) align={} tm={:#x} flags={:#x} str='{}'",
                          i, font, rect[0], rect[1], rect[2], rect[3], variant, s0, s1,
                          size, rgba[0], rgba[1], rgba[2], rgba[3],
                          *reinterpret_cast<int*>(item + p.textItemAlignment), tm,
                          *reinterpret_cast<std::uint16_t*>(item + p.textItemFlags),
                          shown);
            }
        }

        // ---------------------------------------------------- input source
        bool installInputSource() {
            // The game's own .data input globals (keys / cursor / left button).
            // No GetAsyncKeyState / GetCursorPos, no WH_*_LL hook.
            return gameinput::initializeGameSource();
        }

    } // namespace

    bool initialize() {
        if (g_active.load()) return true;

        edu::initialize();
        void* renderTarget = sig::address("InGamePlayScreen::render");
        // Every build's signature table carries UIScene::render (70/71 share
        // one, Preview and Education have their own): it drives the main-menu
        // settings button everywhere, plus the Education Play button there.
        void* uiSceneTarget = sig::address("UIScene::render");
        if (!renderTarget && !uiSceneTarget) {
            log::warn("renderbridge: 描画対象が未解決のため描画を無効化します");
            return false;
        }
        if (!renderTarget) {
            log::warn("renderbridge: InGamePlayScreen::render が未解決です "
                      "(メニュー描画のみ続行します)");
        }
        if (!uiSceneTarget) {
            log::warn("renderbridge: UIScene::render が未解決です "
                      "(メニューの設定ボタンは無効です)");
        }
        void* ctorTarget = sig::address("MinecraftUIRenderContext::ctor");
        if (!ctorTarget) {
            log::warn("renderbridge: MinecraftUIRenderContext::ctor が未解決のため描画を無効化します");
            return false;
        }
        void* flushTarget = sig::address("MinecraftUIRenderContext::flushText");
        if (!flushTarget) {
            log::warn("renderbridge: MinecraftUIRenderContext::flushText が未解決のため描画を無効化します");
            return false;
        }

        if (!hook::initialize()) return false;

        if (renderTarget) {
            g_renderHook = hook::HookRegistry::get().add(
                "InGamePlayScreen::render", renderTarget,
                reinterpret_cast<void*>(&detourSceneRender));
            if (!g_renderHook) {
                removeOwnHooks();
                return false;
            }
            g_originalRender = g_renderHook->original<RenderSceneFn>();
            g_renderHook->setMaySkipOriginal(false);
        }

        // UIScene::render runs on the start/title screen too (menu button).
        if (uiSceneTarget) {
            g_eduUiSceneHook = hook::HookRegistry::get().add(
                "UIScene::render", uiSceneTarget,
                reinterpret_cast<void*>(&detourUiSceneRender));
            if (!g_eduUiSceneHook) {
                removeOwnHooks();
                return false;
            }
            g_originalUiScene = g_eduUiSceneHook->original<RenderSceneFn>();
            g_eduUiSceneHook->setMaySkipOriginal(false);
        }

        g_ctorHook = hook::HookRegistry::get().add(
            "MinecraftUIRenderContext::ctor", ctorTarget,
            reinterpret_cast<void*>(&detourUiContextCtor));
        if (!g_ctorHook) {
            removeOwnHooks();
            return false;
        }
        g_originalCtor = g_ctorHook->original<UiContextCtorFn>();

        g_flushHook = hook::HookRegistry::get().add(
            "MinecraftUIRenderContext::flushText", flushTarget,
            reinterpret_cast<void*>(&detourFlushText));
        if (!g_flushHook) {
            removeOwnHooks();
            return false;
        }
        g_originalFlushText = g_flushHook->original<FlushTextFn>();
        g_flushHook->setMaySkipOriginal(false);

        // One MinHook thread freeze for all render hooks instead of one
        // per hook (~50 ms each at inject time).
        hook::FuncHook* toEnable[] = {g_ctorHook, g_flushHook, g_renderHook,
                                      g_eduUiSceneHook};
        bool enabled = hook::FuncHook::setEnabledBatch(toEnable, true);
        if (!enabled) {
            // Batch refused: try individually before giving up, so a single
            // bad hook is reported the same way it was before batching.
            enabled = g_ctorHook->enable() && g_flushHook->enable();
            if (g_renderHook) enabled = enabled && g_renderHook->enable();
            if (g_eduUiSceneHook) {
                enabled = enabled && g_eduUiSceneHook->enable();
            }
        }
        if (!enabled) {
            removeOwnHooks();
            return false;
        }

        installInputSource();
        // UI表示中の Raw Input（マウスボタン/移動量）を落とす。LLフックでは
        // 止められない経路で、これが「殴っちゃう」の原因だった。
        (void)installRawInputSuppression();
        // Menu click-through: GameInput polling bypasses every message
        // filter, so drop panel-inside events at the two common sinks.
        (void)installMenuMouseSinkHooks();
        // ゲーム側の攻撃/スイング/ホットバーホイールを止めるフック（設置時は無効。
        // UI表示中だけ setActive(true) で有効になる）。
        (void)suppress::install();

        g_active.store(true);
        log::info("renderbridge: 描画フック有効 (scene={:p} ctx.ctor={:p} flushText={:p} input={})",
                  renderTarget, ctorTarget, flushTarget, gameinput::sourceName());
        log::info("renderbridge: 描画フラグ {}", mc::flags::describe());
        return true;
    }

    void shutdown() {
        if (!g_active.exchange(false)) return;
        // Drop the settings window's module pointers before modules are
        // destroyed (client.cpp shuts modules down right after this).
        modules::SettingsWindow::instance().setOpen(false);
        // Give the mouse back before the hooks go: a released cursor that stays
        // released makes the game unplayable. applyCursor(false) goes through the
        // grab trampoline, so the suppression must still be installed here.
        g_grabSuppress.store(false, std::memory_order_relaxed);
        // Never leave the game without its mouse device, whatever happened.
        (void)setRawMouseEnabled(true);
        // The subclass must be gone before the module is freed: it is a callback
        // into this DLL.
        inputhook::setUiWindowOwned(false);
        // Game-side suppression hooks are our code too.
        suppress::setActive(false);
        suppress::remove();
        // Give the mouse back before the hooks go: a released cursor that stays
        // released makes the game unplayable. This happens whenever a UI owned
        // the cursor, EVEN IF the release call failed -- the old flag said "not
        // released" in that case and shutdown skipped the grab entirely (P1-7).
        bool ownsCursor = false;
        {
            std::scoped_lock lock(g_cursorMutex);
            ownsCursor = g_cursor.grabOnShutdown();
        }
        if (ownsCursor) {
            if (instance::clientInstance()) {
                applyCursor(false);
            } else {
                {
                    std::scoped_lock lock(g_cursorMutex);
                    g_cursor.closed();
                }
                log::warn("cursor: ClientInstance がないため grab 復帰を呼べません "
                          "(UI がカーソルを所有したまま終了します)");
            }
        }
        // Remove the grab hook BEFORE anything else: it must never outlive us.
        if (g_grabHook) {
            g_grabHook->remove();
            g_grabHook = nullptr;
        }
        if (g_rawHook) {
            g_rawHook->remove();
            g_rawHook = nullptr;
            g_rawOriginal = nullptr;
        }
        if (g_uiButtonHook) {
            g_uiButtonHook->remove();
            g_uiButtonHook = nullptr;
            g_uiButtonOriginal = nullptr;
        }
        if (g_inputFeedHook) {
            g_inputFeedHook->remove();
            g_inputFeedHook = nullptr;
            g_inputFeedOriginal = nullptr;
        }
        if (g_inputFeedAHook) {
            g_inputFeedAHook->remove();
            g_inputFeedAHook = nullptr;
            g_inputFeedAOriginal = nullptr;
        }
        if (g_flushHook) g_flushHook->remove();
        if (g_eduUiSceneHook) g_eduUiSceneHook->remove();
        if (g_renderHook) g_renderHook->remove();
        if (g_ctorHook) g_ctorHook->remove();
        g_renderHook = nullptr;
        g_eduUiSceneHook = nullptr;
        g_ctorHook = nullptr;
        g_flushHook = nullptr;
        g_originalRender = nullptr;
        g_originalUiScene = nullptr;
        g_originalCtor = nullptr;
        g_originalFlushText = nullptr;
        g_context.store(nullptr);
        edu::shutdown();
        instance::reset();
        draw::shutdown();
        log::info("renderbridge: フック解除 (frames={} flushes={})",
                  g_frames.load(), g_flushes.load());
    }

    bool active() { return g_active.load(); }
    std::uint64_t frameCount() { return g_frames.load(); }
    std::uint64_t flushCount() { return g_flushes.load(); }
    void* currentContext() { return g_context.load(); }
    bool inGameRenderActive() { return g_inGame.load(); }
    bool inWorld() { return inWorldNow(); }

    bool cursorReleased() {
        // On the menu the OS cursor is naturally visible; reporting "not
        // released" would make the ClickGui draw its fallback crosshair over
        // the real cursor there.
        if (!inWorldNow()) return true;
        std::scoped_lock lock(g_cursorMutex);
        return g_cursor.systemCursorVisible();
    }

    std::string status() {
        return std::format("render={} frames={} flushes={} input={}",
                           g_active.load() ? "on" : "off", g_frames.load(),
                           g_flushes.load(), gameinput::sourceName());
    }

} // namespace mc::renderbridge
