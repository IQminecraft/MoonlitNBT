#pragma once
//
// Moonlit NBT Client - logging
//
#include <format>
#include <string>
#include <string_view>

namespace mc::log {

    enum class Level { Trace, Info, Warn, Error };

    // Opens the log file next to the game executable (or in %TEMP% as fallback).
    void init(std::wstring_view fileName = L"MoonlitNBT.log");
    void shutdown();

    void write(Level level, std::string_view message);

    template <typename... Args>
    void trace(std::format_string<Args...> fmt, Args&&... args) {
        write(Level::Trace, std::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void info(std::format_string<Args...> fmt, Args&&... args) {
        write(Level::Info, std::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void warn(std::format_string<Args...> fmt, Args&&... args) {
        write(Level::Warn, std::format(fmt, std::forward<Args>(args)...));
    }

    template <typename... Args>
    void error(std::format_string<Args...> fmt, Args&&... args) {
        write(Level::Error, std::format(fmt, std::forward<Args>(args)...));
    }

    // Full path of the active log file (empty when logging is disabled).
    const std::wstring& path();

} // namespace mc::log
