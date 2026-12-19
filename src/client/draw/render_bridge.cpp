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
#include "../modules/entitylist_module.hpp"
#include "../modules/itemlist_module.hpp"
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
        // The GetRawInputData detour is kept as a second line of defence (it also
        // blanks the raw deltas while a window is open). It was NOT observed to
        // run in the live test, so the device switch above is the one that must
        // work; this one costs nothing when it does not fire.
        using GetRawInputDataFn = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
        hook::FuncHook*      g_rawHook{nullptr};
        GetRawInputDataFn    g_rawOriginal{nullptr};
        std::atomic<std::uint64_t> g_rawSuppressedCount{0};
        int                  g_rawLogs{0};

        // Removes the hooks THIS file owns. Never HookRegistry::removeAll():
        // suppress.cpp registers in the same registry, and a failed render-bridge
        // init must not disarm another subsystem.
        void removeOwnHooks() {
            for (hook::FuncHook** h : {&g_renderHook, &g_eduUiSceneHook, &g_ctorHook,
                                       &g_flushHook, &g_grabHook, &g_rawHook}) {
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

        [[nodiscard]] bool anyUiOpen() {
            auto* gui = modules::ClickGui::instance();
            if (gui && gui->isOpen()) return true;
            auto* list = modules::ItemList::instance();
            if (list && list->isOpen()) return true;
            auto* entities = modules::EntityList::instance();
            return entities && entities->isOpen();
        }

        // Key priority, highest first:
        //   1. the ClickGui's keybind CAPTURE (so Insert can be re-assigned while
        //      a keybind capture is listening; it is a normal key then),
        //   2. the Items UI (search box editing, scrolling, Esc),
        //   3. the module keybinds (Insert = ClickGui toggle by default).
        //
        // There is deliberately NO key that opens an old "item panel": F4 was
        // removed. `.items` / `.item` and the ClickGui row are the only item
        // entry points, and they open the separate Items window -- which is why
        // Insert closing/opening the ClickGui cannot be shadowed here.
        void drainKeyEvents() {
            int vk = 0;
            bool down = false;
            while (gameinput::popKey(vk, down)) {
                if (!down) continue;  // only act on the transition to down

                bool consumed = false;
                if (auto* gui = modules::ClickGui::instance();
                    gui && gui->isOpen() && gui->handleKey(vk)) {
                    consumed = true;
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
                if (!consumed) modules::ModuleMgr::get().keyPressed(vk);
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
                if (auto* list = modules::ItemList::instance(); list && list->enabled()) {
                    (void)list->handleChar(cp);
                }
                if (auto* entities = modules::EntityList::instance();
                    entities && entities->enabled()) {
                    (void)entities->handleChar(cp);
                }
            }
        }

        // ---------------------------------------------------- detours
        // Education only: UIScene::render also runs on the start/title screen,
        // where InGamePlayScreen::render does not. The direct Play button is
        // driven from this pass. The same detour is harmless in-world: the
        // button hides itself as soon as a world frame has been seen.
        void detourUiSceneRender(void* self, void* screenContext, void* frameObject) {
            static thread_local int s_depth = 0;
            ++s_depth;
            const bool outer = (s_depth == 1);
            if (outer) {
                g_sceneScreenContext.store(screenContext, std::memory_order_relaxed);
                mc::edu::beginUiFrame(screenContext);
            }
            if (g_originalUiScene) g_originalUiScene(self, screenContext, frameObject);
            if (outer) {
                mc::edu::endUiFrame();
            }
            --s_depth;
        }

        void detourSceneRender(void* self, void* screenContext, void* frameObject) {
            ++g_frames;
            g_inGame.store(true, std::memory_order_relaxed);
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
            const std::uint64_t perfStart = perfOn ? mc::perf::nowUs() : 0;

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
            if (uiOpen && gameForeground) s_focusLostSince = 0;
            if (uiOpen && !gameForeground && s_focusLostSince == 0) {
                s_focusLostSince = GetTickCount64();
            }
            if (uiOpen && !gameForeground && s_focusLostSince != 0 &&
                GetTickCount64() - s_focusLostSince >= kFocusLossGraceMs) {
                s_focusLostSince = 0;
                auto* gui = modules::ClickGui::instance();
                auto* list = modules::ItemList::instance();
                auto* entities = modules::EntityList::instance();
                const bool guiWasOpen = gui && gui->isOpen();
                const bool listWasOpen = list && list->isOpen();
                const bool entitiesWasOpen = entities && entities->isOpen();
                if (guiWasOpen) gui->setEnabled(false);
                if (listWasOpen) list->requestClose();
                if (entitiesWasOpen) entities->requestClose();
                log::info("ui: ゲームが前面でなくなったため UI を閉じます "
                          "(ClickGui={}, Items={})", guiWasOpen, listWasOpen);
                uiOpen = anyUiOpen();
            }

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

            const std::uint64_t preDone = perfOn ? mc::perf::nowUs() : 0;
            if (g_originalRender) g_originalRender(self, screenContext, frameObject);
            const std::uint64_t renderDone = perfOn ? mc::perf::nowUs() : 0;

            mgr.renderPost();
            // No dedicated game-tick hook is pinned for this build. The scene
            // render is a stable 60 Hz game-thread callback, so it also drives
            // onTick; the distinction only matters for timer work, which is out
            // of scope.
            mgr.tick();
            commands::drainSpawn();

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

            const bool ours = g_inGame.load(std::memory_order_relaxed) ||
                              (screen != nullptr &&
                               screen == g_sceneScreenContext.load(std::memory_order_relaxed));
            const std::uint64_t flushStart =
                (ours && mc::perf::enabled()) ? mc::perf::nowUs() : 0;
            // Education's direct Play button is queued HERE, immediately before
            // the game consumes the text queue, so it is drawn above the screen
            // the game just rendered. It is a no-op on every other build.
            if (ours) edu::draw();
            const bool flushed = ours && draw::flush(self);
            if (flushStart != 0) mc::perf::flushTime(mc::perf::nowUs() - flushStart);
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
        void* uiSceneTarget = edu::detected() ? sig::address("UIScene::render") : nullptr;
        if (!renderTarget && !uiSceneTarget) {
            log::warn("renderbridge: 描画対象が未解決のため描画を無効化します");
            return false;
        }
        if (!renderTarget) {
            log::warn("renderbridge: InGamePlayScreen::render が未解決です "
                      "(Education のタイトル描画のみ続行します)");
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

        // Education-only: UIScene::render runs on the start/title screen too.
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
    bool cursorReleased() {
        std::scoped_lock lock(g_cursorMutex);
        return g_cursor.systemCursorVisible();
    }

    std::string status() {
        return std::format("render={} frames={} flushes={} input={}",
                           g_active.load() ? "on" : "off", g_frames.load(),
                           g_flushes.load(), gameinput::sourceName());
    }

} // namespace mc::renderbridge
