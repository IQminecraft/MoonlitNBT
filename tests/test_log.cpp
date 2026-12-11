//
// log_tests.cpp - regression tests for the logger.
//
// The bug this guards against: `write()` formatted the whole message through a
// single 4096-byte snprintf, so a large runtime probe report was silently
// truncated and never reached the log file. The probe found 319 objects but the
// log showed none of them.
//
#include "core/log.hpp"

#include <windows.h>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {
    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    std::string readAll(const std::wstring& path) {
        // MinGW's ifstream does not take a wide path; use the C API.
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (!f) return {};
        std::string out;
        char buf[8192];
        std::size_t n = 0;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
            out.append(buf, n);
        }
        std::fclose(f);
        return out;
    }
}

int main() {
    std::printf("== logger tests ==\n\n");

    mc::log::init(L"MoonlitLogTest.log");
    const std::wstring p = mc::log::path();
    check(!p.empty(), "log path resolved");

    // ---------------------------------------------------------------- 1
    std::printf("\n[1] short message is written\n");
    mc::log::info("short line {}", 42);
    {
        const std::string s = readAll(p);
        check(s.find("short line 42") != std::string::npos, "short message present");
    }

    // ---------------------------------------------------------------- 2
    std::printf("\n[2] a LARGE multi-line message survives intact\n");
    {
        // Build a message far larger than the old 4096-byte buffer.
        std::string big;
        for (int i = 0; i < 600; ++i) {
            big += std::format("  +{:04X}  {:02X} {:02X} {:02X} line {}\n",
                               i * 16, i & 0xFF, (i >> 8) & 0xFF, 0xCC, i);
        }
        const std::size_t expected = big.size();
        check(expected > 4096, "test payload exceeds the old buffer size");

        mc::log::write(mc::log::Level::Info, big);

        const std::string s = readAll(p);
        // The very last line must be present: that proves nothing was cut.
        check(s.find("line 599") != std::string::npos,
              "the LAST line of a large message is present");
        check(s.find("line 0\n") != std::string::npos,
              "the FIRST line of a large message is present");
        // And a middle line too.
        check(s.find("line 300") != std::string::npos,
              "a middle line of a large message is present");
    }

    // ---------------------------------------------------------------- 3
    std::printf("\n[3] embedded newlines do not break the record\n");
    {
        mc::log::info("alpha\nbeta\ngamma");
        const std::string s = readAll(p);
        check(s.find("alpha") != std::string::npos, "line 1 present");
        check(s.find("beta") != std::string::npos, "line 2 present");
        check(s.find("gamma") != std::string::npos, "line 3 present");
    }

    // ---------------------------------------------------------------- 4
    std::printf("\n[4] no double blank lines after a trailing newline\n");
    {
        const std::size_t before = readAll(p).size();
        mc::log::info("ends with newline\n");
        const std::string s = readAll(p);
        check(s.size() > before, "message appended");
        check(s.find("ends with newline\n\n") == std::string::npos,
              "no doubled newline");
    }

    // ---------------------------------------------------------------- 5
    std::printf("\n[5] empty and huge single-line messages are safe\n");
    {
        mc::log::info("");
        std::string huge(200000, 'x');
        mc::log::write(mc::log::Level::Warn, huge);
        const std::string s = readAll(p);
        check(s.size() > 200000, "200 KB message was written");
        const auto pos = s.find(std::string(1000, 'x'));
        check(pos != std::string::npos, "huge message content present");
    }

    mc::log::shutdown();

    // Tidy up.
    _wremove(p.c_str());

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
