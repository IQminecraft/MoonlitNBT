#pragma once
//
// Moonlit NBT Client - window identity ("is the game in front?")
//
// WHY ONE MODULE (C-06 / P1-8)
// ---------------------------
// This question used to be answered in five places with three different rules:
// hotkeys (pid, or title CONTAINING "Minecraft", or process name containing it),
// inputhook and overlay (pid or title containing), render_bridge and chatinput
// (pid only). A substring test accepts any window whose title merely contains the
// word; the un-gated fallback also accepted ANOTHER process's Minecraft window,
// so keys were processed while a different instance/application was in front.
//
// THE RULE HERE
// -------------
//   1. the window belongs to THIS process -> the game (this is the primary test,
//      and the only one hotkeys needs to survive an unexpected title);
//   2. otherwise the window is the UWP HOST window: its image is exactly
//      ApplicationFrameHost.exe AND its title is one of the game's product
//      titles, matched exactly (case-insensitive, optional trailing version);
//   3. if the pid cannot be obtained, the exact-title rule alone decides.
// A window owned by any other process (a browser with a "Minecraft" tab, a
// second Minecraft instance) is REJECTED, even with a matching title.
//
// The answer is cached by HWND (WH_KEYBOARD_LL runs for every key and must not
// OpenProcess per keystroke); the cache expires after a second so a title that
// fills in during loading is picked up.
//
// Header-only on purpose: the small test executables link overlay.cpp,
// hotkeys.cpp and inputhook.cpp, and this must not add a new object file.
//
#include <windows.h>

#include <atomic>
#include <cwchar>
#include <cwctype>
#include <string_view>

namespace mc::window {
    namespace detail {

        [[nodiscard]] inline std::wstring_view trim(std::wstring_view s) noexcept {
            while (!s.empty() && std::iswspace(static_cast<wint_t>(s.front()))) {
                s.remove_prefix(1);
            }
            while (!s.empty() && std::iswspace(static_cast<wint_t>(s.back()))) {
                s.remove_suffix(1);
            }
            return s;
        }

        // True when `title` is one of the game's window titles. Exact product
        // name, optionally followed by " - <version>" / " <version>".
        [[nodiscard]] inline bool titleIsGame(const wchar_t* title) noexcept {
            if (!title || !*title) return false;
            std::wstring_view s = trim(std::wstring_view(title));
            static constexpr std::wstring_view kNames[] = {
                L"Minecraft",
                L"Minecraft Preview",
                L"Minecraft Education",
                L"Minecraft Education Edition",
                L"Minecraft: Education Edition",
                L"Minecraft for Windows",
            };
            for (const auto name : kNames) {
                if (s.size() < name.size()) continue;
                if (_wcsnicmp(s.data(), name.data(), name.size()) != 0) continue;
                std::wstring_view rest = s.substr(name.size());
                if (rest.empty()) return true;
                // "Minecraft - 1.26.70.22" or "Minecraft 1.26.70.22".
                while (!rest.empty() &&
                       (std::iswspace(static_cast<wint_t>(rest.front())) ||
                        rest.front() == L'-')) {
                    rest.remove_prefix(1);
                }
                if (rest.empty()) return true;
                if (std::iswdigit(static_cast<wint_t>(rest.front())) != 0) return true;
            }
            return false;
        }

        // The pure decision, so it can be unit-tested (window_tests).
        //
        // `imageIsHost` is true only for ApplicationFrameHost.exe; `pid == 0`
        // means the pid could not be obtained.
        [[nodiscard]] inline bool acceptForeground(std::uint32_t pid,
                                                   std::uint32_t ourPid,
                                                   bool imageIsHost,
                                                   const wchar_t* title) noexcept {
            if (pid == ourPid) return true;
            if (pid == 0) return titleIsGame(title);
            return imageIsHost && titleIsGame(title);
        }

        [[nodiscard]] inline bool imageIs(std::wstring_view path,
                                          std::wstring_view name) noexcept {
            const auto slash = path.find_last_of(L"\\/");
            if (slash != std::wstring_view::npos) path.remove_prefix(slash + 1);
            return path.size() == name.size() &&
                   _wcsnicmp(path.data(), name.data(), name.size()) == 0;
        }

        [[nodiscard]] inline bool processImageIs(HWND hwnd, std::wstring_view name) {
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            if (!pid) return false;
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!h) return false;
            wchar_t exe[MAX_PATH]{};
            DWORD n = MAX_PATH;
            const bool ok = QueryFullProcessImageNameW(h, 0, exe, &n) != 0;
            CloseHandle(h);
            return ok && imageIs(std::wstring_view(exe, n), name);
        }

        // The UWP host that owns the visible top-level window of a packaged app.
        inline constexpr std::wstring_view kHostImage = L"ApplicationFrameHost.exe";

    } // namespace detail

    // The window belongs to the game we are injected into (our process, or the
    // UWP host window whose exact product title matches).
    [[nodiscard]] inline bool isGameWindow(HWND hwnd) {
        if (!hwnd) return false;

        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) return true;

        // UWP apps host their surface in a child of ApplicationFrameHost; the
        // real title (or our pid) can be one level up.
        HWND top = hwnd;
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        if (root && root != hwnd) {
            DWORD rootPid = 0;
            GetWindowThreadProcessId(root, &rootPid);
            if (rootPid == GetCurrentProcessId()) return true;
            top = root;
        }

        wchar_t title[256]{};
        GetWindowTextW(top, title, 255);
        const bool host = detail::processImageIs(top, detail::kHostImage);
        return detail::acceptForeground(pid, GetCurrentProcessId(), host, title);
    }

    // Is the foreground application the game? This is the ONE answer every
    // subsystem should use. Cached by HWND for a second: a low-level keyboard
    // hook calls this for every key, and OpenProcess per keystroke is not free.
    [[nodiscard]] inline bool isGameForeground() {
        struct Cache {
            std::atomic<HWND>          hwnd{nullptr};
            std::atomic<bool>          result{false};
            std::atomic<std::uint64_t> at{0};
        };
        static Cache cache;

        const HWND fg = GetForegroundWindow();
        if (!fg) return false;
        const std::uint64_t now = GetTickCount64();
        if (cache.hwnd.load(std::memory_order_relaxed) == fg &&
            now - cache.at.load(std::memory_order_relaxed) < 1000) {
            return cache.result.load(std::memory_order_relaxed);
        }
        const bool result = isGameWindow(fg);
        cache.hwnd.store(fg, std::memory_order_relaxed);
        cache.result.store(result, std::memory_order_relaxed);
        cache.at.store(now, std::memory_order_relaxed);
        return result;
    }

} // namespace mc::window
