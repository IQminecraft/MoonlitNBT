//
// Moonlit NBT Client - hotkey control
//
#include "hotkeys.hpp"

#include "../core/log.hpp"
#include "binds.hpp"
#include "commands.hpp"
#include "diagout.hpp"
#include "draw/input.hpp"
#include "eject.hpp"
#include "inputhook.hpp"
#include "modules/module.hpp"
#include "window.hpp"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <format>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace mc::hotkeys {
    namespace {

        Config g_cfg;

        // Previous state of each key, so we act on the transition to pressed
        // rather than on every poll while the key is held down.
        bool g_lastFocus = false;      // for logging focus CHANGES
        bool g_prevEject = false;

        // Installed by the client: performs the actual module toggle. Left unset in
        // the test executables, which do not link the module system.
        std::function<void(const std::string&)> g_toggleSink;

        // Window identity lives in window.hpp: the pid/title/process-name rule
        // used to be duplicated here, in the overlay and in the input hooks, and
        // the title test was a substring match (C-06).

        bool down(int vk) {
            // High bit set == currently pressed. GetAsyncKeyState observes the
            // keyboard without taking part in the input chain.
            return (GetAsyncKeyState(vk) & 0x8000) != 0;
        }

        std::string describeKey(int vk) {
            switch (vk) {
            case VK_F1: return "F1"; case VK_F2: return "F2";
            case VK_F3: return "F3"; case VK_F4: return "F4";
            case VK_F5: return "F5"; case VK_F6: return "F6";
            case VK_F7: return "F7"; case VK_F8: return "F8";
            case VK_F9: return "F9"; case VK_F10: return "F10";
            case VK_F11: return "F11"; case VK_F12: return "F12";
            default: return std::format("VK {:#x}", vk);
            }
        }

    } // namespace

    const Config& config() { return g_cfg; }
    void setConfig(const Config& c) { g_cfg = c; }

    bool gameFocused() {
        return mc::window::isGameForeground();
    }

    void init() {
        log::info("ホットキー:");
        log::info("  {}  クライアントを外す (eject)", describeKey(g_cfg.eject));
        log::info("  ※ NBT 操作は `.nbt save` / `.nbt load` コマンドから行います "
                  "(F5〜F9 ショートカットは廃止)");
        log::info("  ※ アイテム一覧は `.items [検索]` または ClickGui の ItemList 行から開きます "
                  "(F4 は廃止)");
        log::info("  ※ ゲームウィンドウが前面のときだけ反応します");

        // Seed the previous state so a key already held at startup is not seen
        // as a fresh press.
        g_prevEject = down(g_cfg.eject);
    }

    int poll() {
        // Log every CHANGE of the focus decision. Logging only once could not
        // distinguish "the focus test fails" from "the keys were never pressed",
        // and that ambiguity is exactly what made the dead hotkeys hard to
        // diagnose.
        const bool focused = gameFocused();
        if (focused != g_lastFocus) {
            g_lastFocus = focused;
            HWND fg = GetForegroundWindow();
            DWORD pid = 0;
            if (fg) GetWindowThreadProcessId(fg, &pid);
            wchar_t title[128]{};
            if (fg) GetWindowTextW(fg, title, 127);
            char narrow[256]{};
            if (title[0]) {
                WideCharToMultiByte(CP_UTF8, 0, title, -1, narrow, 255, nullptr, nullptr);
            }
            if (focused) {
                log::info("ホットキー有効: ゲームが前面です (foregroundPid={})", pid);
                diagout::write("F10=eject  .nbt save/load");
            } else {
                log::info("ホットキー無効: 前面は '{}' (pid={})", narrow, pid);
            }
        }
        const bool e = focused && down(g_cfg.eject);

        int fired = 0;
        // Only eject keeps a hotkey. The NBT actions are chat-command only
        // now (`.nbt save` / `.nbt load`); their F5-F9 shortcuts were removed.
        if (e && !g_prevEject)  { commands::actionEject();         ++fired; }
        g_prevEject = e;

        // Module binds: observe only. `applyPendingBinds` performs the toggle on
        // the render thread, where module state is read.
        // Typed text must not toggle modules: stay silent while the game
        // chat or one of our search boxes has the keyboard.
        const bool typing = inputhook::chatTextInputActive() ||
                            gameinput::textInputActive();
        // Same for a game screen (ESC pause / inventory): a bound key
        // pressed there must not open our windows over it.
        const bool suppressed = typing || gameinput::gameScreenActive();
        binds::poll([&](int vk) { return focused && down(vk); }, suppressed);
        return fired;
    }
    void applyPendingBinds() {
        const std::string name = binds::takePending();
        if (name.empty()) return;
        // The toggle is delegated: this file is linked into the test executables,
        // which do not link the module system.
        if (g_toggleSink) g_toggleSink(name);
    }

    void setToggleSink(std::function<void(const std::string&)> sink) {
        g_toggleSink = std::move(sink);
    }

    const char* helpText() {
        return "F10=eject  .nbt save/load  "
               "/ .items=item browser  Insert=ClickGui";
    }

} // namespace mc::hotkeys
