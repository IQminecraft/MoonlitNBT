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

#include "../draw/draw.hpp"

namespace mc::modules {

    class HudModule : public IModule {
    public:
        HudModule();
        ~HudModule() override = default;

        void onRenderPost() override;

        static HudModule* instance();

        // ---- HUD editor support
        // Element positions are ordinary float settings, so they persist
        // through MoonlitConfig.txt. ArrayList X = 0 keeps the legacy
        // behaviour (anchored to the right edge); dragging it in the
        // editor stores an explicit position.
        [[nodiscard]] draw::Rect watermarkRect() const noexcept { return watermarkRect_; }
        [[nodiscard]] draw::Rect arrayListRect() const noexcept { return arrayListRect_; }
        [[nodiscard]] float watermarkX() const noexcept { return watermarkX_; }
        [[nodiscard]] float watermarkY() const noexcept { return watermarkY_; }
        [[nodiscard]] float arrayListX() const noexcept { return arrayListX_; }
        [[nodiscard]] float arrayListY() const noexcept { return arrayListY_; }
        // Direct assignment (no per-frame config save while dragging);
        // the editor saves once on release.
        void setWatermarkPos(float x, float y) noexcept {
            watermarkX_ = x; watermarkY_ = y;
        }
        void setArrayListPos(float x, float y) noexcept {
            arrayListX_ = x; arrayListY_ = y;
        }
        [[nodiscard]] bool showArrayList() const noexcept {
            return showArrayList_;
        }
        [[nodiscard]] float watermarkScale() const noexcept {
            return watermarkScale_;
        }
        [[nodiscard]] float arrayListScale() const noexcept {
            return arrayListScale_;
        }
        void setWatermarkScale(float s) noexcept { watermarkScale_ = s; }
        void setArrayListScale(float s) noexcept { arrayListScale_ = s; }

    private:
        // draw=false: layout/rect update only (Liquid path draws).
        void drawWatermark(bool draw = true);
        void drawArrayList(bool draw = true);
        bool  showArrayList_{true};
        float watermarkX_{4.0f};
        float watermarkY_{4.0f};
        float arrayListX_{0.0f};  // 0 = right-edge anchor (legacy)
        float arrayListY_{4.0f};
        float watermarkScale_{1.0f};
        float arrayListScale_{1.0f};
        draw::Rect watermarkRect_{};
        draw::Rect arrayListRect_{};
    };

} // namespace mc::modules
