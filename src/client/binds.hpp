#pragma once
//
// Moonlit Client - `.bind <module> <key>` table
// ---------------------------------------------
// Header-only on purpose: the command parser (commands.cpp) is linked into the
// test executables WITHOUT the module system, so the table and the key-name parser
// must not pull in hotkeys.cpp / ModuleMgr.
//
// Persisted in MoonlitConfig.txt [Binds] (name=vk) via the
// onChanged hook the config loader installs; restored at inject.
// `poll` only OBSERVES the keyboard; the toggle is requested here and applied on
// the render thread (`hotkeys::applyPendingBinds`), because module state is read
// there.
//
#include <cstdint>
#include <functional>
#include <cstdlib>
#include <cctype>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace mc::binds {

    struct Entry {
        std::string module;
        int         vk{};
        bool        prev{};
    };

    struct Table {
        std::mutex           mutex;
        std::vector<Entry>   entries;
        std::string          pending;   // module requested to toggle
        // Persistence hook (MoonlitConfig.txt [Binds]), installed
        // by the config loader; null in test executables.
        std::function<void()> onChanged;
    };

    inline Table& table() {
        static Table t;
        return t;
    }

    // "insert" / "f4" / "tab" / "k" / "none" -> virtual-key code.
    // 0 means "explicitly unbound", -1 means "not a key name".
    inline int parseKeyName(std::string_view name) {
        std::string key;
        key.reserve(name.size());
        for (const char c : name) {
            key.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
        static const struct {
            const char* name;
            int         vk;
        } kNames[] = {
            {"insert", 0x2D},   {"delete", 0x2E},  {"del", 0x2E},
            {"home", 0x24},     {"end", 0x23},     {"pgup", 0x21},
            {"pageup", 0x21},   {"pgdn", 0x22},    {"pagedown", 0x22},
            {"tab", 0x09},      {"space", 0x20},   {"enter", 0x0D},
            {"return", 0x0D},   {"escape", 0x1B},  {"esc", 0x1B},
            {"up", 0x26},       {"down", 0x28},    {"left", 0x25},
            {"right", 0x27},    {"shift", 0x10},   {"ctrl", 0x11},
            {"control", 0x11},  {"alt", 0x12},     {"none", 0},
            {"off", 0},
        };
        for (const auto& e : kNames) {
            if (key == e.name) return e.vk;
        }
        if (key.size() >= 2 && key[0] == 'f') {
            const int n = std::atoi(key.c_str() + 1);
            if (n >= 1 && n <= 12) return 0x70 + (n - 1);
        }
        if (key.size() == 1) {
            const char c = key[0];
            if (c >= 'a' && c <= 'z') return 'A' + (c - 'a');
            if (c >= '0' && c <= '9') return '0' + (c - '0');
        }
        return -1;
    }

    inline void setChangedCallback(std::function<void()> cb) {
        auto& t = table();
        std::scoped_lock lock(t.mutex);
        t.onChanged = std::move(cb);
    }

    // Snapshot for persistence ([Binds] name=vk).
    inline std::vector<Entry> entries() {
        auto& t = table();
        std::scoped_lock lock(t.mutex);
        return t.entries;
    }

    // Binds `module` to `vk`; vk == 0 removes the binding.
    // notify=false during config restore.
    inline void set(const std::string& module, int vk,
                    bool notify = true) {
        auto& t = table();
        std::function<void()> cb;
        {
        std::scoped_lock lock(t.mutex);
        cb = t.onChanged;
        for (auto it = t.entries.begin(); it != t.entries.end(); ++it) {
            if (it->module != module) continue;
            if (vk == 0) {
                t.entries.erase(it);
            } else {
                it->vk = vk;
                it->prev = false;
            }
            goto done;
        }
        if (vk != 0) t.entries.push_back(Entry{module, vk, false});
        }
    done:
        if (notify && cb) cb();
    }

    // Bound VK for `module`, 0 when unbound.
    inline int get(const std::string& module) {
        auto& t = table();
        std::scoped_lock lock(t.mutex);
        for (const auto& e : t.entries) {
            if (e.module == module) return e.vk;
        }
        return 0;
    }

    inline bool has(const std::string& module) {
        auto& t = table();
        std::scoped_lock lock(t.mutex);
        for (const auto& e : t.entries) {
            if (e.module == module) return true;
        }
        return false;
    }

    inline std::string list() {
        auto& t = table();
        std::scoped_lock lock(t.mutex);
        if (t.entries.empty()) return "バインドなし";
        std::string out;
        for (const auto& e : t.entries) {
            if (!out.empty()) out += " / ";
            out += e.module + "=";
            // Printable single characters are shown as themselves, the rest as a
            // VK number, so the list stays short.
            if (e.vk >= 'A' && e.vk <= 'Z') {
                out += static_cast<char>(e.vk);
            } else if (e.vk >= '0' && e.vk <= '9') {
                out += static_cast<char>(e.vk);
            } else {
                out += std::to_string(e.vk);
            }
        }
        return out;
    }

    // Observes one poll of every bound key. `isDown` tells whether a VK is held.
    // `suppress` (text input in progress): still track prev so a key held
    // through the end of typing does not fire as a fresh press, but never
    // request a toggle.
    template <typename IsDown>
    inline void poll(IsDown&& isDown, bool suppress = false) {
        auto& t = table();
        std::scoped_lock lock(t.mutex);
        for (auto& e : t.entries) {
            const bool now = isDown(e.vk);
            if (now && !e.prev && !suppress) t.pending = e.module;
            e.prev = now;
        }
    }

    // Takes the module a bind asked to toggle (empty when nothing was requested).
    inline std::string takePending() {
        auto& t = table();
        std::scoped_lock lock(t.mutex);
        std::string name;
        name.swap(t.pending);
        return name;
    }

} // namespace mc::binds
