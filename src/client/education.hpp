#pragma once
//
// Moonlit Client - Minecraft Education 1.26.34.0 direct "Play" overlay
// -------------------------------------------------------------------
// This is NOT a ClickGui module. On Education the client draws a single button
// through the game's own UI renderer while the addon is not installed. Pressing
// it embeds the resource pack under com.mojang/resource_packs and appends its
// header UUID to com.mojang/minecraftpe/global_resource_packs.json. The pack is
// applied on the next game start; no game-quit API and no runtime pack reload
// API is called.
//
// If the pack is already present (folder + global UUID), the button is hidden.
//
// The render path is the only game code used:
//
//   UIScene::render              RVA 0x7AC00D0   (signature already in sig.cpp)
//   MinecraftUIRenderContext ctor RVA 0x30B8C40  (signature already in sig.cpp)
//
// The button installs the pack; it never calls into the game's scene stack. The
// SceneStack member is still READ (and validated) as an extra identity check of
// the ClientInstance.
//
#include <cstdint>
#include <string>
#include <string_view>

namespace mc::edu {

    // Reads the executable's FileVersion and the Education UI signatures. Does
    // not touch the NBT profile: a build whose NBT table failed validation can
    // still have a working renderer, and this overlay must not depend on NBT.
    void initialize();

    // Called from the UI-context constructor detour with the ClientInstance that
    // mc::instance published as Trust::full, plus its generation. Validates the
    // SceneStack member (read-only) and remembers it; the CI identity itself is
    // not re-checked here. A generation change revalidates even when the pointer
    // is unchanged (address reuse).
    bool observeSceneStack(void* ci, std::uint64_t generation);

    // Drops the remembered SceneStack (a rejected/invalidated ClientInstance).
    void resetSceneStack();

    // True only when the executable is Education 1.26.34.0 AND every signature
    // used by the overlay resolved at the expected RVA. Unknown builds are false.
    [[nodiscard]] bool detected();

    // detected() plus a valid Education UI profile. The button is not drawn
    // before this is true.
    [[nodiscard]] bool ready();

    // Render bridge integration (game thread).
    void noteWorldFrame();                 // from InGamePlayScreen::render
    // Returns true when it fed the input bridge and began the input frame
    // (the Play button is showing), so the render bridge's menu frame must
    // reuse that state instead of beginning the frame a second time.
    bool beginUiFrame(void* screenContext); // from UIScene::render, before original
    void draw();                           // from flushText, before draw::flush
    void endUiFrame();                     // from UIScene::render, after original

    [[nodiscard]] std::string status();

    void shutdown();

} // namespace mc::edu
