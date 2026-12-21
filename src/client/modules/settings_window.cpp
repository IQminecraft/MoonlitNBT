//
// Moonlit Client - main-menu settings window implementation
//
// Thin shell over the shared panel in ui_common.hpp (see header).
//
#include "settings_window.hpp"

#include "../../core/log.hpp"
#include "clickgui.hpp"

#include <windows.h>

#include <algorithm>

namespace mc::modules {

    SettingsWindow& SettingsWindow::instance() {
        static SettingsWindow window;
        return window;
    }

    void SettingsWindow::setOpen(bool open) {
        if (open_ == open) return;
        open_ = open;
        if (!open) gameinput::clearBlockedRect();
        state_.openFrames = 0.0f;
        state_.dragging = false;
        if (!open) state_.resetCapture();
        log::info("settings: 設定ウィンドウを{}ました", open ? "開き" : "閉じ");
    }

    bool SettingsWindow::handleKey(int vk) {
        if (!open_) return false;
        uikit::PanelHost host;
        host.mode = uikit::PanelMode::Menu;
        host.self = ClickGui::instance();
        host.ctx = this;
        host.onClose = [](void* ctx) {
            static_cast<SettingsWindow*>(ctx)->setOpen(false);
        };
        host.logTag = "settings";
        if (uikit::handlePanelKey(state_, host, vk)) return true;
        // Insert (the ClickGui keybind) closes this window on the menu
        // instead of toggling the ClickGui open behind it.
        if (auto* gui = ClickGui::instance();
            gui && gui->keybind() != 0 && vk == gui->keybind()) {
            setOpen(false);
            return true;
        }
        return false;
    }

    void SettingsWindow::render(bool handleInput) {
        if (!open_) return;
        if (handleInput)
            state_.openFrames = std::min(state_.openFrames + 1.0f, 8.0f);
        uikit::PanelHost host;
        host.mode = uikit::PanelMode::Menu;
        host.self = ClickGui::instance();
        host.ctx = this;
        host.onClose = [](void* ctx) {
            static_cast<SettingsWindow*>(ctx)->setOpen(false);
        };
        host.setBlockedRect = true;
        host.minPanelH = 160.0f;
        host.centerInitial = true;
        host.logTag = "settings";
        (void)uikit::renderPanel(state_, host, handleInput,
                              uikit::alphaOf(state_.openFrames));
    }

} // namespace mc::modules
