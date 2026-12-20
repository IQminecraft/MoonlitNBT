#pragma once
//
// Moonlit Client - HUD editor
// ---------------------------
// Drag the HUD elements (watermark / ArrayList) to where they should
// sit. Opened from the Visual category in the ClickGui; while it is
// open the other windows close and the cursor is released (the render
// bridge treats it like the ClickGui). Positions are HUD settings, so
// they persist through MoonlitConfig.txt like everything else.
// Esc closes the editor.
//
#include "module.hpp"

namespace mc::modules {

    class HudEditor : public IModule {
    public:
        HudEditor();
        ~HudEditor() override = default;

        void onEnable() override;
        void onDisable() override;
        void onRenderPost() override;

        static HudEditor* instance();
        [[nodiscard]] bool isOpen() const noexcept { return enabled(); }

        // Esc closes. Called by the render bridge before module keybinds.
        bool handleKey(int vk);

    private:
        // -1 = not dragging, 0 = watermark, 1 = ArrayList.
        int   dragTarget_{-1};
        float dragOffsetX_{0.0f};
        float dragOffsetY_{0.0f};
    };

} // namespace mc::modules
