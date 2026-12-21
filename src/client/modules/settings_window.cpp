//
// Moonlit Client - main-menu settings window implementation
//
#include "settings_window.hpp"

#include "../../core/log.hpp"
#include "../draw/render_bridge.hpp"
#include "clickgui.hpp"

#include <windows.h>

#include <algorithm>

namespace mc::modules {
    namespace {
        constexpr float kPanelW   = 320.0f;
        constexpr float kTitleH   = 22.0f;
        constexpr float kSectionH = 16.0f;
        constexpr float kRowH     = 18.0f;
        constexpr float kSettingH = 15.0f;
        constexpr float kFooterH  = 16.0f;
        constexpr float kPad      = 6.0f;
        constexpr float kTextSize = 9.5f;

        // Deliberately unlike the ClickGui's blue windows: charcoal panel,
        // green accent, one centred column -- a settings dialog, not the
        // in-world category windows.
        constexpr draw::Color kPanel    = draw::Color::rgba(0x101418F2);
        constexpr draw::Color kTitle    = draw::Color::rgba(0x1D2B22F5);
        constexpr draw::Color kBorder   = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kAccent   = draw::Color::rgba(0x6FCF97FF);
        constexpr draw::Color kSection  = draw::Color::rgba(0x8CE99AFF);
        constexpr draw::Color kRow      = draw::Color::rgba(0x1A2028CC);
        constexpr draw::Color kRowHover = draw::Color::rgba(0x26313EF0);
        constexpr draw::Color kText     = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kTextDim  = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kEnabled  = draw::Color::rgba(0x8CE99AFF);
        // World-required module on the main menu: grey, toggle refused.
        constexpr draw::Color kUnavailable    = draw::Color::rgba(0x5A6270FF);
        constexpr draw::Color kRowUnavailable = draw::Color::rgba(0x14161C99);

        [[nodiscard]] float alphaOf(float frames) {
            return std::clamp(frames / 6.0f, 0.0f, 1.0f);
        }
        [[nodiscard]] draw::Color fade(draw::Color c, float a) {
            return c.withAlpha(c.a * a);
        }

        // Every module is listed. The ClickGui row is special-cased in
        // drawModuleRow: toggling it here would open the in-world UI on
        // the menu, which is exactly what this window replaces, so its
        // row only expands its settings (keybind / tooltips).
        [[nodiscard]] bool listed(const IModule&) { return true; }
    } // namespace

    SettingsWindow& SettingsWindow::instance() {
        static SettingsWindow window;
        return window;
    }

    void SettingsWindow::setOpen(bool open) {
        if (open_ == open) return;
        open_ = open;
        if (!open) gameinput::clearBlockedRect();
        openFrames_ = 0.0f;
        dragging_ = false;
        if (!open) {
            if (expanded_ && expanded_->textEditing())
                (void)expanded_->handleKey(VK_ESCAPE);
            expanded_ = nullptr;
            listeningKey_ = false;
            keybindTarget_ = nullptr;
        }
        log::info("settings: 設定ウィンドウを{}ました", open ? "開き" : "閉じ");
    }

    bool SettingsWindow::handleKey(int vk) {
        if (!open_) return false;
        // A module editor with a focused text field (FlatLayers)
        // owns the keyboard: Esc/Enter leave the field, they do not
        // close this window.
        if (expanded_ && expanded_->textEditing() &&
            expanded_->handleKey(vk)) {
            return true;
        }
        if (listeningKey_) {
            if (vk != VK_ESCAPE && keybindTarget_) {
                keybindTarget_->setKeybind(vk);
                log::info("settings: {} のキーバインドを {} に設定",
                          keybindTarget_->name(), gameinput::keyName(vk));
            }
            listeningKey_ = false;
            keybindTarget_ = nullptr;
            return true;
        }
        if (vk == VK_ESCAPE) {
            setOpen(false);
            return true;
        }
        // Insert (the ClickGui keybind) closes this window on the menu
        // instead of toggling the ClickGui open behind it.
        if (auto* gui = ClickGui::instance();
            gui && gui->keybind() != 0 && vk == gui->keybind()) {
            setOpen(false);
            return true;
        }
        return false;
    }

    float SettingsWindow::contentHeight() const {
        float h = kPad;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            bool any = false;
            for (auto* m : ModuleMgr::get().inCategory(static_cast<Category>(i))) {
                if (listed(*m)) any = true;
            }
            if (!any) continue;
            h += kSectionH;
            for (auto* m : ModuleMgr::get().inCategory(static_cast<Category>(i))) {
                if (!listed(*m)) continue;
                h += kRowH;
                if (expanded_ == m) {
                    h += kSettingH * static_cast<float>(m->settings().size()) +
                         m->customSettingsHeight() + 2.0f;
                }
            }
        }
        return h + kPad;
    }

    void SettingsWindow::render(bool handleInput) {
        if (!open_) return;
        const auto& in = gameinput::state();
        if (handleInput) openFrames_ = std::min(openFrames_ + 1.0f, 8.0f);
        const float a = alphaOf(openFrames_);
        const auto vs = draw::virtualScreen();

        const float bodyH = contentHeight();
        const float maxPanelH =
            vs.h > 0.0f ? std::max(120.0f, vs.h - 24.0f) : kTitleH + bodyH + kFooterH;
        const float panelH = std::min(kTitleH + bodyH + kFooterH, maxPanelH);
        const float viewH = panelH - kTitleH - kFooterH;

        if (!initialised_) {
            x_ = vs.w > 0.0f ? (vs.w - kPanelW) * 0.5f : 24.0f;
            y_ = vs.h > 0.0f ? std::max(8.0f, (vs.h - panelH) * 0.5f) : 24.0f;
            initialised_ = true;
        }
        // Keep the whole panel reachable after a resize / scale change.
        if (vs.w > 0.0f) x_ = std::clamp(x_, 0.0f, std::max(0.0f, vs.w - kPanelW));
        if (vs.h > 0.0f) y_ = std::clamp(y_, 0.0f, std::max(0.0f, vs.h - panelH));

        const draw::Rect panel{x_, y_, kPanelW, panelH};
        // Publish the panel rectangle so the mouse hook / window subclass
        // consume clicks inside it instead of letting them press the
        // game's menu buttons behind the panel (click-through).
        gameinput::setBlockedRect(panel.x, panel.y, panel.w, panel.h);
        const draw::Rect title{x_, y_, kPanelW, kTitleH};
        const draw::Rect closeBtn{panel.right() - kTitleH, y_, kTitleH, kTitleH};

        // Wheel scrolls the body when the expanded settings overflow it.
        const float maxScroll = std::max(0.0f, bodyH - viewH);
        if (handleInput && panel.contains(in.mouseX, in.mouseY) && maxScroll > 0.0f) {
            const float wheel = gameinput::wheelAvailable();
            if (wheel != 0.0f) {
                gameinput::consumeWheel();
                scroll_ = std::clamp(scroll_ - wheel * kRowH, 0.0f, maxScroll);
            }
        }
        scroll_ = std::clamp(scroll_, 0.0f, maxScroll);

        // ---- input first for the chrome, so a click on the title/close
        // cannot also land on a row underneath in the same frame.
        const bool closeHover = closeBtn.contains(in.mouseX, in.mouseY);
        if (handleInput && closeHover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            setOpen(false);
            return;
        }
        if (handleInput && title.contains(in.mouseX, in.mouseY) && !closeHover &&
            gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            dragging_ = true;
            dragOffsetX_ = in.mouseX - x_;
            dragOffsetY_ = in.mouseY - y_;
        }
        if (handleInput && dragging_ && in.leftDown) {
            x_ = in.mouseX - dragOffsetX_;
            y_ = in.mouseY - dragOffsetY_;
            if (vs.w > 0.0f) x_ = std::clamp(x_, 0.0f, std::max(0.0f, vs.w - kPanelW));
            if (vs.h > 0.0f) y_ = std::clamp(y_, 0.0f, std::max(0.0f, vs.h - panelH));
        }
        if (handleInput && !in.leftDown) dragging_ = false;

        // ---- panel chrome
        const draw::Rect drawnPanel{x_, y_, kPanelW, panelH};
        gameinput::setBlockedRect(drawnPanel.x, drawnPanel.y, drawnPanel.w,
                                  drawnPanel.h);
        const draw::Rect drawnTitle{x_, y_, kPanelW, kTitleH};
        const draw::Rect drawnClose{drawnPanel.right() - kTitleH, y_, kTitleH, kTitleH};
        draw::fillRect(drawnPanel, fade(kPanel, a));
        draw::strokeRect(drawnPanel, fade(kBorder, a), 1.0f);
        draw::fillRect(drawnTitle, fade(kTitle, a));
        draw::fillRect(draw::Rect{x_, y_ + kTitleH - 1.0f, kPanelW, 1.0f},
                       fade(kAccent, a));
        draw::text(draw::Rect{x_ + kPad + 2.0f, y_, kPanelW - kTitleH, kTitleH},
                   "Moonlit 設定", fade(kText, a), 11.0f, draw::Align::Left, false);
        if (drawnClose.contains(in.mouseX, in.mouseY)) {
            draw::fillRect(drawnClose, fade(kRowHover, a));
        }
        draw::text(drawnClose, "x", fade(kTextDim, a), 11.0f, draw::Align::Center,
                   false);

        // ---- body (clipped by skipping rows outside the viewport; a row
        // straddling the edge is dropped rather than painted over the
        // title/footer)
        const float bodyTop = y_ + kTitleH;
        const float bodyBottom = y_ + panelH - kFooterH;
        float cy = bodyTop + kPad - scroll_;
        const auto visible = [&](float rowY, float rowH) {
            return rowY >= bodyTop && rowY + rowH <= bodyBottom;
        };
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            const auto category = static_cast<Category>(i);
            bool any = false;
            for (auto* m : ModuleMgr::get().inCategory(category)) {
                if (listed(*m)) any = true;
            }
            if (!any) continue;
            if (visible(cy, kSectionH)) {
                draw::text(draw::Rect{x_ + kPad + 2.0f, cy, kPanelW - kPad * 2, kSectionH},
                           categoryName(category), fade(kSection, a), kTextSize,
                           draw::Align::Left, false);
            }
            cy += kSectionH;
            for (auto* m : ModuleMgr::get().inCategory(category)) {
                if (!listed(*m)) continue;
                const draw::Rect row{x_ + kPad, cy, kPanelW - kPad * 2, kRowH};
                if (visible(cy, kRowH)) drawModuleRow(*m, row, in, handleInput);
                cy += kRowH;
                if (expanded_ == m) {
                    const float settingsH =
                        kSettingH * static_cast<float>(m->settings().size());
                    const float customH = m->customSettingsHeight();
                    float used = 0.0f;
                    // Settings rows + custom editor are drawn only
                    // when fully inside the viewport; the height is
                    // accounted either way.
                    if (visible(cy, settingsH + customH)) {
                        drawSettings(*m, x_ + kPad + 10.0f, cy,
                                     kPanelW - kPad * 2 - 10.0f, in, &used,
                                     handleInput);
                        if (customH > 0.0f) {
                            m->renderCustomSettings(
                                x_ + kPad + 10.0f, cy + used,
                                kPanelW - kPad * 2 - 10.0f, handleInput, a);
                        }
                    } else {
                        used = settingsH;
                    }
                    cy += used + customH + 2.0f;
                }
            }
        }

        // Scrollbar thumb when the body overflows.
        if (maxScroll > 0.0f && bodyH > 0.0f) {
            const float trackH = viewH;
            const float thumbH = std::max(16.0f, trackH * viewH / bodyH);
            const float thumbY =
                bodyTop + (trackH - thumbH) * (scroll_ / maxScroll);
            draw::fillRect(
                draw::Rect{drawnPanel.right() - 4.0f, thumbY, 3.0f, thumbH},
                fade(kBorder, a));
        }

        draw::text(draw::Rect{x_ + kPad + 2.0f, bodyBottom, kPanelW - kPad * 2, kFooterH},
                   "左クリック: ON/OFF・開く   右クリック: 設定   Esc: 閉じる",
                   fade(kTextDim, a), 8.5f, draw::Align::Left, false);
    }

    void SettingsWindow::drawModuleRow(IModule& module, const draw::Rect& row,
                                       const gameinput::State& in,
                                       bool handleInput) {
        const float a = alphaOf(openFrames_);
        const bool hover = row.contains(in.mouseX, in.mouseY);
        // World-required modules cannot run from the menu: grey + toggle
        // refused. Settings expansion below stays available.
        const bool unavailable = module.requiresWorld() && !renderbridge::inWorld();
        const bool isClickGui = &module == ClickGui::instance();
        draw::fillRect(row, fade(unavailable ? kRowUnavailable
                                 : hover     ? kRowHover
                                             : kRow,
                                 a));
        // Press-to-open rows are buttons, not ON/OFF toggles. They all
        // require a world, so on this menu window they normally land in
        // the unavailable branch below ("ワールド入場後"); the button
        // label is for completeness if one ever does not.
        const bool button = module.pressToOpen();
        const draw::Color nameColor = unavailable ? fade(kUnavailable, a)
                                      : !button && module.enabled()
                                          ? fade(kEnabled, a)
                                          : fade(kText, a);
        draw::text(draw::Rect{row.x + 6.0f, row.y, row.w - 60.0f, row.h},
                   module.name(), nameColor, kTextSize, draw::Align::Left, false);
        if (unavailable || isClickGui) {
            draw::text(draw::Rect{row.x + 6.0f, row.y, row.w - 12.0f, row.h},
                       unavailable ? "ワールド入場後" : "ワールド内 (Insert)",
                       fade(unavailable ? kUnavailable : kTextDim, a), 8.5f,
                       draw::Align::Right, false);
        } else if (button) {
            draw::text(row, "開く", fade(kAccent, a), kTextSize,
                       draw::Align::Right, false);
        } else {
            draw::text(row, module.enabled() ? "ON" : "off",
                       fade(module.enabled() ? kAccent : kTextDim, a), kTextSize,
                       draw::Align::Right, false);
        }
        const draw::Rect expand{row.right() - 38.0f, row.y, 14.0f, row.h};
        draw::text(expand, expanded_ == &module ? "v" : ">",
                   fade(unavailable ? kUnavailable : kTextDim, a), kTextSize,
                   draw::Align::Center, false);

        if (handleInput && hover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            if (expand.contains(in.mouseX, in.mouseY) || isClickGui ||
                module.pressToOpen()) {
                // Press-to-open windows cannot open from the menu (they
                // need a world); expanding their settings is the only
                // useful click here, and it must never toggle them.
                expanded_ = (expanded_ == &module) ? nullptr : &module;
            } else if (unavailable) {
                // Swallowed: a greyed row must not toggle or let the click
                // fall through to the menu behind the panel.
                log::info("settings: {} はワールド入場後に使用できます",
                          module.name());
            } else {
                module.toggle();
            }
        }
        if (handleInput && hover && gameinput::rightClickAvailable()) {
            gameinput::consumeRightClick();
            expanded_ = (expanded_ == &module) ? nullptr : &module;
        }
    }

    void SettingsWindow::drawSettings(IModule& module, float x, float y, float width,
                                      const gameinput::State& in, float* outHeight,
                                      bool handleInput) {
        const float a = alphaOf(openFrames_);
        float cy = y;
        for (auto& s : module.settings()) {
            const draw::Rect row{x, cy, width, kSettingH};
            const bool hover = row.contains(in.mouseX, in.mouseY);
            if (hover) draw::fillRect(row, fade(kRowHover, a * 0.8f));
            draw::text(row, s.name,
                       fade(s.type == SettingType::Action ? kAccent : kTextDim, a),
                       kTextSize, draw::Align::Left, false);
            std::string value;
            if (s.isKeybind) {
                value = (listeningKey_ && keybindTarget_ == &module)
                            ? "<press key>"
                            : gameinput::keyName(s.asInt());
            } else {
                value = s.valueText();
            }
            draw::text(row, value, fade(hover ? kAccent : kText, a), kTextSize,
                       draw::Align::Right, false);
            if (handleInput && hover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                if (s.isKeybind) {
                    listeningKey_ = true;
                    keybindTarget_ = &module;
                } else {
                    s.stepUp();
                }
            }
            if (handleInput && hover && gameinput::rightClickAvailable()) {
                gameinput::consumeRightClick();
                if (s.isKeybind) {
                    s.setInt(0);
                } else {
                    s.stepDown();
                }
            }
            cy += kSettingH;
        }
        if (outHeight) *outHeight = cy - y;
    }

} // namespace mc::modules
