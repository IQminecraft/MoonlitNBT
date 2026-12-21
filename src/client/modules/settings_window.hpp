#pragma once
//
// Moonlit Client - main-menu settings window
// ------------------------------------------
// The window the "Moonlit 設定" button on the main menu opens. It is NOT
// the ClickGui: the ClickGui is the in-world (Insert) UI, while this is
// a single centred panel for setting modules up before entering a
// world. The two never show at the same time -- the render bridge
// closes the ClickGui when the menu frame runs, and closes this window
// when a world scene renders.
//
// Layout (2026-12-21 refresh, shared with the ClickGui): a category
// sidebar on the left (Visual / World / Misc -- empty categories are
// omitted), the selected category's module list on the right, and a
// detail page per module (click a module name; "< 戻る" or Esc goes
// back). The ON/off pill on each row toggles without leaving the list;
// press-to-open rows show "開く" instead of ON/off, and a
// world-required module is greyed out here (its detail page still
// opens so its settings can be prepared before entering a world).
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
        // keybinds). A focused text field owns the keyboard first;
        // then keybind capture; Esc goes detail -> list -> close;
        // the ClickGui keybind (Insert) closes the window.
        bool handleKey(int vk);

    private:
        SettingsWindow() = default;

        // Right-pane content height (list or detail), for panel sizing
        // and scrolling.
        [[nodiscard]] float contentHeight() const;
        void drawSidebar(const draw::Rect& body, const gameinput::State& in,
                         bool handleInput, float alpha);
        void drawModuleList(const draw::Rect& pane, const gameinput::State& in,
                            bool handleInput, float alpha);
        void drawDetail(const draw::Rect& pane, const gameinput::State& in,
                        bool handleInput, float alpha);
        // ON/off (or 開く / unavailable) pill; returns true when a click
        // on it was consumed. `menu` = main-menu rules (ClickGui row
        // cannot toggle here).
        bool drawPill(IModule& module, const draw::Rect& pill,
                      const gameinput::State& in, bool handleInput,
                      float alpha);
        void drawSettings(IModule& module, float x, float y, float width,
                          const gameinput::State& in, float* outHeight,
                          bool handleInput, float alpha);
        void openDetail(IModule* module);
        void closeDetail();

        bool     open_{false};
        bool     initialised_{false};
        float    x_{0.0f};
        float    y_{0.0f};
        float    scroll_{0.0f};
        bool     dragging_{false};
        float    dragOffsetX_{0.0f};
        float    dragOffsetY_{0.0f};
        Category category_{Category::Visual};
        IModule* detail_{};  // nullptr = module list
        bool     listeningKey_{false};
        IModule* keybindTarget_{};
        std::string listeningBind_;  // .bind name being captured
        float    openFrames_{0.0f};
    };

} // namespace mc::modules
