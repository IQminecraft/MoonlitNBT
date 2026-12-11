#pragma once
//
// Moonlit Client - HUD: the watermark and the ArrayList
// -----------------------------------------------------
// Two independent pieces of HUD, drawn through the game's own UI renderer:
//
//   * the WATERMARK ("MOONLITNBT vX.Y.Z", top-left). This replaces the old
//     separate layered window with a PNG logo (brand.cpp), which followed the
//     foreground window onto other applications. It is drawn from onRenderPost,
//     which is only reached from InGamePlayScreen::render, so it appears in the
//     in-game HUD and NOT on the main menu / loading screens.
//     It is drawn BEFORE the `showArrayList_` gate, so turning the ArrayList off
//     keeps the watermark.
//
//   * the ARRAYLIST (names of enabled modules, right-aligned), which stays
//     behind the "Show ArrayList" setting.
//
// The watermark belongs to this module: disabling HUD in the ClickGui removes
// it as well. That is deliberate -- HUD is enabled at startup, and one switch
// for "the client's own overlay text" is easier to reason about than a second
// hidden toggle.
//
#include "module.hpp"

namespace mc::modules {

    class HudModule : public IModule {
    public:
        HudModule();
        ~HudModule() override = default;

        void onRenderPost() override;

        static HudModule* instance();

    private:
        void drawWatermark();
        void drawArrayList();
        bool showArrayList_{true};
    };

} // namespace mc::modules
