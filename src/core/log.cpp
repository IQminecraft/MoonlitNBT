//
// Moonlit NBT Client - logging implementation
//
#include "log.hpp"

#include "perf.hpp"

#include <windows.h>

#include <cstdio>
#include <mutex>
#include <vector>

namespace mc::log {
    namespace {

        std::mutex        g_mutex;
        FILE*             g_file = nullptr;
        std::wstring      g_path;
        bool              g_consoleAttached = false;

        const char* levelName(Level l) {
            switch (l) {
            case Level::Trace: return "TRACE";
            case Level::Info:  return "INFO ";
            case Level::Warn:  return "WARN ";
            case Level::Error: return "ERROR";
            }
            return "?????";
        }

        std::wstring pickLogPath(std::wstring_view fileName) {
            wchar_t exePath[MAX_PATH]{};
            if (GetModuleFileNameW(nullptr, exePath, MAX_PATH)) {
                std::wstring p(exePath);
                const auto slash = p.find_last_of(L"\\/");
                if (slash != std::wstring::npos) {
                    p.resize(slash + 1);
                    p += fileName;
                    // Only usable if the game directory is writable.
                    FILE* probe = _wfopen(p.c_str(), L"ab");
                    if (probe) {
                        std::fclose(probe);
                        return p;
                    }
                }
            }
            wchar_t tmp[MAX_PATH]{};
            const DWORD n = GetTempPathW(MAX_PATH, tmp);
            std::wstring p(tmp, n);
            p += fileName;
            return p;
        }

    } // namespace

    void init(std::wstring_view fileName) {
        std::scoped_lock lock(g_mutex);
        if (g_file) return;

        g_path = pickLogPath(fileName);
        g_file = _wfopen(g_path.c_str(), L"wb");

        // Also mirror into the debugger output for live inspection.
        if (!g_consoleAttached) {
            if (AttachConsole(ATTACH_PARENT_PROCESS)) {
                g_consoleAttached = true;
            }
        }
    }

    void shutdown() {
        std::scoped_lock lock(g_mutex);
        if (g_file) {
            std::fclose(g_file);
            g_file = nullptr;
        }
    }

    void write(Level level, std::string_view message) {
        mc::perf::logLine();
        SYSTEMTIME st{};
        GetLocalTime(&st);

        // A single log record may be very large (the runtime probe prints hex
        // dumps), so the message is written verbatim after the header instead of
        // through one fixed snprintf buffer, which silently truncated it.
        char header[64];
        const int hn = std::snprintf(
            header, sizeof(header), "[%02u:%02u:%02u.%03u] [%s] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            levelName(level));
        if (hn <= 0) return;

        std::scoped_lock lock(g_mutex);

        auto emit = [&](std::string_view s) {
            if (g_file) std::fwrite(s.data(), 1, s.size(), g_file);
        };

        emit(std::string_view(header, static_cast<std::size_t>(hn)));
        emit(message);
        if (message.empty() || message.back() != '\n') {
            emit("\n");
        }

        if (g_file) std::fflush(g_file);

        // Mirror to the debugger, line by line, since OutputDebugString
        // conventionally carries one line per call.
        if (!g_consoleAttached) {
            std::string_view rest = message;
            while (!rest.empty()) {
                const auto nl = rest.find('\n');
                const auto part = (nl == std::string_view::npos)
                                      ? rest : rest.substr(0, nl);
                std::string dbg(header, static_cast<std::size_t>(hn));
                dbg.append(part);
                dbg.push_back('\n');
                OutputDebugStringA(dbg.c_str());
                if (nl == std::string_view::npos) break;
                rest.remove_prefix(nl + 1);
            }
        }
    }

    const std::wstring& path() { return g_path; }

} // namespace mc::log
