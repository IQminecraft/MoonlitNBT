//
// Moonlit NBT Client - client lifecycle
//
#include "client.hpp"

#include "../core/funchook.hpp"
#include "../core/hooks.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "../core/perf.hpp"
#include "chatinput.hpp"
#include "commands.hpp"
#include "modules/module.hpp"
#include "diagout.hpp"
#include "draw/render_bridge.hpp"
#include "eject.hpp"
#include "flags.hpp"
#include "gamechat.hpp"
#include "hotkeys.hpp"
#include "inputhook.hpp"
#include "game.hpp"
#include "modules/bootstrap.hpp"
#include "modules/codebuilder_module.hpp"
#include "overlay.hpp"
#include "player.hpp"
#include "sig.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <exception>
#include <format>
#include <string>
#include <thread>
#include <vector>

namespace mc::client {
    // Local helper: splits a report into lines for logging.
    [[nodiscard]] std::vector<std::string> splitLines(const std::string& s);
}

namespace mc::client {

    volatile bool running = false;
    namespace {
        std::atomic<bool> g_ready{false};
        // Set once shutdown() has done its work, so a partial initialization can
        // still tear down the overlay/log exactly once (P1-6).
        std::atomic<bool> g_shutdownDone{false};
        HMODULE           g_self{};
        std::thread       g_worker;

        // ------------------------------------------------------- chat hook
        //
        // The command must be intercepted BEFORE the message reaches the
        // server. Bedrock routes locally-typed chat through a `TextPacket`
        // whose message starts with our prefix.
        //
        // The packet-sender virtual is not yet pinned for this build, so the
        // hook is deliberately NOT installed. Installing a detour on a guessed
        // address would crash the game; the address must be confirmed first
        // (see offline analysis notes section 4).
        [[maybe_unused]] void detourSendPacketPlaceholder() {}

    } // namespace

    bool ready() noexcept { return g_ready.load(); }

    bool initialize(HMODULE self) {
        g_self = self;

        log::init(L"MoonlitNBT.log");
        log::info("==================================================");
        log::info("Moonlit NBT Client - 起動");
        log::info("==================================================");

        // ---- eject wiring BEFORE anything can fail.
        //
        // A failed profile validation must still leave the DLL unloadable: the
        // old code wired this at the END, so a validation failure left
        // g_ready=false, client::shutdown() a no-op and no self module / thread
        // accounting -- MoonlitEject then waited 20 s and leaked the module.
        // Only WorkerMain exists at this point, hence thread count 1.
        detail::setSelfModule(self);
        detail::setPreUnload([] {
            renderbridge::shutdown();
            modules::shutdown();
        });
        detail::setDisableHooks([] { hook::disableAll(); });
        detail::setThreadCount(1);

        // ---- resolve memory layout
        if (!mem::mainModule().valid()) {
            log::error("ゲームモジュールが見つかりません。中止します。");
            return false;
        }

        // ---- report what we can see
        log::info("--- モジュール情報 ---\n{}", game::report());

        // ---- validate the NBT foundation
        const auto& resolved = game::initialize();

        log::info("--- NBT 基盤 ---");
        for (const auto& line : splitLines(resolved.summary)) log::info("  {}", line);

        if (!resolved.ok) {
            log::error("NBT 基盤の検証に失敗しました。このビルドには未対応です。");
            for (const auto& f : resolved.failures) log::error("  {}", f);
            log::error("DLL は読み込まれていますが、フックは設置しません "
                       "(推測アドレスへの detour はプロセスを落とすため)。");
            // The old code logged this and then went on to install every hook:
            // signature hooks, the render bridge and the chat detours. On a build
            // whose addresses did not validate, that is exactly the detour on a
            // guessed address that kills the game. Nothing here is safe to arm.
            //
            // One visible line, then stop: the overlay needs no game address.
            ui::init();
            ui::fail("Moonlit NBT: このビルドには未対応です (ログ参照)");
            // Stay parked instead of returning control to WorkerMain: the
            // WorkerMain loop is what signals the eject wait, and this DLL must
            // remain unloadable from this state (eject wiring is already up).
            running = true;
            return false;
        }

        log::info("NBT 基礎: 11 種の Tag vtable を実機で検証済み");

        // ---- authoritative (integrated-server) Player capture.
        //
        // Only builds whose ServerPlayer ctor/vtable are pinned install this
        // hook; elsewhere it logs and the client stays display-only. The hook is
        // owned by HookManager, so the eject/shutdown removeAll covers it.
        (void)player::initializeAuthoritative();

        // ---- No heap probe and no file-based command channel.
        //
        // The diagnostic probe (2.5 GB walk on inject) raced with the game
        // freeing pages and could crash the process, so it is gone. Commands
        // arrive as chat lines; hotkeys drive save/load/eject.

        // ---- output file (OUTPUT ONLY).
        //
        // Kept purely so a test can read back the same text the player sees on
        // screen. It is never read as input.
        diagout::init();

        // ---- performance counters (opt-in, `perf=1` in MoonlitFlags.txt).
        //      Enabled before any hook is installed so the first frame is counted.
        perf::setEnabled(flags::get().perf);
        log::info("perf: 計測は{}です{}", perf::enabled() ? "有効" : "無効",
                  perf::enabled() ? " (5秒ごとに1行)" : " (perf=1 で有効)");

        // ---- signature table.
        //
        // Every NEW game address is resolved from the byte-signature table in
        // src/client/sig.cpp; a dead signature logs "Signature dead: <name>"
        // and its feature stays off. This scan runs on the worker thread, so a
        // few hundred MB of .text never blocks the game.
        log::info("--- シグネチャ解決 ---");
        const bool sigOk = sig::initialize();
        log::info("{}", sig::report());
        if (!sigOk) {
            log::warn("必須シグネチャが不足しています (UI は無効になります)");
        }

        // ---- the module system and the game-renderer UI.
        //
        // The modules are constructed first; the render bridge then installs the
        // InGamePlayScreen::render hook and the UI-context constructor hook.
        modules::initialize();
        // `.bind` asks the parser whether a module exists; the parser cannot link
        // the module system itself (the tests link it without), so it is injected
        // here.
        commands::setModuleChecker([](const std::string& name) {
            // On Education the CodeBuilder module is not registered
            // and codebuilder-open is not accepted either.
            if (name == "codebuilder-open")
                return !game::isEducationVersion();
            return modules::ModuleMgr::get().find(name) != nullptr;
        });
        // `.bind` toggles arrive from the worker's key poll and are applied on the
        // render thread (render_bridge calls hotkeys::applyPendingBinds).
        hotkeys::setToggleSink([](const std::string& name) {
            if (name == "codebuilder-open") {
                if (game::isEducationVersion()) return;
                // The open shortcut only works while the CodeBuilder
                // module itself is ON; while OFF the press is dropped
                // (not queued, so turning it ON later does not open).
                auto* cb = modules::ModuleMgr::get().find("CodeBuilder");
                if (!cb || !cb->enabled()) {
                    log::info("bind: codebuilder-open はCodeBuilderが"
                              "OFFのため無効です");
                    return;
                }
                modules::requestCodeBuilderOpen();
                log::info("bind: codebuilder-open");
                return;
            }
            if (auto* m = modules::ModuleMgr::get().find(name)) {
                m->setEnabled(!m->enabled());
                log::info("bind: {} を {}", name, m->enabled() ? "有効" : "無効");
            }
        });
        if (!renderbridge::initialize()) {
            log::warn("renderbridge: ゲーム内描画を開始できませんでした "
                      "(モジュールは登録済み / ログ参照)");
        } else {
            log::info("renderbridge: {}", renderbridge::status());
        }

        // ---- client-only chat output.
        //
        // The UI-context constructor publishes the ClientInstance (instance.cpp);
        // where the profile pins ciGuiData/guiVtable, GuiData is read from that
        // shared_ptr. Retail builds whose offsets are not pinned fall back to the
        // incremental heap walk in gamechat.cpp.
        chat::init();

        // ---- hotkeys: the primary way to drive the client.
        hotkeys::init();

        // ---- chat command interception is installed INSIDE the worker thread
        //      below, not here.
        //
        // A WH_KEYBOARD_LL hook is delivered to the message queue of the thread
        // that INSTALLED it. `initialize()` runs on `WorkerMain`, whose loop only
        // sleeps and never pumps, so a hook installed here would report success
        // and then never fire -- the failure seen live: "遮断 0 件 / 観測 0 キー"
        // after typing a full command. The worker loop below both installs it and
        // pumps, which is the only combination that works.
        log::info("inputhook: キーボードフックはワーカースレッドで設置します");

        // ---- chat SEND choke point.
        //
        // `ChatScreen::sendChat` is hooked where the signature resolves; it drops
        // a client command before the packet is built. On builds where it does
        // not resolve, the keyboard hook in inputhook.cpp is the interceptor and
        // clears the text box. `status()` reports which one is actually up.
        (void)chatinput::init();
        log::info("chatinput: {}", chatinput::status());

        // ---- in-game feedback.
        //
        // The overlay is a layered topmost window, used for the injection line
        // and for every result until the chat output (GuiData) is available --
        // which on a retail build may be after the heap walk finishes. It never
        // draws into the engine, so it cannot depend on a render feature.
        ui::init();

        // ---- inject feedback: ONE line on success.
        //
        // The old banner printed the number of verified vtables and a two-line
        // key guide on every injection. That is internal state, not something a
        // player needs, so it is gone. What remains is the fact that the client
        // is loaded (chat first, overlay only when the chat is unavailable) and,
        // on failure, one line that names the failing layer and points at the
        // log. The detailed report stays in the log file.
        // Horion-style inject notification: always show the toast first.
        // The chat line is posted by the worker loop below, NOT here:
        // post() waits for an ItemStack hook on the game thread, which at
        // the title screen never fires, so posting synchronously burned
        // the full 8 s timeout (and dropped the line) before hotkeys and
        // the input hook even started -- the Education inject delay.
        ui::ok("MoonlitNBT Successfully Injected! 注入成功");

        // ---- ItemStack capture is NOT started automatically: it installs inline
        //      hooks in game code, so it only starts on request. The F8
        //      shortcut that used to toggle it was removed with the other NBT
        //      hotkeys, so capture currently has no user-facing trigger;
        //      `.nbt save` / `.nbt load` go through the LocalPlayer lookup and
        //      do not need it.

        running = true;
        g_ready.store(true);

        // ---- worker loop: hotkeys only. Runs on its own thread so a slow action
        //      (the one-time player scan takes ~7 s) can never stall the game.
        //
        // The loop MUST NOT die. An uncaught exception (a bad_alloc while
        // formatting a huge report) previously killed this thread silently, after
        // which the client stopped responding to hotkeys with no error in the
        // log. Each iteration is therefore isolated.
        //
        // It also MUST exit on eject: `unloadThread` waits on `g_workersDone`
        // before freeing the module, because unmapping while this thread is still
        // inside the DLL would jump into freed code.
        // Eject wiring (self module, pre-unload, workersDone event) was installed
        // at the top of initialize() so it survives a validation failure. The
        // second/third DLL threads start now: WorkerMain + worker loop + hook pump.
        detail::setThreadCount(3);

        // ---- dedicated input-hook pump thread.
        //
        // A WH_KEYBOARD_LL / WH_MOUSE_LL callback is delivered through the
        // message queue of the thread that INSTALLED the hook, and Windows
        // holds the input event until the callback returns -- for EVERY
        // application, not just the game. The hook used to live on the worker
        // loop below, which sleeps 60 ms between iterations and only pumps at
        // the top of each pass, so every keystroke typed in another window
        // waited up to ~60 ms for this thread to wake ("injectしてると別ウィンドウの
        // 文字入力がラグい"). This thread does nothing but pump: it blocks in
        // MsgWaitForMultipleObjectsEx and wakes the instant a hook message
        // arrives, so the callback runs immediately and other apps never wait
        // on our polling cadence. The 100 ms timeout only bounds how often it
        // re-checks the mouse-hook request and the eject flag.
        std::thread([] {
            if (inputhook::install()) {
                log::info("inputhook: {}", inputhook::status());
            } else {
                log::warn("inputhook: 設置できませんでした (チャットコマンドは無効)");
                chat::post("§c[Moonlit] キーボードフックを設置できませんでした。"
                           "チャットコマンドは使えません (ホットキーは動作します)");
            }
            while (running && !ejectRequested()) {
                // Install/uninstall the mouse hook for the ClickGui. It must live
                // on THIS thread (the one that pumps), and it is only up while
                // the GUI needs the wheel/right button -- an always-on low-level
                // mouse hook made the whole desktop's mouse lag.
                inputhook::serviceMouseHook();
                MsgWaitForMultipleObjectsEx(0, nullptr, 100, QS_ALLINPUT,
                                            MWMO_INPUTAVAILABLE);
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            inputhook::remove();
            detail::signalWorkersDone();
        }).detach();

        std::thread([self = g_self] {
            bool scannerStarted = false;
            bool injectChatPending = true;

            if (!scannerStarted) {
                scannerStarted = true;
                // The box scan is OFF by default now. It walks ~2.3 GB of heap and
                // on this build it can never succeed (chatBoxVtable = 0), so all it
                // did was load the machine every couple of seconds -- the "injected
                // and everything went heavy" report. The send detour replaces it;
                // `boxscan=1` turns it back on for diagnosis.
                if (flags::get().boxScan) chatinput::requestBoxScan({});
            }

            // Counts worker iterations so the (rare) box re-request runs on a timer
            // instead of on every 60 ms pass.
            while (running && !ejectRequested()) {
                // No message pump here: the dedicated hook thread owns it.
                try {
                    if (injectChatPending) {
                        injectChatPending = false;
                        // Short timeout: the toast already announced the
                        // inject, so this line is a bonus. In a world it
                        // lands as before; at the title screen it gives up
                        // after 500 ms instead of stalling init for 8 s.
                        const bool chatShown =
                            chat::available() &&
                            chat::post("§a[Moonlit] 注入成功 "
                                       "(§f.help§a でコマンド一覧)",
                                       500);
                        log::info("chat: 注入メッセージ {} ({})",
                                  chatShown ? "チャットへ出力"
                                            : "オーバーレイのみ",
                                  chat::status());
                    }
                    hotkeys::poll();

                    // Chat commands are INTERCEPTED by the keyboard hook and run
                    // HERE, because a save walks the heap for several seconds and
                    // would freeze the game if it ran on the hook's thread.
                    // Close any chat the hook asked to close BEFORE running commands:
                    // the hook cannot do it itself (see inputhook::serviceClose).
                    inputhook::serviceClose();
                    // Mouse-hook install/uninstall: hook pump thread's job.
                    // Advance the incremental GuiData search with a small budget:
                    // the walk is ~10 s in total, and doing it in one call here is
                    // what made every command slow right after injecting.
                    if (chat::scanPending()) (void)chat::scanStep(6000);  // was 50ms/54ms: pinned a core
                    commands::drain();


                    // Ask the SCANNER THREAD to identify the chat box, using the
                    // text being typed to tell the live box from stale copies.
                    //
                    // This must NOT be done inline. The worker loop is the thread
                    // that services WH_KEYBOARD_LL, and one walk is 2.3 GB / ~7.5 s;
                    // doing it here stopped the hook mid-line and `.nbt help` was
                    // delivered to the game as a real chat message (observed live).
                    //
                    // `requestBoxScan` only signals an event. It returns immediately,
                    // does nothing while the box is already valid, and coalesces
                    // repeated requests while a walk is in flight.
                    if (flags::get().boxScan && !chatinput::boxObjectKnown()) {
                        chatinput::requestBoxScan(inputhook::pendingText());
                    }
                } catch (const std::exception& e) {
                    log::error("ワーカースレッドで例外: {}", e.what());
                } catch (...) {
                    log::error("ワーカースレッドで不明な例外");
                }
                // This thread no longer pumps input (the hook thread does), so
                // its cadence cannot delay anyone's keystrokes. It only runs
                // tight while the incremental GuiData scan is advancing.
                std::this_thread::sleep_for(std::chrono::milliseconds(
                    chat::scanPending() ? 4 : 60));
            }
            // Hook removal happens on the hook pump thread, which owns them.
            // Tell eject that this thread has stopped running DLL code.
            detail::signalWorkersDone();
        }).detach();

        log::info("初期化完了。ホットキー: {}", hotkeys::helpText());
        return true;
    }

    void shutdown() {
        // A partial initialization (failed profile validation) still owns the
        // overlay thread and the log; g_ready alone must not turn this into a
        // no-op (P1-6). Each teardown below is idempotent.
        if (g_shutdownDone.exchange(true)) return;
        g_ready.store(false);
        running = false;

        log::info("シャットダウン中... (部分初期化を含む)");
        // Stop the overlay first: a window outliving this DLL would leave a
        // dangling wndproc and crash the host.
        ui::shutdown();
        // The chat-box scanner is another thread inside this module. It is joined
        // here (rather than counted in `setThreadCount`) because it also owns a heap
        // walk that has to be aborted, which is `shutdown`'s job.
        chatinput::shutdown();
        // Remove OUR render hooks first: the detour lives in this DLL.
        renderbridge::shutdown();
        modules::shutdown();
        hook::HookManager::get().removeAll();
        log::info("フックを解除しました ({} 件)", hook::HookManager::get().count());
        // MinHook itself is only uninitialized after every trampoline is gone.
        hook::shutdown();
        sig::shutdown();
        log::info("Moonlit NBT Client - 終了");
        log::shutdown();
    }

} // namespace mc::client

// ---------------------------------------------------------------------------
// splitLines helper used only in this TU
// ---------------------------------------------------------------------------
namespace mc::client {
    std::vector<std::string> splitLines(const std::string& s) {
        std::vector<std::string> out;
        std::size_t start = 0;
        while (start <= s.size()) {
            const std::size_t p = s.find('\n', start);
            if (p == std::string::npos) {
                if (start < s.size()) out.emplace_back(s.substr(start));
                break;
            }
            out.emplace_back(s.substr(start, p - start));
            start = p + 1;
        }
        return out;
    }
} // namespace mc::client
