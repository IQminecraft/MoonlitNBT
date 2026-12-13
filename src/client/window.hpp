#pragma once
//
// Moonlit NBT Client - window identity ("is the game in front?")
//
// WHY ONE MODULE (C-06)
// ---------------------
// This question used to be answered in five places with three different rules:
// hotkeys.cpp (pid, or title CONTAINING "Minecraft", or process name containing
// it), inputhook.cpp and overlay.cpp (pid or title containing "Minecraft"),
// render_bridge.cpp and chatinput.cpp (pid only). A substring test accepts any
// window whose title merely contains the word -- a browser tab called
// "Minecraft Wiki - Google Chrome" passed -- so keys and clicks were fed to our
// UI while another application was in front.
//
// THE RULE HERE
// -------------
// The window belongs to this process, OR it is the UWP host window whose title
// is one of the game's product titles matched EXACTLY (case-insensitive), with
// an optional trailing version. Process names are matched exactly
// (Minecraft.Windows.exe), never by substring.
//
// Header-only on purpose: the small test executables link overlay.cpp,
// hotkeys.cpp and inputhook.cpp, and this must not add a new object file for
// them (or to build.ps1).
//
#include <windows.h>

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

        // Exact executable name of the game process. `path` is the full image
        // path returned by QueryFullProcessImageNameW.
        [[nodiscard]] inline bool imageIsGame(std::wstring_view path) noexcept {
            const auto slash = path.find_last_of(L"\\/");
            if (slash != std::wstring_view::npos) path.remove_prefix(slash + 1);
            return path.size() == 21 &&
                   _wcsnicmp(path.data(), L"Minecraft.Windows.exe", 21) == 0;
        }

    } // namespace detail

    // The window belongs to the game we are injected into (our process, or the
    // UWP host window whose product title / process matches exactly).
    [[nodiscard]] inline bool isGameWindow(HWND hwnd) noexcept {
        if (!hwnd) return false;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) return true;

        wchar_t title[256]{};
        GetWindowTextW(hwnd, title, 255);
        if (detail::titleIsGame(title)) return true;

        // UWP apps host their surface in a child of ApplicationFrameHost; the
        // real title (or our pid) can be one level up.
        const HWND root = GetAncestor(hwnd, GA_ROOT);
        if (root && root != hwnd) {
            wchar_t rootTitle[256]{};
            GetWindowTextW(root, rootTitle, 255);
            if (detail::titleIsGame(rootTitle)) return true;
            DWORD rootPid = 0;
            GetWindowThreadProcessId(root, &rootPid);
            if (rootPid == GetCurrentProcessId()) return true;
        }

        // Last resort: the exact game image name. Catches the host window while
        // its title is still empty during loading.
        if (pid) {
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (h) {
                wchar_t exe[MAX_PATH]{};
                DWORD n = MAX_PATH;
                const bool ok = QueryFullProcessImageNameW(h, 0, exe, &n) != 0;
                CloseHandle(h);
                if (ok && detail::imageIsGame(std::wstring_view(exe, n))) return true;
            }
        }
        return false;
    }

    // Is the foreground application the game? This is the ONE answer every
    // subsystem should use.
    [[nodiscard]] inline bool isGameForeground() noexcept {
        return isGameWindow(GetForegroundWindow());
    }

} // namespace mc::window
