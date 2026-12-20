#pragma once
//
// Moonlit Client - Code Builder UI pack supply (retail)
// ------------------------------------------------------
// Installs the embedded code.code_screen resource pack
// (codebuilder_pack.hpp) into the retail game's data folder and
// registers its header UUID in global_resource_packs.json, following
// the same materialize + contents.json + global-entry pattern as the
// Education pack (education.cpp), but with retail data-folder
// resolution instead of the Education package family:
//
//   1. LeviLauncher instance: <exe dir>\Minecraft Bedrock\Users\...
//      (verified 2026-12-19: the 1.26.71.01 instance's
//      Users\<id>\games\com.mojang\minecraftpe\options.txt was written
//      by the crashing session, while %APPDATA% and the UWP package
//      folder were stale/absent)
//   2. Standard GDK install: %APPDATA%\Minecraft Bedrock\Users\...
//   3. Legacy UWP: %LOCALAPPDATA%\Packages\Microsoft.MinecraftUWP_
//      8wekyb3d8bbwe\LocalState\games\com.mojang
//
// In the GDK layouts (1/2) the pack folder lives under
// Users\Shared\games\com.mojang\resource_packs and the global entry in
// each Users\<id>\games\com.mojang\minecraftpe\global_resource_
// packs.json (verified against the existing
// MinecraftE pack in %APPDATA%: pack under Shared, UUID entry in the
// per-user file). In the UWP layout both live under the one com.mojang.
//
// The pack is applied on the next game start; there is no runtime pack
// reload. ensureInstalled() is idempotent: a healthy install is not
// touched, a broken one is repaired, and other global-pack entries are
// preserved (a global file that does not look like a JSON array is
// left alone and reported, never overwritten).
//
#include <string>

namespace mc::cbpack {

    enum class InstallState {
        // Pack + global entry were already exactly as embedded when
        // first checked this session: nothing was written, and the
        // definition should already be loaded by this game process.
        AlreadyInstalled,
        // Written (first install or repair) during this session. The
        // definition only takes effect after a game restart.
        InstalledNeedsRestart,
        // Could not install; `detail` says why.
        Failed,
    };

    struct InstallResult {
        InstallState state{InstallState::Failed};
        // Human-readable (Japanese) detail for log/toast: the resolved
        // pack folder on success, the reason on failure.
        std::string detail;
        // True when this call actually wrote something.
        bool wrote{false};
    };

    // Materialize + register the pack if needed. Safe to call
    // repeatedly (CodeBuilder ON and every Open Code Builder press);
    // after a successful install in this session it short-circuits.
    InstallResult ensureInstalled();

    // Session state for warning text: true once ensureInstalled() has
    // written the pack during this process, i.e. a null UI root is
    // expected until the game restarts.
    [[nodiscard]] bool installedThisSession();

} // namespace mc::cbpack
