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
// The panel itself (sidebar + module list + detail page, mock:
// Space she-ding-uimotuku) is the shared implementation in
// ui_common.hpp, identical to the ClickGui's; this class only owns
// the open/close state and the menu-mode host rules (press-to-open
// and ClickGui rows open their detail page here, world-required
// modules are greyed 入場後, Insert closes).
//
// When the Insert UI style is Liquid and the Liquid path is drawing,
// the module list is the Liquid panel instead (drawn by the Present
// hook via liquidhost::menuSettingsFrame; render() below is then
// skipped by the bridge). Liquid has no setting-value editor yet,
// so press-to-open / ClickGui / world-required rows open the OLD
// detail page over it (legacyDetail_): Esc / sidebar returns to the
// Liquid list. That page is also how the style is switched back,
// and whenever Liquid is not drawing the whole window is the old
// panel exactly as before.
//
// Not an IModule: it must not appear as a row in either UI, and its
// open/close state is owned by the menu frame, not by a keybind toggle
// through ModuleMgr (Insert on the menu is routed here by the bridge).
//
#include "ui_common.hpp"

namespace mc::modules {

    class SettingsWindow {
    public:
        static SettingsWindow& instance();

        [[nodiscard]] bool isOpen() const noexcept { return open_; }
        void setOpen(bool open);
        void toggle() { setOpen(!open_); }

        // True while the old detail page is up over the Liquid list
        // (see header). The bridge feeds the Liquid panel only when
        // this is false.
        [[nodiscard]] bool legacyDetailActive() const noexcept {
            return false;  // old detail page retired (Liquid detail)
        }
        // Open the old detail page for `module` (Liquid menu rows
        // that cannot run from the menu).
        void openLegacyDetail(IModule* module);

        // Draw + inline input, called once per menu frame while open.
        // The recorded commands are snapshotted by the bridge and
        // replayed at every flushText of the pass (draw-only, above
        // each game screen) instead of rebuilding the panel there --
        // rebuilding cost several ~1 ms game text-measure calls per
        // flushText and made the settings feel heavy.
        // With handleInput=false this only re-queues the panel's draw
        // commands (fallback path; no clicks, drag, wheel or fade).
        void render(bool handleInput = true);

        // Key events while open (bridge drains them before module
        // keybinds). A focused text field owns the keyboard first;
        // then keybind capture; Esc goes detail -> list -> close;
        // the ClickGui keybind (Insert) closes the window.
        bool handleKey(int vk);

    private:
        SettingsWindow() = default;

        bool open_{false};
        bool legacyDetail_{false};
        uikit::PanelState state_;
    };

} // namespace mc::modules
