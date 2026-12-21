#pragma once
//
// Moonlit Client - ClickGui (in-world, Insert)
// --------------------------------------------
// Layout (2026-12-21 refresh, shared with the main-menu settings
// window): one panel with a category sidebar on the left (Visual /
// World / Misc -- empty categories are omitted), the selected
// category's module list on the right, and a detail page per module
// (click a module name; "< 戻る" or Esc goes back). The ON/off pill
// toggles without leaving the list; press-to-open rows (ItemList /
// EntityList / NbtKeys / BlockNbtKeys / HUD Editor) show "開く" and
// open their window instead of toggling. Title bar drags the panel.
//
// The open/close state is the module's own `enabled` flag (Insert
// toggles it through the normal keybind path); the list UIs are
// SEPARATE windows and mutually exclusive with this one. Cursor
// grab/release is the render bridge's job; nothing is called here.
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
        [[nodiscard]] float contentHeight() const;
        void drawSidebar(const draw::Rect& body, const gameinput::State& in,
                         float alpha);
        void drawModuleList(const draw::Rect& pane,
                            const gameinput::State& in, float alpha);
        void drawDetail(const draw::Rect& pane, const gameinput::State& in,
                        float alpha);
        // ON/off (or 開く / unavailable) pill; true when its click was
        // consumed.
        bool drawPill(IModule& module, const draw::Rect& pill,
                      const gameinput::State& in, bool handleInput,
                      float alpha);
        // Press-to-open row action (open the module's own window).
        void openPressToOpen(IModule& module);
        void drawSettings(IModule& module, float x, float y, float width,
                          const gameinput::State& in, float* outHeight,
                          bool handleInput, float alpha);
        void drawTooltip(const draw::Rect& hoveredRow, IModule& module);
        // Classic ClickGui (category columns), kept as an alternative
        // to the unified settings UI; "Insert UI" setting switches.
        void drawClassic(const gameinput::State& in, float alpha);
        void openDetail(IModule* module);
        void closeDetail();

        float       x_{40.0f};
        float       y_{40.0f};
        bool        initialised_{false};
        bool        dragging_{false};
        float       dragOffsetX_{0.0f};
        float       dragOffsetY_{0.0f};
        float       scroll_{0.0f};
        Category    category_{Category::Visual};
        IModule*    detail_{};  // nullptr = module list
        draw::Rect  panel_{};
        bool        listeningKey_{false};
        IModule*    keybindTarget_{};
        std::string listeningBind_;  // .bind name being captured
        float       openFrames_{0.0f};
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
