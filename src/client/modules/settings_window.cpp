//
// Moonlit Client - main-menu settings window implementation
//
// Sidebar + module list + detail page (see header). Immediate mode:
// input is handled inline while drawing, so a click lands on exactly
// the rectangle drawn this frame. render(handleInput=false) is the
// bridge's draw-only re-queue and must not consume input or advance
// state.
//
#include "settings_window.hpp"

#include "../../core/log.hpp"
#include "../draw/render_bridge.hpp"
#include "clickgui.hpp"

#include <windows.h>

#include <algorithm>

namespace mc::modules {
    namespace {
        constexpr float kPanelW   = 540.0f;
        constexpr float kSidebarW = 112.0f;
        constexpr float kTitleH   = 24.0f;
        constexpr float kFooterH  = 18.0f;
        constexpr float kCatRowH  = 28.0f;
        constexpr float kRowH     = 26.0f;
        constexpr float kDetailHeadH = 30.0f;
        constexpr float kSettingH = 17.0f;
        constexpr float kPad      = 8.0f;
        constexpr float kTextSize = 10.0f;
        constexpr float kPillW    = 64.0f;

        // Charcoal panel, green accent (the ClickGui keeps its blue).
        constexpr draw::Color kPanel    = draw::Color::rgba(0x101418F2);
        constexpr draw::Color kSidebar  = draw::Color::rgba(0x0C1014F5);
        constexpr draw::Color kTitle    = draw::Color::rgba(0x1D2B22F5);
        constexpr draw::Color kBorder   = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kAccent   = draw::Color::rgba(0x6FCF97FF);
        constexpr draw::Color kCatSel   = draw::Color::rgba(0x22392CF0);
        constexpr draw::Color kRow      = draw::Color::rgba(0x1A2028CC);
        constexpr draw::Color kRowHover = draw::Color::rgba(0x26313EF0);
        constexpr draw::Color kText     = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kTextDim  = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kEnabled  = draw::Color::rgba(0x8CE99AFF);
        constexpr draw::Color kPillOn   = draw::Color::rgba(0x2E7D4FF2);
        constexpr draw::Color kPillOff  = draw::Color::rgba(0x2A313CE8);
        // World-required module on the main menu: grey, toggle refused.
        constexpr draw::Color kUnavailable    = draw::Color::rgba(0x5A6270FF);
        constexpr draw::Color kRowUnavailable = draw::Color::rgba(0x14161C99);

        [[nodiscard]] float alphaOf(float frames) {
            return std::clamp(frames / 6.0f, 0.0f, 1.0f);
        }
        [[nodiscard]] draw::Color fade(draw::Color c, float a) {
            return c.withAlpha(c.a * a);
        }
        [[nodiscard]] bool intersects(float y, float h, const draw::Rect& view) {
            return y + h > view.y && y < view.bottom();
        }
        [[nodiscard]] bool categoryHasModules(Category c) {
            return !ModuleMgr::get().inCategory(c).empty();
        }
    } // namespace

    SettingsWindow& SettingsWindow::instance() {
        static SettingsWindow window;
        return window;
    }

    void SettingsWindow::openDetail(IModule* module) {
        if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
        detail_ = module;
        scroll_ = 0.0f;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
    }

    void SettingsWindow::closeDetail() {
        if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
        detail_ = nullptr;
        scroll_ = 0.0f;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
    }

    void SettingsWindow::setOpen(bool open) {
        if (open_ == open) return;
        open_ = open;
        if (!open) gameinput::clearBlockedRect();
        openFrames_ = 0.0f;
        dragging_ = false;
        if (!open) {
            if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
            listeningKey_ = false;
            keybindTarget_ = nullptr;
        }
        log::info("settings: 設定ウィンドウを{}ました", open ? "開き" : "閉じ");
    }

    bool SettingsWindow::handleKey(int vk) {
        if (!open_) return false;
        // A focused text field (FlatLayers count / block id) owns the
        // keyboard: Esc/Enter leave the field, they do not navigate.
        if (detail_ && detail_->textEditing() && detail_->handleKey(vk)) {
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
            if (detail_) closeDetail();
            else setOpen(false);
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
        if (detail_) {
            float h = kPad + kDetailHeadH;
            if (!detail_->description().empty()) h += 15.0f;
            h += kSettingH * static_cast<float>(detail_->settings().size());
            h += detail_->customSettingsHeight();
            return h + kPad;
        }
        const auto modules = ModuleMgr::get().inCategory(category_);
        return kPad * 2 + kRowH * static_cast<float>(modules.size());
    }

    void SettingsWindow::render(bool handleInput) {
        if (!open_) return;
        const auto& in = gameinput::state();
        if (handleInput) openFrames_ = std::min(openFrames_ + 1.0f, 8.0f);
        const float a = alphaOf(openFrames_);
        const auto vs = draw::virtualScreen();

        // Any click while a text field is focused first commits the
        // edit and drops focus (the click itself is NOT consumed, so
        // the button under it still works). Without this, typing a
        // FlatLayers count left the keyboard captured and other
        // buttons/keys looked dead until Esc/Enter. Clicking the
        // field itself re-focuses it later in this same frame.
        if (handleInput && detail_ && detail_->textEditing() &&
            (gameinput::leftClickAvailable() ||
             gameinput::rightClickAvailable())) {
            detail_->commitTextEdit();
        }

        if (!categoryHasModules(category_)) {
            for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
                if (categoryHasModules(static_cast<Category>(i))) {
                    category_ = static_cast<Category>(i);
                    break;
                }
            }
        }

        const float panelW = vs.w > 0.0f
                                 ? std::clamp(vs.w - 16.0f, 340.0f, kPanelW)
                                 : kPanelW;
        const float bodyH = contentHeight();
        float sidebarH = kPad * 2;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            if (categoryHasModules(static_cast<Category>(i)))
                sidebarH += kCatRowH;
        }
        const float wantH =
            kTitleH + std::max(bodyH, sidebarH) + kFooterH;
        const float maxPanelH =
            vs.h > 0.0f ? std::max(160.0f, vs.h - 16.0f) : wantH;
        const float panelH = std::min(wantH, maxPanelH);
        const float viewH = panelH - kTitleH - kFooterH;

        if (!initialised_) {
            x_ = vs.w > 0.0f ? (vs.w - panelW) * 0.5f : 24.0f;
            y_ = vs.h > 0.0f ? std::max(8.0f, (vs.h - panelH) * 0.5f) : 24.0f;
            initialised_ = true;
        }
        if (vs.w > 0.0f) x_ = std::clamp(x_, 0.0f, std::max(0.0f, vs.w - panelW));
        if (vs.h > 0.0f) y_ = std::clamp(y_, 0.0f, std::max(0.0f, vs.h - panelH));

        draw::Rect panel{x_, y_, panelW, panelH};
        gameinput::setBlockedRect(panel.x, panel.y, panel.w, panel.h);
        const draw::Rect title{x_, y_, panelW, kTitleH};
        const draw::Rect closeBtn{panel.right() - kTitleH, y_, kTitleH, kTitleH};

        const float maxScroll = std::max(0.0f, bodyH - viewH);
        if (handleInput && panel.contains(in.mouseX, in.mouseY) &&
            maxScroll > 0.0f) {
            const float wheel = gameinput::wheelAvailable();
            if (wheel != 0.0f) {
                gameinput::consumeWheel();
                scroll_ = std::clamp(scroll_ - wheel * kRowH, 0.0f, maxScroll);
            }
        }
        scroll_ = std::clamp(scroll_, 0.0f, maxScroll);

        // Chrome input first, so title/close clicks cannot also land
        // on a row underneath in the same frame.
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
            if (vs.w > 0.0f) x_ = std::clamp(x_, 0.0f, std::max(0.0f, vs.w - panelW));
            if (vs.h > 0.0f) y_ = std::clamp(y_, 0.0f, std::max(0.0f, vs.h - panelH));
            panel = draw::Rect{x_, y_, panelW, panelH};
            gameinput::setBlockedRect(panel.x, panel.y, panel.w, panel.h);
        }
        if (handleInput && !in.leftDown) dragging_ = false;

        // ---- chrome
        draw::fillRect(panel, fade(kPanel, a));
        draw::strokeRect(panel, fade(kBorder, a), 1.0f);
        draw::fillRect(draw::Rect{panel.x, panel.y, panelW, kTitleH},
                       fade(kTitle, a));
        draw::fillRect(
            draw::Rect{panel.x, panel.y + kTitleH - 1.0f, panelW, 1.0f},
            fade(kAccent, a));
        draw::text(draw::Rect{panel.x + kPad + 2.0f, panel.y,
                              panelW - kTitleH, kTitleH},
                   detail_ ? "Moonlit 設定  /  " + detail_->name()
                           : std::string("Moonlit 設定"),
                   fade(kText, a), 11.0f, draw::Align::Left, false);
        const draw::Rect drawnClose{panel.right() - kTitleH, panel.y,
                                    kTitleH, kTitleH};
        if (drawnClose.contains(in.mouseX, in.mouseY))
            draw::fillRect(drawnClose, fade(kRowHover, a));
        draw::text(drawnClose, "x", fade(kTextDim, a), 11.0f,
                   draw::Align::Center, false);

        const draw::Rect body{panel.x, panel.y + kTitleH, panelW, viewH};
        drawSidebar(body, in, handleInput, a);
        const draw::Rect pane{panel.x + kSidebarW, body.y,
                              panelW - kSidebarW, viewH};
        if (detail_) drawDetail(pane, in, handleInput, a);
        else drawModuleList(pane, in, handleInput, a);

        // Footer (filled after the body so scrolled content that
        // overflows the viewport is covered, not painted over it).
        const draw::Rect footer{panel.x, panel.bottom() - kFooterH,
                                panelW, kFooterH};
        draw::fillRect(footer, fade(kTitle, a));
        draw::text(draw::Rect{footer.x + kPad + 2.0f, footer.y,
                              panelW - kPad * 2, kFooterH},
                   detail_ ? "Esc: 戻る   右クリック: 値を戻す"
                           : "モジュール名: 詳細   ON/off: 切替   Esc: 閉じる",
                   fade(kTextDim, a), 8.5f, draw::Align::Left, false);
        if (maxScroll > 0.0f && bodyH > 0.0f) {
            const float thumbH = std::max(16.0f, viewH * viewH / bodyH);
            const float thumbY =
                body.y + (viewH - thumbH) * (scroll_ / maxScroll);
            draw::fillRect(
                draw::Rect{panel.right() - 4.0f, thumbY, 3.0f, thumbH},
                fade(kBorder, a));
        }
    }

    void SettingsWindow::drawSidebar(const draw::Rect& body,
                                     const gameinput::State& in,
                                     bool handleInput, float alpha) {
        const draw::Rect side{body.x, body.y, kSidebarW, body.h};
        draw::fillRect(side, fade(kSidebar, alpha));
        draw::fillRect(draw::Rect{side.right() - 1.0f, side.y, 1.0f, side.h},
                       fade(kBorder, alpha));
        float cy = side.y + kPad;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            const auto category = static_cast<Category>(i);
            if (!categoryHasModules(category)) continue;
            const draw::Rect row{side.x + 4.0f, cy, kSidebarW - 8.0f, kCatRowH - 4.0f};
            const bool selected = category == category_;
            const bool hover = row.contains(in.mouseX, in.mouseY);
            if (selected || hover)
                draw::fillRect(row, fade(selected ? kCatSel : kRowHover, alpha));
            if (selected)
                draw::fillRect(draw::Rect{row.x, row.y, 3.0f, row.h},
                               fade(kAccent, alpha));
            draw::text(draw::Rect{row.x + 10.0f, row.y, row.w - 12.0f, row.h},
                       categoryName(category),
                       fade(selected ? kEnabled : kText, alpha), kTextSize,
                       draw::Align::Left, false);
            if (handleInput && hover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                if (category != category_ || detail_) {
                    category_ = category;
                    closeDetail();
                }
            }
            cy += kCatRowH;
        }
    }

    bool SettingsWindow::drawPill(IModule& module, const draw::Rect& pill,
                                  const gameinput::State& in, bool handleInput,
                                  float alpha) {
        const bool unavailable =
            module.requiresWorld() && !renderbridge::inWorld();
        const bool isClickGui = &module == ClickGui::instance();
        const bool button = module.pressToOpen();
        const bool on = !button && module.enabled();
        const bool hover = pill.contains(in.mouseX, in.mouseY);
        draw::fillRect(pill,
                       fade(unavailable || isClickGui ? kRowUnavailable
                            : on                      ? kPillOn
                            : hover                   ? kRowHover
                                                      : kPillOff,
                            alpha));
        draw::strokeRect(pill, fade(kBorder, alpha), 1.0f);
        const char* label = unavailable ? "入場後"
                            : isClickGui ? "Insert"
                            : button     ? "開く"
                            : on         ? "ON"
                                         : "off";
        draw::text(pill, label,
                   fade(unavailable || isClickGui ? kUnavailable
                        : on || button            ? kText
                                                  : kTextDim,
                        alpha),
                   kTextSize, draw::Align::Center, false);
        if (handleInput && hover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            if (unavailable || isClickGui || button) {
                // Cannot run from the menu: open the detail page so
                // the settings can still be prepared. Never toggles
                // a press-to-open gate.
                if (detail_ != &module) openDetail(&module);
                if (unavailable)
                    log::info("settings: {} はワールド入場後に使用できます",
                              module.name());
            } else {
                module.toggle();
            }
            return true;
        }
        return false;
    }

    void SettingsWindow::drawModuleList(const draw::Rect& pane,
                                        const gameinput::State& in,
                                        bool handleInput, float alpha) {
        float cy = pane.y + kPad - scroll_;
        for (auto* m : ModuleMgr::get().inCategory(category_)) {
            const draw::Rect row{pane.x + kPad, cy, pane.w - kPad * 2, kRowH - 4.0f};
            if (intersects(cy, kRowH, pane)) {
                const bool unavailable =
                    m->requiresWorld() && !renderbridge::inWorld();
                const bool hover = row.contains(in.mouseX, in.mouseY) &&
                                   in.mouseY >= pane.y &&
                                   in.mouseY < pane.bottom();
                draw::fillRect(row, fade(unavailable ? kRowUnavailable
                                         : hover     ? kRowHover
                                                     : kRow,
                                         alpha));
                const bool button = m->pressToOpen();
                draw::text(draw::Rect{row.x + 8.0f, row.y,
                                      row.w - kPillW - 24.0f, row.h},
                           m->name(),
                           fade(unavailable ? kUnavailable
                                : !button && m->enabled() ? kEnabled
                                                          : kText,
                                alpha),
                           kTextSize, draw::Align::Left, false);
                draw::text(draw::Rect{row.right() - kPillW - 16.0f, row.y,
                                      12.0f, row.h},
                           ">", fade(kTextDim, alpha), kTextSize,
                           draw::Align::Center, false);
                const draw::Rect pill{row.right() - kPillW - 4.0f,
                                      row.y + 2.0f, kPillW, row.h - 4.0f};
                const bool pillClicked =
                    drawPill(*m, pill, in, handleInput && hover, alpha);
                if (!pillClicked && handleInput && hover &&
                    gameinput::leftClickAvailable()) {
                    gameinput::consumeLeftClick();
                    openDetail(m);
                }
                if (handleInput && hover && gameinput::rightClickAvailable()) {
                    gameinput::consumeRightClick();
                    openDetail(m);
                }
            }
            cy += kRowH;
        }
    }

    void SettingsWindow::drawDetail(const draw::Rect& pane,
                                    const gameinput::State& in,
                                    bool handleInput, float alpha) {
        IModule& module = *detail_;
        const bool mouseInPane = pane.contains(in.mouseX, in.mouseY);
        float cy = pane.y + kPad - scroll_;
        const float x = pane.x + kPad;
        const float width = pane.w - kPad * 2;

        // Header: back button + name + pill.
        if (intersects(cy, kDetailHeadH, pane)) {
            const draw::Rect back{x, cy + 2.0f, 62.0f, kDetailHeadH - 6.0f};
            const bool backHover = back.contains(in.mouseX, in.mouseY) &&
                                   mouseInPane;
            draw::fillRect(back, fade(backHover ? kRowHover : kRow, alpha));
            draw::strokeRect(back, fade(kBorder, alpha), 1.0f);
            draw::text(back, "< 戻る", fade(kText, alpha), kTextSize,
                       draw::Align::Center, false);
            draw::text(draw::Rect{back.right() + 8.0f, cy,
                                  width - 62.0f - kPillW - 16.0f,
                                  kDetailHeadH},
                       module.name(), fade(kEnabled, alpha), 11.5f,
                       draw::Align::Left, false);
            const draw::Rect pill{x + width - kPillW, cy + 3.0f, kPillW,
                                  kDetailHeadH - 8.0f};
            (void)drawPill(module, pill, in, handleInput && mouseInPane, alpha);
            if (handleInput && backHover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                closeDetail();
                return;
            }
        }
        cy += kDetailHeadH;

        if (!module.description().empty()) {
            if (intersects(cy, 15.0f, pane) &&
                draw::measureText(module.description(), 8.5f) <= width) {
                draw::text(draw::Rect{x, cy, width, 15.0f},
                           module.description(), fade(kTextDim, alpha), 8.5f,
                           draw::Align::Left, false);
            }
            cy += 15.0f;
        }

        float used = 0.0f;
        drawSettings(module, x, cy, width, in, &used,
                     handleInput && mouseInPane, alpha);
        cy += used;

        const float customH = module.customSettingsHeight();
        if (customH > 0.0f && intersects(cy, customH, pane)) {
            // Clicks only while the mouse is inside the pane, so a
            // scrolled-out editor button can never be hit invisibly.
            module.renderCustomSettings(x, cy, width,
                                        handleInput && mouseInPane, alpha);
        }
    }

    void SettingsWindow::drawSettings(IModule& module, float x, float y,
                                      float width, const gameinput::State& in,
                                      float* outHeight, bool handleInput,
                                      float alpha) {
        float cy = y;
        for (auto& s : module.settings()) {
            const draw::Rect row{x, cy, width, kSettingH};
            const bool hover = row.contains(in.mouseX, in.mouseY);
            if (hover) draw::fillRect(row, fade(kRowHover, alpha * 0.8f));
            draw::text(row, s.name,
                       fade(s.type == SettingType::Action ? kAccent : kTextDim,
                            alpha),
                       kTextSize, draw::Align::Left, false);
            std::string value;
            if (s.isKeybind) {
                value = (listeningKey_ && keybindTarget_ == &module)
                            ? "<press key>"
                            : gameinput::keyName(s.asInt());
            } else {
                value = s.valueText();
            }
            draw::text(row, value, fade(hover ? kAccent : kText, alpha),
                       kTextSize, draw::Align::Right, false);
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
                if (s.isKeybind) s.setInt(0);
                else s.stepDown();
            }
            cy += kSettingH;
        }
        if (outHeight) *outHeight = cy - y;
    }

} // namespace mc::modules
