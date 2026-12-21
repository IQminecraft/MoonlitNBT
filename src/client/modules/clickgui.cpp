//
// Moonlit Client - ClickGui implementation (immediate mode)
//
// Sidebar + module list + detail page (see header), mirroring the
// main-menu settings window with the ClickGui's blue palette.
//
#include "clickgui.hpp"

#include "../../core/log.hpp"
#include "../draw/render_bridge.hpp"
#include "blocknbtkeys_module.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "nbtkeys_module.hpp"

#include <windows.h>

#include <algorithm>

namespace mc::modules {
    namespace {
        constexpr float kPanelW   = 500.0f;
        constexpr float kSidebarW = 104.0f;
        constexpr float kTitleH   = 22.0f;
        constexpr float kFooterH  = 16.0f;
        constexpr float kCatRowH  = 26.0f;
        constexpr float kRowH     = 24.0f;
        constexpr float kDetailHeadH = 28.0f;
        constexpr float kSettingH = 16.0f;
        constexpr float kPad      = 7.0f;
        constexpr float kTextSize = 9.5f;
        constexpr float kPillW    = 58.0f;

        constexpr draw::Color kPanel      = draw::Color::rgba(0x14161CE8);
        constexpr draw::Color kSidebar    = draw::Color::rgba(0x10131AF2);
        constexpr draw::Color kTitle      = draw::Color::rgba(0x1F3A5AF2);
        constexpr draw::Color kBorder     = draw::Color::rgba(0x4A5568FF);
        constexpr draw::Color kRow        = draw::Color::rgba(0x1C202ACC);
        constexpr draw::Color kRowHover   = draw::Color::rgba(0x2A3446F0);
        constexpr draw::Color kCatSel     = draw::Color::rgba(0x24466EF0);
        constexpr draw::Color kText       = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kTextDim    = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent     = draw::Color::rgba(0x4FC3F7FF);
        constexpr draw::Color kEnabled    = draw::Color::rgba(0x8CE99AFF);
        constexpr draw::Color kPillOn     = draw::Color::rgba(0x1F6F9FF2);
        constexpr draw::Color kPillOff    = draw::Color::rgba(0x2A313CE8);
        constexpr draw::Color kUnavailable = draw::Color::rgba(0x5A6270FF);
        constexpr draw::Color kRowUnavailable = draw::Color::rgba(0x14161C99);
        constexpr draw::Color kCursor     = draw::Color::rgba(0xFFFFFFFF);

        ClickGui* g_instance = nullptr;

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

    ClickGui::ClickGui()
        : IModule("ClickGui", Category::Visual,
                  "クリック GUI。Insert で開閉、左でカテゴリ、"
                  "モジュール名で詳細、ON/off で切替。",
                  VK_INSERT) {
        setPersistEnabled(false);
        addBool("Show Tooltips", &showTooltips_,
                "モジュール行にホバーしたとき説明を表示します");
        g_instance = this;
    }

    ClickGui* ClickGui::instance() { return g_instance; }

    void ClickGui::openDetail(IModule* module) {
        if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
        detail_ = module;
        scroll_ = 0.0f;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
    }

    void ClickGui::closeDetail() {
        if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
        detail_ = nullptr;
        scroll_ = 0.0f;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
    }

    void ClickGui::onEnable() {
        openFrames_ = 0.0f;
        layoutDefaults();
        // The list windows are SEPARATE UIs, mutually exclusive with
        // this one: opening the ClickGui closes them.
        if (auto* list = ItemList::instance(); list && list->isOpen()) {
            list->requestClose();
            log::info("ClickGui: Items UI を閉じます (同時表示しない)");
        }
        if (auto* editor = HudEditor::instance(); editor && editor->isOpen()) {
            editor->setEnabled(false);
        }
        if (auto* entities = EntityList::instance(); entities && entities->isOpen()) {
            entities->requestClose();
            log::info("ClickGui: Entities UI を閉じます (同時表示しない)");
        }
        if (auto* nbtkeys = NbtKeys::instance(); nbtkeys && nbtkeys->isOpen()) {
            nbtkeys->requestClose();
            log::info("ClickGui: NbtKeys UI を閉じます (同時表示しない)");
        }
        if (auto* block = BlockNbtKeys::instance(); block && block->isOpen()) {
            block->requestClose();
            log::info("ClickGui: BlockNbtKeys UI を閉じます (同時表示しない)");
        }
        log::info("ClickGui: 開きました (カーソル解放は renderbridge が行います)");
    }

    void ClickGui::onDisable() {
        if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
        dragging_ = false;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
        hovered_ = nullptr;
        openFrames_ = 0.0f;
        log::info("ClickGui: 閉じました");
    }

    void ClickGui::layoutDefaults() {
        if (initialised_) return;
        const auto screen = draw::virtualScreen();
        x_ = screen.w > 0.0f ? std::max(8.0f, (screen.w - kPanelW) * 0.5f) : 40.0f;
        y_ = 36.0f;
        initialised_ = true;
    }

    bool ClickGui::handleKey(int vk) {
        if (!enabled()) return false;
        // A focused text field (FlatLayers detail) owns the keyboard.
        if (detail_ && detail_->textEditing() && detail_->handleKey(vk)) {
            return true;
        }
        if (listeningKey_) {
            if (vk != VK_ESCAPE && keybindTarget_) {
                keybindTarget_->setKeybind(vk);
                log::info("ClickGui: {} のキーバインドを {} に設定",
                          keybindTarget_->name(), gameinput::keyName(vk));
            }
            listeningKey_ = false;
            keybindTarget_ = nullptr;
            return true;
        }
        if (vk == VK_ESCAPE) {
            if (detail_) closeDetail();
            else setEnabled(false);
            return true;
        }
        return false;
    }

    draw::Rect ClickGui::windowRect(Category c) const {
        return c == category_ ? panel_ : draw::Rect{};
    }

    bool ClickGui::hitAnyWindow(float x, float y) const {
        return panel_.contains(x, y);
    }

    float ClickGui::contentHeight() const {
        if (detail_) {
            float h = kPad + kDetailHeadH;
            if (!detail_->description().empty()) h += 14.0f;
            h += kSettingH * static_cast<float>(detail_->settings().size());
            h += detail_->customSettingsHeight();
            return h + kPad;
        }
        const auto modules = ModuleMgr::get().inCategory(category_);
        return kPad * 2 + kRowH * static_cast<float>(modules.size());
    }

    void ClickGui::openPressToOpen(IModule& module) {
        // The list windows open their own UI (which closes this one);
        // toggling the module would only switch its feature gate off.
        module.setEnabled(true);
        if (&module == ItemList::instance()) {
            ItemList::instance()->requestOpen({});
        } else if (&module == EntityList::instance()) {
            EntityList::instance()->requestOpen({});
        } else if (&module == NbtKeys::instance()) {
            NbtKeys::instance()->requestOpen();
        } else if (&module == BlockNbtKeys::instance()) {
            BlockNbtKeys::instance()->requestOpen();
        }
        // HudEditor: enabled IS its window-open flag (onEnable closes
        // this GUI); nothing more to call.
        log::info("ClickGui: {} を開きます", module.name());
    }

    bool ClickGui::drawPill(IModule& module, const draw::Rect& pill,
                            const gameinput::State& in, bool handleInput,
                            float alpha) {
        const bool unavailable =
            module.requiresWorld() && !renderbridge::inWorld();
        const bool button = module.pressToOpen();
        const bool on = !button && module.enabled();
        const bool hover = pill.contains(in.mouseX, in.mouseY);
        draw::fillRect(pill,
                       fade(unavailable ? kRowUnavailable
                            : on        ? kPillOn
                            : hover     ? kRowHover
                                        : kPillOff,
                            alpha));
        draw::strokeRect(pill, fade(kBorder, alpha), 1.0f);
        draw::text(pill,
                   unavailable ? "入場後" : button ? "開く" : on ? "ON" : "off",
                   fade(unavailable ? kUnavailable
                        : on || button ? kText
                                       : kTextDim,
                        alpha),
                   kTextSize, draw::Align::Center, false);
        if (handleInput && hover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            if (unavailable) {
                if (detail_ != &module) openDetail(&module);
                log::info("ClickGui: {} はワールド入場後に使用できます",
                          module.name());
            } else if (button) {
                openPressToOpen(module);
            } else {
                module.toggle();
            }
            return true;
        }
        return false;
    }

    void ClickGui::drawSidebar(const draw::Rect& body,
                               const gameinput::State& in, float alpha) {
        const draw::Rect side{body.x, body.y, kSidebarW, body.h};
        draw::fillRect(side, fade(kSidebar, alpha));
        draw::fillRect(draw::Rect{side.right() - 1.0f, side.y, 1.0f, side.h},
                       fade(kBorder, alpha));
        float cy = side.y + kPad;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            const auto category = static_cast<Category>(i);
            if (!categoryHasModules(category)) continue;
            const draw::Rect row{side.x + 4.0f, cy, kSidebarW - 8.0f,
                                 kCatRowH - 4.0f};
            const bool selected = category == category_;
            const bool hover = row.contains(in.mouseX, in.mouseY);
            if (selected || hover)
                draw::fillRect(row, fade(selected ? kCatSel : kRowHover, alpha));
            if (selected)
                draw::fillRect(draw::Rect{row.x, row.y, 3.0f, row.h},
                               fade(kAccent, alpha));
            draw::text(draw::Rect{row.x + 10.0f, row.y, row.w - 12.0f, row.h},
                       categoryName(category),
                       fade(selected ? kAccent : kText, alpha), kTextSize,
                       draw::Align::Left, false);
            if (hover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                if (category != category_ || detail_) {
                    category_ = category;
                    closeDetail();
                }
            }
            cy += kCatRowH;
        }
    }

    void ClickGui::drawModuleList(const draw::Rect& pane,
                                  const gameinput::State& in, float alpha) {
        float cy = pane.y + kPad - scroll_;
        for (auto* m : ModuleMgr::get().inCategory(category_)) {
            const draw::Rect row{pane.x + kPad, cy, pane.w - kPad * 2,
                                 kRowH - 4.0f};
            if (intersects(cy, kRowH, pane)) {
                const bool unavailable =
                    m->requiresWorld() && !renderbridge::inWorld();
                const bool hover = row.contains(in.mouseX, in.mouseY) &&
                                   in.mouseY >= pane.y &&
                                   in.mouseY < pane.bottom();
                draw::fillRect(row, fade(unavailable ? kRowUnavailable
                                         : hover     ? kRowHover
                                                     : kRow,
                                         alpha * (hover ? 1.0f : 0.85f)));
                if (hover) {
                    hovered_ = m;
                    hoveredRow_ = row;
                }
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
                const bool pillClicked = drawPill(*m, pill, in, hover, alpha);
                if (!pillClicked && hover && gameinput::leftClickAvailable()) {
                    gameinput::consumeLeftClick();
                    openDetail(m);
                }
                if (hover && gameinput::rightClickAvailable()) {
                    gameinput::consumeRightClick();
                    openDetail(m);
                }
            }
            cy += kRowH;
        }
    }

    void ClickGui::drawDetail(const draw::Rect& pane,
                              const gameinput::State& in, float alpha) {
        IModule& module = *detail_;
        const bool mouseInPane = pane.contains(in.mouseX, in.mouseY);
        float cy = pane.y + kPad - scroll_;
        const float x = pane.x + kPad;
        const float width = pane.w - kPad * 2;

        if (intersects(cy, kDetailHeadH, pane)) {
            const draw::Rect back{x, cy + 2.0f, 58.0f, kDetailHeadH - 6.0f};
            const bool backHover = back.contains(in.mouseX, in.mouseY) &&
                                   mouseInPane;
            draw::fillRect(back, fade(backHover ? kRowHover : kRow, alpha));
            draw::strokeRect(back, fade(kBorder, alpha), 1.0f);
            draw::text(back, "< 戻る", fade(kText, alpha), kTextSize,
                       draw::Align::Center, false);
            draw::text(draw::Rect{back.right() + 8.0f, cy,
                                  width - 58.0f - kPillW - 16.0f,
                                  kDetailHeadH},
                       module.name(), fade(kAccent, alpha), 11.0f,
                       draw::Align::Left, false);
            const draw::Rect pill{x + width - kPillW, cy + 3.0f, kPillW,
                                  kDetailHeadH - 8.0f};
            (void)drawPill(module, pill, in, mouseInPane, alpha);
            if (!enabled()) return;  // pill toggled the ClickGui itself off
            if (backHover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                closeDetail();
                return;
            }
        }
        cy += kDetailHeadH;

        if (!module.description().empty()) {
            if (intersects(cy, 14.0f, pane) &&
                draw::measureText(module.description(), 8.5f) <= width) {
                draw::text(draw::Rect{x, cy, width, 14.0f},
                           module.description(), fade(kTextDim, alpha), 8.5f,
                           draw::Align::Left, false);
            }
            cy += 14.0f;
        }

        float used = 0.0f;
        drawSettings(module, x, cy, width, in, &used, mouseInPane, alpha);
        cy += used;

        const float customH = module.customSettingsHeight();
        if (customH > 0.0f && intersects(cy, customH, pane)) {
            module.renderCustomSettings(x, cy, width, mouseInPane, alpha);
        }
    }

    void ClickGui::drawSettings(IModule& module, float x, float y, float width,
                                const gameinput::State& in, float* outHeight,
                                bool handleInput, float alpha) {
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

    void ClickGui::drawTooltip(const draw::Rect& hoveredRow, IModule& module) {
        const float a = alphaOf(openFrames_);
        std::string desc = module.description();
        if (module.requiresWorld() && !renderbridge::inWorld()) {
            if (!desc.empty()) desc += " ";
            desc += "(ワールド入場後に使用できます)";
        }
        if (desc.empty()) return;
        const float pad = 5.0f;
        const float w = draw::measureText(desc, kTextSize) + pad * 2.0f;
        const float h = draw::lineHeight(kTextSize) + pad * 2.0f;
        const auto vs = draw::virtualScreen();
        float x = std::min(cursorX_ + 12.0f, std::max(0.0f, vs.w - w - 2.0f));
        float y = hoveredRow.bottom() + 2.0f;
        if (y + h > vs.h) y = hoveredRow.y - h - 2.0f;
        draw::fillRect(draw::Rect{x, y, w, h},
                       fade(draw::Color::rgba(0x0A0C10F2), a));
        draw::strokeRect(draw::Rect{x, y, w, h}, fade(kBorder, a), 1.0f);
        draw::text(draw::Rect{x + pad, y + pad, w - pad * 2, h - pad * 2},
                   desc, fade(kText, a), kTextSize, draw::Align::Left, false);
    }

    void ClickGui::onRenderPost() {
        if (!enabled()) return;
        const auto& in = gameinput::state();
        openFrames_ = std::min(openFrames_ + 1.0f, 8.0f);
        cursorX_ = in.mouseX;
        cursorY_ = in.mouseY;
        cursorVisible_ = in.valid;
        hovered_ = nullptr;
        layoutDefaults();

        // Commit a focused text field on any click before handling it
        // (same fix as the settings window): the click still reaches
        // the button under it, and the keyboard is never left captured
        // by a stale field.
        if (detail_ && detail_->textEditing() &&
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

        const auto vs = draw::virtualScreen();
        const float panelW = vs.w > 0.0f
                                 ? std::clamp(vs.w - 16.0f, 340.0f, kPanelW)
                                 : kPanelW;
        const float bodyH = contentHeight();
        float sidebarH = kPad * 2;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            if (categoryHasModules(static_cast<Category>(i)))
                sidebarH += kCatRowH;
        }
        const float wantH = kTitleH + std::max(bodyH, sidebarH) + kFooterH;
        const float maxPanelH =
            vs.h > 0.0f ? std::max(150.0f, vs.h - 16.0f) : wantH;
        const float panelH = std::min(wantH, maxPanelH);
        const float viewH = panelH - kTitleH - kFooterH;
        if (vs.w > 0.0f) x_ = std::clamp(x_, 0.0f, std::max(0.0f, vs.w - panelW));
        if (vs.h > 0.0f) y_ = std::clamp(y_, 0.0f, std::max(0.0f, vs.h - panelH));

        panel_ = draw::Rect{x_, y_, panelW, panelH};
        const float a = alphaOf(openFrames_);

        const float maxScroll = std::max(0.0f, bodyH - viewH);
        if (panel_.contains(in.mouseX, in.mouseY) && maxScroll > 0.0f) {
            const float wheel = gameinput::wheelAvailable();
            if (wheel != 0.0f) {
                gameinput::consumeWheel();
                scroll_ = std::clamp(scroll_ - wheel * kRowH, 0.0f, maxScroll);
            }
        }
        scroll_ = std::clamp(scroll_, 0.0f, maxScroll);

        // Chrome input first (close / drag).
        const draw::Rect title{x_, y_, panelW, kTitleH};
        const draw::Rect closeBtn{panel_.right() - kTitleH, y_, kTitleH, kTitleH};
        const bool closeHover = closeBtn.contains(in.mouseX, in.mouseY);
        if (closeHover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            setEnabled(false);
            return;
        }
        if (title.contains(in.mouseX, in.mouseY) && !closeHover &&
            gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            dragging_ = true;
            dragOffsetX_ = in.mouseX - x_;
            dragOffsetY_ = in.mouseY - y_;
        }
        if (dragging_ && in.leftDown) {
            x_ = in.mouseX - dragOffsetX_;
            y_ = in.mouseY - dragOffsetY_;
            if (vs.w > 0.0f) x_ = std::clamp(x_, 0.0f, std::max(0.0f, vs.w - panelW));
            if (vs.h > 0.0f) y_ = std::clamp(y_, 0.0f, std::max(0.0f, vs.h - panelH));
            panel_ = draw::Rect{x_, y_, panelW, panelH};
        }
        if (!in.leftDown) dragging_ = false;

        draw::fillRect(panel_, fade(kPanel, a));
        draw::strokeRect(panel_, fade(kBorder, a), 1.0f);
        draw::fillRect(draw::Rect{panel_.x, panel_.y, panelW, kTitleH},
                       fade(kTitle, a));
        draw::fillRect(
            draw::Rect{panel_.x, panel_.y + kTitleH - 1.0f, panelW, 1.0f},
            fade(kAccent, a));
        draw::text(draw::Rect{panel_.x + kPad + 2.0f, panel_.y,
                              panelW - kTitleH, kTitleH},
                   detail_ ? "Moonlit  /  " + detail_->name()
                           : std::string("Moonlit"),
                   fade(kText, a), 10.5f, draw::Align::Left, false);
        const draw::Rect drawnClose{panel_.right() - kTitleH, panel_.y,
                                    kTitleH, kTitleH};
        if (drawnClose.contains(in.mouseX, in.mouseY))
            draw::fillRect(drawnClose, fade(kRowHover, a));
        draw::text(drawnClose, "x", fade(kTextDim, a), 10.5f,
                   draw::Align::Center, false);

        const draw::Rect body{panel_.x, panel_.y + kTitleH, panelW, viewH};
        drawSidebar(body, in, a);
        if (!enabled()) return;
        const draw::Rect pane{panel_.x + kSidebarW, body.y,
                              panelW - kSidebarW, viewH};
        if (detail_) drawDetail(pane, in, a);
        else drawModuleList(pane, in, a);
        if (!enabled()) return;  // a pill opened another UI / toggled us off

        const draw::Rect footer{panel_.x, panel_.bottom() - kFooterH,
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
                draw::Rect{panel_.right() - 4.0f, thumbY, 3.0f, thumbH},
                fade(kBorder, a));
        }

        if (!detail_ && hovered_ && showTooltips_)
            drawTooltip(hoveredRow_, *hovered_);

        // Fallback cursor only while the game still has the mouse
        // captured (release failed); two cursors must never show.
        if (cursorVisible_ && !renderbridge::cursorReleased()) {
            constexpr float k = 5.0f;
            draw::fillRect(draw::Rect{cursorX_ - k, cursorY_, k * 2.0f, 1.0f},
                           fade(kCursor, a));
            draw::fillRect(draw::Rect{cursorX_, cursorY_ - k, 1.0f, k * 2.0f},
                           fade(kCursor, a));
        }
    }

} // namespace mc::modules
