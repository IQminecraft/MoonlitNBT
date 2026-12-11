//
// Moonlit NBT Client - diagnostic output sink (see diagout.hpp)
//
// OUTPUT ONLY. There is deliberately no file-polling command channel: the client
// is driven by hotkeys.
//
#include "diagout.hpp"

#include "../core/log.hpp"

#include <windows.h>

#include <mutex>

namespace mc::diagout {
    namespace {

        std::wstring g_path;
        std::mutex   g_mutex;
        bool         g_ready = false;

        std::wstring dirOf(const std::wstring& file) {
            const auto p = file.find_last_of(L"\\/");
            if (p == std::wstring::npos) return L".";
            return file.substr(0, p);
        }

    } // namespace

    void init() {
        const std::wstring logPath = log::path();
        const std::wstring dir = logPath.empty() ? L"." : dirOf(logPath);
        g_path = dir + L"\\MoonlitOut.txt";

        // Truncate, so the file always describes THIS session.
        HANDLE h = CreateFileW(g_path.c_str(), GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);

        g_ready = true;
        log::info("出力ファイル: {}", std::string(g_path.begin(), g_path.end()));
        write("=== Moonlit NBT Client ===");
    }

    void write(std::string_view line) {
        if (!g_ready) return;

        std::scoped_lock lock(g_mutex);
        HANDLE h = CreateFileW(g_path.c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;

        std::string s(line);
        s.push_back('\n');
        DWORD wrote = 0;
        WriteFile(h, s.data(), static_cast<DWORD>(s.size()), &wrote, nullptr);
        CloseHandle(h);
    }

    const std::wstring& path() { return g_path; }

} // namespace mc::diagout
