#pragma once
//
// Moonlit Client - ClickGui (in-world, Insert)
// --------------------------------------------
// The panel (sidebar + module list + detail page, mock: Space
// she-ding-uimotuku) is the shared implementation in ui_common.hpp,
// identical to the main-menu settings window; this class only owns
// the module state and the world-mode host rules (press-to-open
// rows open their window, the ClickGui's own Insert pill closes
// the GUI, hover tooltips). The classic category-column layout is
// kept behind the "Insert UI" setting (設定UI既定 / ClickGui旧形式).
//
// The open/close state is the module's own `enabled` flag (Insert
// toggles it through the normal keybind path); the list UIs are
// SEPARATE windows and mutually exclusive with this one. Cursor
// grab/release is the render bridge's job; nothing is called here.
//
#include "ui_common.hpp"

namespace mc::modules {

    class ClickGui : public IModule {
    public:
        ClickGui();
        ~ClickGui() override = default;

        static ClickGui* instance();

        void onEnable() override;
        void onDisable() override;
        void onRenderPost() override;

        // Called by the render bridge before ModuleMgr::keyPressed for
        // every key event. Returns true when the GUI consumed it
        // (text field / keybind capture / Esc navigation).
        bool handleKey(int vk);

        [[nodiscard]] bool isOpen() const noexcept { return enabled(); }
        [[nodiscard]] bool tooltipsEnabled() const noexcept { return showTooltips_; }

        // The panel rectangle when `c` is the selected category
        // (empty otherwise), for panels that must not overlap.
        [[nodiscard]] draw::Rect windowRect(Category c) const;

        // True when the point lies inside the open panel.
        [[nodiscard]] bool hitAnyWindow(float x, float y) const;

        int  scrollForItemPanel{0};

    private:
        void layoutDefaults();
        // Press-to-open row action (open the module's own window).
        void openPressToOpen(IModule& module);
        void drawTooltip(const draw::Rect& hoveredRow, IModule& module);
        // Classic ClickGui (category columns), kept as an alternative
        // to the unified settings UI; "Insert UI" setting switches.
        void drawClassic(const gameinput::State& in, float alpha);

        uikit::PanelState state_;
        draw::Rect  panel_{};
        bool        showTooltips_{true};
        int         uiStyle_{0};  // 0 = 設定UI, 1 = ClickGui (classic)
        IModule*    expanded_{};  // classic: settings-expanded module
        IModule*    hovered_{};
        draw::Rect  hoveredRow_{};
        float       cursorX_{0.0f};
        float       cursorY_{0.0f};
        bool        cursorVisible_{false};
    };

} // namespace mc::modules
