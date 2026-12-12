#pragma once
//
// Moonlit Client - ClickGui (Horion style)
// ----------------------------------------
// One window per category (Combat / Visual / Movement / Player / World / Misc).
// Title bar drags the window, rows toggle modules through setEnabled (so
// onEnable/onDisable run), an expanded row edits the module's settings.
//
// The panel is drawn through DrawUtils only. The open/close state is the
// module's own `enabled` flag (Insert toggles it through the normal keybind
// path); the Items UI is a SEPARATE window and the two are mutually exclusive.
//
// Cursor grab/release
// -------------------
// Horion calls IMinecraftGame::grabMouse / releaseMouse in onEnable/onDisable.
// The slots are verified at runtime in the render bridge (280/281 on
// retail/Preview, 311/312 on Education) and the ClientInstance is identified
// by its primary vtable (slot 13 is the LocalPlayer getter, not GuiData).
// They are called only on a transition. Nothing is called here: this module
// merely changes its `enabled` flag, and `renderbridge::cursorReleased()` tells
// it whether the OS cursor is actually visible (the fallback crosshair is
// drawn only when it is not).
//
#include "module.hpp"

#include "../draw/draw.hpp"
#include "../draw/input.hpp"

namespace mc::modules {

    class ClickGui : public IModule {
    public:
        ClickGui();
        ~ClickGui() override = default;

        static ClickGui* instance();

        void onEnable() override;
        void onDisable() override;
        void onRenderPost() override;

        // Called by the render bridge before ModuleMgr::keyPressed for every
        // key event. Returns true when the GUI consumed it (keybind capture).
        bool handleKey(int vk);

        [[nodiscard]] bool isOpen() const noexcept { return enabled(); }
        [[nodiscard]] bool tooltipsEnabled() const noexcept { return showTooltips_; }

        // The rectangle of a category window, for panels that must not overlap.
        [[nodiscard]] draw::Rect windowRect(Category c) const;

        // True when the point lies inside any open ClickGui window.
        [[nodiscard]] bool hitAnyWindow(float x, float y) const;

        int  scrollForItemPanel{0};

    private:
        struct WindowState {
            float x{30.0f};
            float y{30.0f};
            bool  collapsed{false};
            bool  initialised{false};
        };

        void layoutDefaults();
        void drawWindow(Category category, const gameinput::State& in);
        void drawModuleRow(IModule& module, const draw::Rect& row, const gameinput::State& in);
        void drawSettings(IModule& module, float x, float y, float width,
                          const gameinput::State& in, float* outHeight);
        void drawTooltip(const draw::Rect& hoveredRow, IModule& module);

        WindowState windows_[static_cast<int>(Category::Count)];
        IModule*    expanded_{};
        int         dragCategory_{-1};
        float       dragOffsetX_{0.0f};
        float       dragOffsetY_{0.0f};
        bool        listeningKey_{false};
        IModule*    keybindTarget_{};
        float       openFrames_{0.0f};
        bool        showTooltips_{true};
        IModule*    hovered_{};
        draw::Rect  hoveredRow_{};
        float       cursorX_{0.0f};
        float       cursorY_{0.0f};
        bool        cursorVisible_{false};
    };

} // namespace mc::modules
