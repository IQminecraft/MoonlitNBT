//
// test_minhook.cpp - compile/link smoke test for the vendored MinHook.
//
// This test exists to prove ONE thing: the official MinHook C sources, built as
// plain C objects with this repo's MinGW-w64 g++ and linked into a C++23
// executable with `-static`, really are reachable from C++ through MinHook.h.
// It deliberately does not install a hook - hooking a live function from a test
// is timing/optimisation sensitive, and the linker cannot silently paper over a
// missing MH_Initialize, which is what this test is here to catch.
//
// The state machine of MinHook is checked, not just the happy path: calling
// MH_Uninitialize() before MH_Initialize() must report MH_ERROR_NOT_INITIALIZED,
// a second MH_Initialize() must report MH_ERROR_ALREADY_INITIALIZED, and a fresh
// initialize after a clean uninitialize must succeed again. If any of these were
// stubbed out, the return codes would not line up like this.
//
#include "MinHook.h"

#include <cstdio>
#include <cstring>

namespace {
    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    void checkStatus(MH_STATUS got, MH_STATUS want, const char* what) {
        if (got == want) {
            ++g_pass;
            std::printf("  ok    %s (%s)\n", what, MH_StatusToString(got));
        } else {
            ++g_fail;
            std::printf("  FAIL  %s: got %s, want %s\n",
                        what, MH_StatusToString(got), MH_StatusToString(want));
        }
    }
}

int main() {
    std::printf("== MinHook smoke test ==\n\n");

    // ---------------------------------------------------------------- 1
    std::printf("[1] uninitialize before initialize is refused\n");
    checkStatus(MH_Uninitialize(), MH_ERROR_NOT_INITIALIZED,
                "MH_Uninitialize() before init");

    // ---------------------------------------------------------------- 2
    std::printf("\n[2] MH_Initialize() succeeds\n");
    checkStatus(MH_Initialize(), MH_OK, "MH_Initialize()");

    // ---------------------------------------------------------------- 3
    std::printf("\n[3] a second MH_Initialize() is refused, not fatal\n");
    checkStatus(MH_Initialize(), MH_ERROR_ALREADY_INITIALIZED,
                "MH_Initialize() twice");

    // ---------------------------------------------------------------- 4
    std::printf("\n[4] MH_Uninitialize() succeeds\n");
    checkStatus(MH_Uninitialize(), MH_OK, "MH_Uninitialize()");

    // ---------------------------------------------------------------- 5
    std::printf("\n[5] the library can be initialized again\n");
    checkStatus(MH_Initialize(), MH_OK, "MH_Initialize() after uninit");
    checkStatus(MH_Uninitialize(), MH_OK, "MH_Uninitialize() again");

    // ---------------------------------------------------------------- 6
    std::printf("\n[6] static string table is linked too\n");
    check(MH_StatusToString(MH_OK) != nullptr &&
          std::strcmp(MH_StatusToString(MH_OK), "MH_OK") == 0,
          "MH_StatusToString(MH_OK) == \"MH_OK\"");

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
