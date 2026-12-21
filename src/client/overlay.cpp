//
// Moonlit NBT Client - in-game feedback overlay (see overlay.hpp for the why)
//
// Verified live against Minecraft Bedrock 1.26.63.01 on 2026-11-15: the banner
// was readable by OCR off a screenshot taken while the game was foreground, so
// this channel genuinely renders above the game.
//
#include "overlay.hpp"

#include "../core/log.hpp"
#include "window.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mc::ui {
    namespace {

        // Per-load class name (see threadMain). A fixed name is unsafe because a
        // class registered by an earlier, now-unloaded instance keeps this
        // process's class table entry with a dead WndProc.
        wchar_t           g_className[64] = L"MoonlitNbtOverlay";
        constexpr int     kWmToast     = WM_APP + 1;
        constexpr int     kTimerId     = 1;
        constexpr COLORREF kKey        = RGB(255, 0, 255);   // magenta = invisible

        // Near-black band behind the text. Opaque, so no glyph pixel ever
        // blends with the colour key.
        // Mock toast: rgba(16,20,24) band, #6fcf97 left bar, 10px
        // corner radius (RoundRect ellipse 20x20).
        constexpr COLORREF kBand       = RGB(16, 20, 24);
        constexpr COLORREF kBarColor   = RGB(111, 207, 151);  // #6fcf97
        constexpr COLORREF kOkColor    = RGB(140, 233, 154);  // #8ce99a
        constexpr COLORREF kFailColor  = RGB(255, 90, 90);
        constexpr COLORREF kInfoColor  = RGB(235, 235, 245);

        struct Msg {
            std::wstring text;
            bool         ok{false};
            bool         fail{false};
            std::chrono::steady_clock::time_point expiry;
        };

        std::mutex               g_mutex;
        std::vector<Msg>         g_msgs;        // oldest first
        HWND                     g_hwnd{};
        std::thread              g_thread;
        DWORD                    g_threadId{};
        bool                     g_stop{false};
        HFONT                    g_font{};

        // Windows has no reliable per-monitor DPI here; 1.0 is fine because the
        // banner is sized from measured text, not from a fixed layout.
        std::wstring narrowToWide(const std::string& s) {
            if (s.empty()) return {};
            const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(),
                                              static_cast<int>(s.size()), nullptr, 0);
            if (n <= 0) return {};
            std::wstring out(static_cast<std::size_t>(n), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                out.data(), n);
            return out;
        }

        // Removes Minecraft colour codes ("§a") - this renderer is plain text.
        std::string stripColour(std::string_view in) {
            std::string out;
            out.reserve(in.size());
            for (std::size_t i = 0; i < in.size(); ++i) {
                const auto c = static_cast<unsigned char>(in[i]);
                if (c == 0xC2 && i + 2 < in.size() &&
                    static_cast<unsigned char>(in[i + 1]) == 0xA7) {
                    i += 2;                       // skip "§" + the colour letter
                    continue;
                }
                if (c == 0xA7 && i + 1 < in.size()) {   // raw 0xA7 fallback
                    ++i;
                    continue;
                }
                out.push_back(in[i]);
            }
            return out;
        }

        std::vector<std::wstring> splitLines(const std::wstring& s) {
            std::vector<std::wstring> out;
            std::size_t start = 0;
            while (start <= s.size()) {
                const std::size_t p = s.find(L'\n', start);
                if (p == std::wstring::npos) {
                    if (start < s.size()) out.push_back(s.substr(start));
                    break;
                }
                out.push_back(s.substr(start, p - start));
                start = p + 1;
            }
            if (out.empty()) out.emplace_back();
            return out;
        }

        // Builds the visible text. The first line is the verdict; the rest is
        // detail (SNBT, error reason).
        std::vector<std::wstring> compose(std::vector<Msg>& live) {
            std::vector<std::wstring> lines;
            for (const auto& m : live) {
                if (!lines.empty()) lines.emplace_back();
                for (auto& l : splitLines(m.text)) lines.push_back(l);
            }
            return lines;
        }

        COLORREF colourFor(const Msg& m) {
            if (m.fail) return kFailColor;
            if (m.ok)   return kOkColor;
            return kInfoColor;
        }

        // Is the game the foreground application? The shared rule in window.hpp
        // answers this for every subsystem (C-06); this file no longer keeps its
        // own "title contains Minecraft" test.

        void paint(HWND hwnd) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(hwnd, &ps);
            if (!dc) return;

            RECT rc{};
            GetClientRect(hwnd, &rc);
            const int w = rc.right - rc.left;
            const int h = rc.bottom - rc.top;

            // Double-buffer so the banner never flashes between messages.
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
            HGDIOBJ oldBmp = SelectObject(mem, bmp);

            HBRUSH bg = CreateSolidBrush(kKey);
            FillRect(mem, &rc, bg);
            DeleteObject(bg);

            std::vector<Msg> live;
            {
                std::scoped_lock lock(g_mutex);
                const auto now = std::chrono::steady_clock::now();
                for (const auto& m : g_msgs) {
                    if (m.expiry > now) live.push_back(m);
                }
            }

            if (!live.empty()) {
                HGDIOBJ oldFont = SelectObject(mem, g_font);
                SetBkMode(mem, TRANSPARENT);

                // The band is drawn per message group so every glyph sits on an
                // opaque background.
                const int padX = 18;
                const int padY = 10;
                const int lineH = 26;

                const auto lines = compose(live);
                const int bandH = static_cast<int>(lines.size()) * lineH + padY * 2;
                const int bandBottom = std::min(h, bandH);
                // Rounded band (mock toast radius 10px); the colour
                // key shows through the corners.
                HBRUSH bandBrush = CreateSolidBrush(kBand);
                HPEN bandPen = CreatePen(PS_SOLID, 1, kBand);
                HGDIOBJ oldBrush = SelectObject(mem, bandBrush);
                HGDIOBJ oldPen = SelectObject(mem, bandPen);
                RoundRect(mem, 0, 0, w, bandBottom, 20, 20);
                SelectObject(mem, oldBrush);
                SelectObject(mem, oldPen);
                DeleteObject(bandBrush);
                DeleteObject(bandPen);
                // Green accent bar on the left edge, inset so it does
                // not poke through the rounded corners.
                RECT bar{0, 10, 4, std::max(10, bandBottom - 10)};
                HBRUSH barBrush = CreateSolidBrush(kBarColor);
                FillRect(mem, &bar, barBrush);
                DeleteObject(barBrush);

                int y = padY;
                std::size_t mi = 0;
                int drawn = 0;
                for (const auto& l : lines) {
                    // Pick the colour of the message this line belongs to.
                    while (mi < live.size() &&
                           drawn > static_cast<int>(
                               std::count_if(lines.begin(), lines.begin() + (&l - lines.data()),
                                             [](const std::wstring& s) { return s.empty(); }))) {
                        ++mi;
                    }
                    const COLORREF col = mi < live.size() ? colourFor(live[mi]) : kInfoColor;
                    SetTextColor(mem, col);
                    if (!l.empty()) {
                        TextOutW(mem, padX, y, l.c_str(), static_cast<int>(l.size()));
                    }
                    y += lineH;
                    ++drawn;
                }

                SelectObject(mem, oldFont);
            }

            BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
            SelectObject(mem, oldBmp);
            DeleteObject(bmp);
            DeleteDC(mem);
            EndPaint(hwnd, &ps);
        }

        // Sizes the window to the current messages so it never covers more of
        // the game than necessary.
        void fitToContent(HWND hwnd) {
            std::vector<Msg> live;
            {
                std::scoped_lock lock(g_mutex);
                live = g_msgs;
            }
            if (live.empty()) return;

            HDC dc = GetDC(hwnd);
            HGDIOBJ oldFont = SelectObject(dc, g_font);

            int maxW = 0;
            int lines = 0;
            for (const auto& m : live) {
                for (const auto& l : splitLines(m.text)) {
                    SIZE sz{};
                    if (!l.empty()) GetTextExtentPoint32W(dc, l.c_str(),
                                                          static_cast<int>(l.size()), &sz);
                    maxW = std::max<int>(maxW, sz.cx);
                    ++lines;
                }
            }
            SelectObject(dc, oldFont);
            ReleaseDC(hwnd, dc);

            const int padX = 18;
            const int padY = 10;
            const int lineH = 26;
            const int w = std::min<int>(maxW + padX * 2 + 8, 2400);
            const int h = std::min<int>(lines * lineH + padY * 2, 1000);

            const int x = GetSystemMetrics(SM_CXSCREEN) - w - 24;
            SetWindowPos(hwnd, HWND_TOPMOST, x, 24, w, h,
                         SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }

        LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
            switch (msg) {
            case WM_PAINT:
                paint(hwnd);
                return 0;

            case kWmToast:
                fitToContent(hwnd);
                InvalidateRect(hwnd, nullptr, FALSE);
                UpdateWindow(hwnd);
                SetTimer(hwnd, kTimerId, 120, nullptr);
                return 0;

            case WM_TIMER: {
                bool any = false;
                {
                    std::scoped_lock lock(g_mutex);
                    const auto now = std::chrono::steady_clock::now();
                    g_msgs.erase(std::remove_if(g_msgs.begin(), g_msgs.end(),
                                                [&](const Msg& m) { return m.expiry <= now; }),
                                 g_msgs.end());
                    any = !g_msgs.empty();
                }
                // The window is TOPMOST, so it would sit on top of other
                // applications. §2 of the brief (nothing of this client may be
                // visible outside the game) applies to the overlay too: it is
                // only shown while the game owns the foreground. The messages are
                // kept, so a save that finishes while the player is alt-tabbed
                // appears as soon as the game is back in front -- until it expires.
                if (any && mc::window::isGameForeground()) {
                    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
                    InvalidateRect(hwnd, nullptr, FALSE);
                } else {
                    ShowWindow(hwnd, SW_HIDE);
                }
                if (!any) KillTimer(hwnd, kTimerId);
                return 0;
            }

            case WM_ERASEBKGND:
                return 1;   // painted in WM_PAINT

            case WM_DESTROY:
                PostQuitMessage(0);
                return 0;

            default:
                break;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }

        void threadMain() {
            g_threadId = GetCurrentThreadId();

            HINSTANCE inst = GetModuleHandleW(nullptr);

            // The window class name must be UNIQUE per INJECTION.
            //
            // A window class registered by a DLL does NOT disappear when that
            // DLL is unloaded: the name stays in the process's class table with
            // a `lpfnWndProc` pointing into the now-unmapped module. Re-using a
            // fixed name therefore did not merely log ERROR_CLASS_ALREADY_EXISTS
            // (1410) -- it made `CreateWindowExW` CALL the stale WndProc and the
            // whole game process died instantly, with the log stopping one line
            // earlier at "ウィンドウクラスは既に登録済みです".
            //
            // The module base alone is NOT enough: the loader usually hands a
            // re-injected DLL the SAME base (measured 0x46ce0000 twice in a row),
            // which produced 1410 again and silently left the player with no
            // feedback at all. The uptime in milliseconds makes the name unique
            // per injection.
            HMODULE self = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(&threadMain), &self)) {
                self = nullptr;
            }
            swprintf(g_className, std::size(g_className), L"MoonlitNbtOverlay_%p_%llu",
                     static_cast<void*>(self ? static_cast<void*>(self)
                                             : static_cast<void*>(inst)),
                     static_cast<unsigned long long>(GetTickCount64()));

            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = &WndProc;
            wc.hInstance = inst;
            wc.lpszClassName = g_className;
            if (!RegisterClassExW(&wc)) {
                // With a unique name this is a real failure. Creating the window
                // anyway is NOT an option: the class would be someone else's and
                // its WndProc would run in foreign code.
                log::error("overlay: RegisterClassExW 失敗 ({}) class={:p}", GetLastError(),
                           static_cast<const void*>(self ? self : inst));
                return;
            }

            // NONANTIALIASED keeps every glyph pixel on one of two exact
            // colours; an antialiased edge would blend with the colour key and
            // produce pink fringes that OCR cannot read.
            g_font = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                                 NONANTIALIASED_QUALITY, FF_DONTCARE, L"Segoe UI");

            HWND hwnd = CreateWindowExW(
                WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TRANSPARENT |
                    WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                g_className, L"Moonlit NBT", WS_POPUP,
                GetSystemMetrics(SM_CXSCREEN) - 924, 24, 900, 200, nullptr, nullptr, inst, nullptr);
            if (!hwnd) {
                log::error("overlay: CreateWindowExW 失敗 ({})", GetLastError());
                if (g_font) DeleteObject(g_font);
                return;
            }

            SetLayeredWindowAttributes(hwnd, kKey, 0, LWA_COLORKEY);
            {
                std::scoped_lock lock(g_mutex);
                g_hwnd = hwnd;
                // toast() may have run before this window existed (the inject
                // line is posted immediately after init() spawns this thread):
                // its PostMessage was skipped because g_hwnd was still null,
                // and nothing re-sent it, so the message expired unseen.
                // Refresh pending expiries and deliver them now.
                const auto floor = std::chrono::steady_clock::now() +
                                   std::chrono::milliseconds(5000);
                for (auto& m : g_msgs) {
                    if (m.expiry < floor) m.expiry = floor;
                }
                if (!g_msgs.empty()) PostMessageW(hwnd, kWmToast, 0, 0);
            }
            // Starts HIDDEN: the first WM_TIMER decides whether the game is in
            // front, and nothing is drawn before there is a message to show.
            ShowWindow(hwnd, SW_HIDE);
            SetWindowPos(hwnd, HWND_TOPMOST, GetSystemMetrics(SM_CXSCREEN) - 924, 24, 900, 200,
                         SWP_NOACTIVATE | SWP_NOZORDER);

            MSG msg{};
            while (!g_stop) {
                const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
                if (got == 0 || got == -1) break;
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }

            if (g_font) { DeleteObject(g_font); g_font = nullptr; }

            // Unregister the class so this process's class table does not keep a
            // dead WndProc around. The unique name already makes a re-injection
            // safe even if this fails; this is just hygiene.
            UnregisterClassW(g_className, inst);

            g_hwnd = nullptr;
        }

    } // namespace

    void init() {
        std::scoped_lock lock(g_mutex);
        if (g_thread.joinable()) return;
        g_stop = false;
        g_thread = std::thread(threadMain);
    }

    void toast(std::string text, int ms) {
        if (text.empty()) return;

        Msg m;
        m.text = narrowToWide(stripColour(text));
        m.ok   = text.find("OK") != std::string::npos ||
                 text.find("成功") != std::string::npos ||
                 text.find("完了") != std::string::npos ||
                 text.find("しました") != std::string::npos;
        m.fail = text.find("失敗") != std::string::npos ||
                 text.find("NG") != std::string::npos ||
                 text.find("できません") != std::string::npos ||
                 text.find("ありません") != std::string::npos;
        if (m.ok && m.fail) m.ok = false;    // failure message wins
        m.expiry = std::chrono::steady_clock::now() +
                   std::chrono::milliseconds(std::max(500, ms));

        HWND hwnd = nullptr;
        {
            std::scoped_lock lock(g_mutex);
            g_msgs.push_back(std::move(m));
            if (g_msgs.size() > 6) g_msgs.erase(g_msgs.begin());
            hwnd = g_hwnd;
        }

        // Also log it: the overlay is for the player, the log is for diagnosis.
        log::info("[ui] {}", text);

        if (hwnd) PostMessageW(hwnd, kWmToast, 0, 0);
    }

    void ok(std::string text)   { toast(std::move(text), 5000); }
    void fail(std::string text) { toast(std::move(text), 9000); }

    void shutdown() {
        {
            std::scoped_lock lock(g_mutex);
            if (!g_thread.joinable()) return;
            g_stop = true;
        }
        if (g_threadId) PostThreadMessageW(g_threadId, WM_QUIT, 0, 0);
        if (g_hwnd) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        if (g_thread.joinable()) g_thread.join();
    }

} // namespace mc::ui
