//
// Moonlit Client - persistent module config implementation
//
#include "config.hpp"

#include "../../core/log.hpp"
#include "module.hpp"
#include "../binds.hpp"

#include <windows.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace mc::modules::config {
    namespace {

        bool g_suppressed = false;
        // Saves stay off until load() ran once, so the built-in
        // defaults applied during registration cannot clobber the
        // saved file before it is read.
        bool g_ready = false;

        // Same DLL-directory lookup as flags.cpp (MoonlitFlags.txt).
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
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
                s.erase(s.begin());
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
                s.pop_back();
            return s;
        }

        [[nodiscard]] bool parseBool(const std::string& v, bool& out) {
            if (v == "1" || v == "true" || v == "on") { out = true; return true; }
            if (v == "0" || v == "false" || v == "off") { out = false; return true; }
            return false;
        }

        [[nodiscard]] bool parseInt(const std::string& v, int& out) {
            if (v.empty()) return false;
            char* end = nullptr;
            const long n = std::strtol(v.c_str(), &end, 10);
            if (end == v.c_str() || *end != '\0') return false;
            out = static_cast<int>(n);
            return true;
        }

        [[nodiscard]] bool parseFloat(const std::string& v, float& out) {
            if (v.empty()) return false;
            char* end = nullptr;
            const float f = std::strtof(v.c_str(), &end);
            if (end == v.c_str() || *end != '\0') return false;
            out = f;
            return true;
        }

        void applySetting(Setting& s, const std::string& value) {
            switch (s.type) {
                case SettingType::Action:
                    break;  // buttons have no persisted value
                case SettingType::Bool: {
                    bool b{};
                    if (parseBool(value, b)) s.setBool(b);
                    break;
                }
                case SettingType::Int: {
                    int n{};
                    if (parseInt(value, n)) s.setInt(n);
                    break;
                }
                case SettingType::Float: {
                    float f{};
                    if (parseFloat(value, f)) s.setFloat(f);
                    break;
                }
                case SettingType::Enum: {
                    // Stored by name; a bare index is accepted too.
                    // Legacy label from before the UI English rename.
                    if (value == "設定UI") { s.setEnumIndex(0); return; }
                    for (std::size_t i = 0; i < s.enumNames.size(); ++i) {
                        if (s.enumNames[i] == value) {
                            s.setEnumIndex(static_cast<int>(i));
                            return;
                        }
                    }
                    int n{};
                    if (parseInt(value, n)) s.setEnumIndex(n);
                    break;
                }
            }
        }

        [[nodiscard]] std::string settingText(const Setting& s) {
            switch (s.type) {
                case SettingType::Action: return {};
                case SettingType::Bool:  return s.asBool() ? "1" : "0";
                case SettingType::Int:   return std::to_string(s.asInt());
                case SettingType::Float: {
                    char buf[32]{};
                    std::snprintf(buf, sizeof(buf), "%.4g",
                                  static_cast<double>(s.asFloat()));
                    return buf;
                }
                case SettingType::Enum: {
                    const int i = s.enumIndex();
                    return s.enumNames.empty()
                               ? "0"
                               : s.enumNames[static_cast<std::size_t>(i)];
                }
            }
            return {};
        }

    } // namespace

    std::string path() {
        const std::string dir = moduleDirectory();
        return dir.empty() ? std::string{} : dir + "MoonlitConfig.txt";
    }

    bool suppressed() noexcept { return g_suppressed; }

    void load() {
        const std::string file = path();
        if (file.empty()) return;
        std::ifstream in(file);
        if (!in) {
            log::info("config: {} が無いためデフォルト設定で起動します", file);
            g_ready = true;
            binds::setChangedCallback([] { save(); });
            return;
        }

        // module name -> (key -> value); "enabled" is just another key.
        std::map<std::string, std::map<std::string, std::string>> sections;
        std::string current;
        std::string line;
        while (std::getline(in, line)) {
            const auto hash = line.find('#');
            if (hash != std::string::npos) line.resize(hash);
            line = trim(line);
            if (line.empty()) continue;
            if (line.front() == '[' && line.back() == ']') {
                current = trim(line.substr(1, line.size() - 2));
                continue;
            }
            const auto eq = line.find('=');
            if (eq == std::string::npos || current.empty()) continue;
            sections[current][trim(line.substr(0, eq))] = trim(line.substr(eq + 1));
        }

        auto& mgr = ModuleMgr::get();
        g_suppressed = true;
        // Settings first for every module, then enabled states, so an
        // onEnable that reads its settings sees the restored values
        // already in place. Unknown sections (e.g. a removed module's
        // old [PhotoHD]) are simply never looked up.
        for (const auto& owned : mgr.all()) {
            const auto it = sections.find(owned->name());
            if (it == sections.end()) continue;
            for (auto& s : owned->settings()) {
                const auto kv = it->second.find(s.name);
                if (kv != it->second.end()) applySetting(s, kv->second);
            }
            owned->configExtraLoad(it->second);
        }
        for (const auto& owned : mgr.all()) {
            if (!owned->persistEnabled()) continue;
            const auto it = sections.find(owned->name());
            if (it == sections.end()) continue;
            const auto kv = it->second.find("enabled");
            bool on{};
            if (kv != it->second.end() && parseBool(kv->second, on))
                owned->setEnabled(on);
        }
        // .bind table ([Binds] name=vk), incl. codebuilder-open.
        const auto bindsIt = sections.find("Binds");
        if (bindsIt != sections.end()) {
            for (const auto& kv : bindsIt->second) {
                int vk{};
                if (parseInt(kv.second, vk) && vk > 0 && vk < 256)
                    binds::set(kv.first, vk, /*notify=*/false);
            }
        }
        g_suppressed = false;
        g_ready = true;
        binds::setChangedCallback([] { save(); });
        log::info("config: {} を読み込みました", file);
    }

    void save() {
        if (g_suppressed || !g_ready) return;
        auto& mgr = ModuleMgr::get();
        if (mgr.size() == 0) return;
        const std::string file = path();
        if (file.empty()) return;

        std::string text =
            "# MoonlitNBT module config (auto-saved; edit with the game closed)\n";
        for (const auto& owned : mgr.all()) {
            text += "\n[" + owned->name() + "]\n";
            if (owned->persistEnabled())
                text += std::string("enabled=") + (owned->enabled() ? "1" : "0") + "\n";
            for (const auto& s : owned->settings()) {
                if (s.type == SettingType::Action) continue;  // button
                if (!s.bindName.empty()) continue;  // [Binds] owns it
                text += s.name + "=" + settingText(s) + "\n";
            }
            owned->configExtraSave(text);
        }

        text += "\n[Binds]\n";
        for (const auto& e : binds::entries())
            text += e.module + "=" + std::to_string(e.vk) + "\n";

        // Write to a temp file and rename over the old one, so a crash
        // mid-save cannot leave a truncated config behind.
        const std::string tmp = file + ".tmp";
        {
            std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
            if (!out) return;
            out << text;
            if (!out) return;
        }
        if (!MoveFileExA(tmp.c_str(), file.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            // Fall back to a direct write (e.g. odd filesystem).
            std::ofstream out(file, std::ios::binary | std::ios::trunc);
            if (out) out << text;
            DeleteFileA(tmp.c_str());
        }
    }

} // namespace mc::modules::config
