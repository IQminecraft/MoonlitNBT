//
// Moonlit Client - runtime test switches (see flags.hpp)
//
#include "flags.hpp"

#include "../core/log.hpp"

#include <windows.h>

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <string>

namespace mc::flags {
    namespace {

        std::once_flag       g_once;
        Flags                g_flags;
        std::string          g_source{"(defaults)"};

        [[nodiscard]] std::string moduleDirectory() {
            wchar_t path[MAX_PATH]{};
            HMODULE self = nullptr;
            if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                        GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(&moduleDirectory), &self)) {
                return {};
            }
            const DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
            if (n == 0) return {};
            std::wstring w(path, n);
            const auto slash = w.find_last_of(L"\\/");
            if (slash == std::wstring::npos) return {};
            w.resize(slash + 1);
            char narrow[MAX_PATH * 3]{};
            const int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, narrow,
                                                sizeof(narrow) - 1, nullptr, nullptr);
            return len > 0 ? std::string(narrow, static_cast<std::size_t>(len - 1))
                           : std::string{};
        }

        [[nodiscard]] std::string trim(std::string s) {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) {
                s.erase(s.begin());
            }
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) {
                s.pop_back();
            }
            return s;
        }

        void load() {
            const std::string dir = moduleDirectory();
            if (dir.empty()) return;
            const std::string path = dir + "MoonlitFlags.txt";
            std::ifstream in(path);
            if (!in) return;
            g_source = path;
            std::string line;
            while (std::getline(in, line)) {
                const auto hash = line.find('#');
                if (hash != std::string::npos) line.resize(hash);
                line = trim(line);
                if (line.empty()) continue;
                const auto eq = line.find('=');
                if (eq == std::string::npos) continue;
                const std::string key = trim(line.substr(0, eq));
                const std::string value = trim(line.substr(eq + 1));
                const int n = std::atoi(value.c_str());
                if (key == "fill") g_flags.fill = (n != 0);
                else if (key == "text") g_flags.text = (n != 0);
                else if (key == "fillmode") g_flags.fillMode = (n == 2 ? 2 : 1);
                else if (key == "probe") g_flags.probe = (n != 0);
                else if (key == "marker") g_flags.marker = (n != 0);
                else if (key == "markerfill") g_flags.markerFill = (n != 0);
                else if (key == "textapi") g_flags.textApi = (n == 4 ? 4 : 5);
                else if (key == "sendhook") g_flags.sendHook = (n <= 0 ? 0 : (n >= 2 ? 2 : 1));
                else if (key == "boxscan") g_flags.boxScan = (n != 0);
                else if (key == "itemicon") g_flags.itemIcon = (n <= 0 ? 0 : (n >= 2 ? 2 : 1));
                else if (key == "perf") g_flags.perf = (n != 0);
                else if (key == "cidiag") g_flags.ciDiag = (n != 0);
            }
            log::info("flags: {} を読みました", g_source);
        }

    } // namespace

    const Flags& get() {
        std::call_once(g_once, &load);
        return g_flags;
    }

    std::string describe() {
        const auto& f = get();
        return std::string("fill=") + (f.fill ? "1" : "0") +
               " text=" + (f.text ? "1" : "0") +
               " fillmode=" + std::to_string(f.fillMode) +
               " probe=" + (f.probe ? "1" : "0") +
               " marker=" + (f.marker ? "1" : "0") +
               " markerfill=" + (f.markerFill ? "1" : "0") +
               " textapi=" + std::to_string(f.textApi) +
               " sendhook=" + std::to_string(f.sendHook) +
               " boxscan=" + (f.boxScan ? "1" : "0") +
               " itemicon=" + std::to_string(f.itemIcon) +
               " perf=" + (f.perf ? "1" : "0") +
               " cidiag=" + (f.ciDiag ? "1" : "0") +
               " (" + g_source + ")";
    }

} // namespace mc::flags
