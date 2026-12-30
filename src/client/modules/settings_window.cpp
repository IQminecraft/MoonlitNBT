//
// Moonlit Client - main-menu settings window implementation
//
// Liquid is the only UI (2026-12-30): this shell owns open/close
// state only. The old panel (ui_common renderPanel) stays in the
// tree but is never called; the Liquid panel is fed by
// liquidhost::menuSettingsFrame from the render bridge, including
// search, close button, and per-module setting editing.
//
#include "settings_window.hpp"

#include "../../core/log.hpp"
#include "../draw/liquid/liquid_host.hpp"
#include "clickgui.hpp"

#include <windows.h>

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
        legacyDetail_ = false;
        if (!open) state_.resetCapture();
        log::info("settings: 設定ウィンドウを{}ました", open ? "開き" : "閉じ");
    }

    void SettingsWindow::openLegacyDetail(IModule* module) {
        // Retired: setting editing lives in the Liquid detail view.
        (void)module;
    }

    bool SettingsWindow::handleKey(int vk) {
        if (!open_) return false;
        // Search typing / keybind capture / FlatLayers text edit /
        // Esc detail->list / Esc+Insert close (close request is
        // consumed by the bridge, which owns this window).
        return liquidhost::handleKey(vk, true);
    }

    void SettingsWindow::render(bool handleInput) {
        // Retired old panel: never drawn. Liquid draws in Present.
        (void)handleInput;
    }

} // namespace mc::modules
