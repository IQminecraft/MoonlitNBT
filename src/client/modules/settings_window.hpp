#pragma once
//
// Moonlit Client - main-menu settings window
// ------------------------------------------
// The window the "Moonlit 設定" button on the main menu opens. It is NOT
// the ClickGui: the ClickGui is the in-world (Insert) UI with one window
// per category, while this is a single centred panel for setting modules
// up before entering a world. The two never show at the same time -- the
// render bridge closes the ClickGui when the menu frame runs, and closes
// this window when a world scene renders.
//
// Rows toggle modules through setEnabled (so onEnable/onDisable run) and
// expand to the same declarative settings the ClickGui edits, including
// keybind capture. A world-required module (ItemList / EntityList) is
// greyed out here and its row refuses the toggle; its settings can still
// be expanded and edited so they are ready on world entry.
//
// Not an IModule: it must not appear as a row in either UI, and its
// open/close state is owned by the menu frame, not by a keybind toggle
// through ModuleMgr (Insert on the menu is routed here by the bridge).
//
#include "module.hpp"

#include "../draw/draw.hpp"
#include "../draw/input.hpp"

namespace mc::modules {

    class SettingsWindow {
    public:
        static SettingsWindow& instance();

        [[nodiscard]] bool isOpen() const noexcept { return open_; }
        void setOpen(bool open);
        void toggle() { setOpen(!open_); }

        // Draw + inline input, called from the menu frame while open.
        // With handleInput=false this only re-queues the panel's draw
        // commands (no clicks, drag, wheel or fade advance): the bridge
        // does that at every flushText of the menu pass so the panel is
        // re-drawn above each game screen that renders after it.
        void render(bool handleInput = true);

        // Key events while open (bridge drains them before module
        // keybinds). Consumes Esc (close), the ClickGui keybind (close,
        // so Insert toggles this window on the menu instead of opening
        // the ClickGui), and any key while a keybind capture is listening.
        bool handleKey(int vk);

    private:
        SettingsWindow() = default;

        void drawModuleRow(IModule& module, const draw::Rect& row,
                           const gameinput::State& in, bool handleInput);
        void drawSettings(IModule& module, float x, float y, float width,
                          const gameinput::State& in, float* outHeight,
                          bool handleInput);
        [[nodiscard]] float contentHeight() const;

        bool     open_{false};
        bool     initialised_{false};
        float    x_{0.0f};
        float    y_{0.0f};
        float    scroll_{0.0f};
        bool     dragging_{false};
        float    dragOffsetX_{0.0f};
        float    dragOffsetY_{0.0f};
        IModule* expanded_{};
        bool     listeningKey_{false};
        IModule* keybindTarget_{};
        float    openFrames_{0.0f};
    };

} // namespace mc::modules
