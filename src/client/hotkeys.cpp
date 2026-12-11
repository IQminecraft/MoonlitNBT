//
// Moonlit NBT Client - hotkey control
//
#include "hotkeys.hpp"

#include "../core/log.hpp"
#include "binds.hpp"
#include "clipboard.hpp"
#include "commands.hpp"
#include "diagout.hpp"
#include "eject.hpp"
#include "gamechat.hpp"
#include "item_finder.hpp"
#include "modules/module.hpp"
#include "player.hpp"
#include "overlay.hpp"
#include "transfer.hpp"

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
        bool g_prevSave = false;
        bool g_prevLoad = false;
        bool g_prevToggle = false;
        bool g_prevDump = false;
        bool g_prevEject = false;
        bool g_prevSnbt = false;

        // Installed by the client: performs the actual module toggle. Left unset in
        // the test executables, which do not link the module system.
        std::function<void(const std::string&)> g_toggleSink;

        // Aiming at `pid == GetCurrentProcessId()` does NOT work for Minecraft
        // Bedrock: it is a UWP app, so the visible top-level window usually
        // belongs to `ApplicationFrameHost.exe` and the title/host PID differ
        // from the game process entirely. That is exactly why the hotkeys
        // appeared dead.
        //
        // Instead we accept the window when EITHER
        //   * the foreground window's process is us (non-packaged launch), or
        //   * the window or its owning process looks like Minecraft.
        bool windowIsOurs(HWND hwnd) {
            if (!hwnd) return false;

            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);

            // Direct hit: the foreground window belongs to this process.
            if (pid == GetCurrentProcessId()) return true;

            // UWP host: check the window title.
            wchar_t title[256]{};
            GetWindowTextW(hwnd, title, 255);
            if (title[0]) {
                if (wcsstr(title, L"Minecraft") != nullptr) return true;
            }

            // The window may be a child of the real game window (UWP apps host
            // their surface in a child of ApplicationFrameHost). Walk up.
            HWND root = GetAncestor(hwnd, GA_ROOT);
            if (root && root != hwnd) {
                wchar_t rt[256]{};
                GetWindowTextW(root, rt, 255);
                if (rt[0] && wcsstr(rt, L"Minecraft") != nullptr) return true;
                DWORD rpid = 0;
                GetWindowThreadProcessId(root, &rpid);
                if (rpid == GetCurrentProcessId()) return true;
            }

            // Last resort: check the foreground window's process NAME. This
            // catches the case where the title is empty during loading.
            if (pid) {
                HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
                if (h) {
                    wchar_t exe[MAX_PATH]{};
                    DWORD n = MAX_PATH;
                    if (QueryFullProcessImageNameW(h, 0, exe, &n)) {
                        if (wcsstr(exe, L"Minecraft") != nullptr) {
                            CloseHandle(h);
                            return true;
                        }
                    }
                    CloseHandle(h);
                }
            }
            return false;
        }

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
        return windowIsOurs(GetForegroundWindow());
    }

    void init() {
        log::info("ホットキー:");
        log::info("  {}  手持ちアイテムの NBT を保存 (SNBT をクリップボードへ)",
                  describeKey(g_cfg.save));
        log::info("  {}  保存した内容を手持ちへ丸ごと適用", describeKey(g_cfg.load));
        log::info("  {}  クリップボードの SNBT を手持ちへ丸ごと適用 (Horion の .nbt ファイル対応)",
                  describeKey(g_cfg.loadSnbt));
        log::info("  {}  自動記憶の ON/OFF", describeKey(g_cfg.toggle));
        log::info("  {}  保存した SNBT をファイルへ出力", describeKey(g_cfg.dump));
        log::info("  ※ アイテム一覧は `.items [検索]` または ClickGui の ItemList 行から開きます "
                  "(F4 は廃止)");
        log::info("  ※ ゲームウィンドウが前面のときだけ反応します");

        // Seed the previous state so a key already held at startup is not seen
        // as a fresh press.
        g_prevSave = down(g_cfg.save);
        g_prevLoad = down(g_cfg.load);
        g_prevToggle = down(g_cfg.toggle);
        g_prevDump = down(g_cfg.dump);
        g_prevSnbt = down(g_cfg.loadSnbt);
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
                diagout::write("F8=自動記憶  F6=保存  F7=適用  F9=出力");
            } else {
                log::info("ホットキー無効: 前面は '{}' (pid={})", narrow, pid);
            }
        }

        const bool s = focused && down(g_cfg.save);
        const bool l = focused && down(g_cfg.load);
        const bool t = focused && down(g_cfg.toggle);
        const bool d = focused && down(g_cfg.dump);
        const bool e = focused && down(g_cfg.eject);
        const bool snbt = focused && down(g_cfg.loadSnbt);

        int fired = 0;
        // The hotkeys and the chat commands drive the SAME actions (see
        // commands.hpp). Keeping one implementation is what stops the two paths
        // from drifting apart now that the chat is the primary interface.
        if (t && !g_prevToggle) { commands::actionToggleCapture(); ++fired; }
        if (s && !g_prevSave)   { commands::actionSave();          ++fired; }
        if (l && !g_prevLoad)   { commands::actionLoad();          ++fired; }
        if (snbt && !g_prevSnbt){ commands::actionLoadSnbt();      ++fired; }
        if (d && !g_prevDump)   { commands::actionDump();          ++fired; }
        if (e && !g_prevEject)  { commands::actionEject();         ++fired; }

        g_prevSave = s;
        g_prevLoad = l;
        g_prevToggle = t;
        g_prevDump = d;
        g_prevEject = e;
        g_prevSnbt = snbt;

        // Module binds: observe only. `applyPendingBinds` performs the toggle on
        // the render thread, where module state is read.
        binds::poll([&](int vk) { return focused && down(vk); });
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
        return "F6=save  F7=load  F8=toggle capture  F9=dump SNBT  F10=eject  "
               "/ .items=item browser  Insert=ClickGui";
    }

} // namespace mc::hotkeys
