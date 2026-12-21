//
// Moonlit Client - ClickGui implementation (immediate mode)
//
// Sidebar + module list + detail page (see header), unified with
// the main-menu settings window: same green palette, sizes,
// rounded corners, badges and pills (2026-12-21).
//
#include "clickgui.hpp"

#include "../../core/log.hpp"
#include "../binds.hpp"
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

        constexpr draw::Color kPanel      = draw::Color::rgba(0x101418F2);
        constexpr draw::Color kSidebar    = draw::Color::rgba(0x0C1014F5);
        constexpr draw::Color kTitle      = draw::Color::rgba(0x1D2B22F5);
        constexpr draw::Color kBorder     = draw::Color::rgba(0x3E5C48FF);
        constexpr draw::Color kRow        = draw::Color::rgba(0x1A2028CC);
        constexpr draw::Color kRowHover   = draw::Color::rgba(0x26313EF0);
        constexpr draw::Color kCatSel     = draw::Color::rgba(0x22392CF0);
        constexpr draw::Color kText       = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kTextDim    = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent     = draw::Color::rgba(0x6FCF97FF);
        constexpr draw::Color kEnabled    = draw::Color::rgba(0x8CE99AFF);
        constexpr draw::Color kPillOn     = draw::Color::rgba(0x2E7D4FF2);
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

        // Rounded box with a 1px border: outer rounded fill in the
        // border colour, inner rounded fill inset by 1 (mock radii:
        // panel 10, rows 6, controls 5, pills fully round).
        void roundedBox(const draw::Rect& r, draw::Color fill,
                        draw::Color border, float alpha, float radius,
                        draw::Corners corners = draw::Corners::All) {
            draw::fillRoundedRect(r, fade(border, alpha), radius, corners);
            draw::fillRoundedRect(
                draw::Rect{r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 2.0f},
                fade(fill, alpha), radius > 1.0f ? radius - 1.0f : radius,
                corners);
        }

        // Grey pre-world badge (※ワールド生成前にON必須) after a
        // module name; returns the width used (0 = no badge).
        float drawPreWorldBadge(const IModule& module, float x, float cy,
                                float rowH, float alpha) {
            const std::string& badge = module.preWorldBadge();
            if (badge.empty()) return 0.0f;
            const float w = draw::measureText(badge, 8.0f) + 12.0f;
            const draw::Rect r{x, cy + (rowH - 14.0f) * 0.5f, w, 14.0f};
            roundedBox(r, kPillOff, kBorder, alpha, 7.0f);
            draw::text(r, badge, fade(kTextDim, alpha), 8.0f,
                       draw::Align::Center, false);
            return w;
        }

        // UTF-8 aware wrap for the detail description (max 3 lines).
        std::vector<std::string> wrapText(const std::string& text,
                                          float width, float size) {
            std::vector<std::string> lines;
            std::string line;
            for (std::size_t i = 0; i < text.size();) {
                std::size_t len = 1;
                const auto c = static_cast<unsigned char>(text[i]);
                if ((c & 0xF8) == 0xF0) len = 4;
                else if ((c & 0xF0) == 0xE0) len = 3;
                else if ((c & 0xE0) == 0xC0) len = 2;
                len = std::min(len, text.size() - i);
                std::string next = line + text.substr(i, len);
                if (!line.empty() &&
                    draw::measureText(next, size) > width) {
                    lines.push_back(line);
                    if (lines.size() >= 3) return lines;
                    line = text.substr(i, len);
                } else {
                    line = std::move(next);
                }
                i += len;
            }
            if (!line.empty() && lines.size() < 3) lines.push_back(line);
            return lines;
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
        addEnum("Insert UI", &uiStyle_, {"設定UI", "ClickGui"},
                "Insertで開くUI。設定UI=左カテゴリ+詳細、"
                "ClickGui=カテゴリ列の旧形式");
        g_instance = this;
    }

    ClickGui* ClickGui::instance() { return g_instance; }

    void ClickGui::openDetail(IModule* module) {
        if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
        detail_ = module;
        scroll_ = 0.0f;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
        listeningBind_.clear();
    }

    void ClickGui::closeDetail() {
        if (detail_ && detail_->textEditing()) detail_->commitTextEdit();
        detail_ = nullptr;
        scroll_ = 0.0f;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
        listeningBind_.clear();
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
        listeningBind_.clear();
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
        if (uiStyle_ == 1 && expanded_ && expanded_->textEditing() &&
            expanded_->handleKey(vk)) {
            return true;
        }
        if (listeningKey_) {
            if (vk != VK_ESCAPE && !listeningBind_.empty()) {
                binds::set(listeningBind_, vk);
                log::info("bind: {} のキーバインドを {} に設定",
                          listeningBind_,
                          gameinput::keyName(vk));
            } else if (vk != VK_ESCAPE && keybindTarget_) {
                keybindTarget_->setKeybind(vk);
                log::info("ClickGui: {} のキーバインドを {} に設定",
                          keybindTarget_->name(), gameinput::keyName(vk));
            }
            listeningKey_ = false;
            keybindTarget_ = nullptr;
            listeningBind_.clear();
            return true;
        }
        if (vk == VK_ESCAPE) {
            if (uiStyle_ == 1 && expanded_) {
                if (expanded_->textEditing())
                    expanded_->commitTextEdit();
                expanded_ = nullptr;
            } else if (detail_) closeDetail();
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
            if (!detail_->description().empty()) {
                const auto vs = draw::virtualScreen();
                const float paneW =
                    (vs.w > 0.0f ? std::clamp(vs.w - 16.0f, 340.0f, kPanelW)
                                  : kPanelW) -
                    kSidebarW - kPad * 2;
                h += 13.0f * static_cast<float>(
                                 wrapText(detail_->description(), paneW,
                                          8.5f)
                                     .size());
            }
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
        const bool action = module.actionButton();
        const bool isClickGui = &module == this;
        const bool on = !button && !action && !isClickGui && module.enabled();
        const bool hover = pill.contains(in.mouseX, in.mouseY);
        roundedBox(pill,
                   unavailable || isClickGui ? kRowUnavailable
                   : on || action            ? kPillOn
                   : hover                   ? kRowHover
                                             : kPillOff,
                   kBorder, alpha, pill.h * 0.5f);
        draw::text(pill,
                   unavailable ? "入場後"
                   : isClickGui ? "Insert"
                   : action     ? "実行"
                   : button     ? "開く"
                   : on         ? "ON"
                                : "off",
                   fade(unavailable || isClickGui ? kUnavailable
                        : on || button || action  ? kText
                                                  : kTextDim,
                        alpha),
                   kTextSize, draw::Align::Center, false);
        if (handleInput && hover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            if (unavailable) {
                if (detail_ != &module) openDetail(&module);
                log::info("ClickGui: {} はワールド入場後に使用できます",
                          module.name());
            } else if (isClickGui) {
                setEnabled(false);  // Insert pill closes the GUI
            } else if (button) {
                openPressToOpen(module);
            } else if (action) {
                module.setEnabled(true);  // runs once, switches itself off
            } else {
                module.toggle();
            }
            return true;
        }
        return false;
    }

    void ClickGui::drawSidebar(const draw::Rect& body,
                               const gameinput::State& in, float alpha) {
        const draw::Rect side{body.x + 1.0f, body.y, kSidebarW - 1.0f,
                              body.h};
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
                draw::fillRoundedRect(
                    row, fade(selected ? kCatSel : kRowHover, alpha), 5.0f);
            if (selected)
                draw::fillRoundedRect(
                    draw::Rect{row.x, row.y + 3.0f, 3.0f, row.h - 6.0f},
                    fade(kAccent, alpha), 1.5f);
            draw::text(draw::Rect{row.x + 10.0f, row.y, row.w - 12.0f, row.h},
                       categoryName(category),
                       fade(selected ? kEnabled : kText, alpha), kTextSize,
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
                draw::fillRoundedRect(row,
                                      fade(unavailable ? kRowUnavailable
                                           : hover     ? kRowHover
                                                       : kRow,
                                           alpha),
                                      6.0f);
                if (hover) {
                    hovered_ = m;
                    hoveredRow_ = row;
                }
                const bool button = m->pressToOpen();
                const float nameW = draw::measureText(m->name(), kTextSize);
                draw::text(draw::Rect{row.x + 8.0f, row.y,
                                      row.w - kPillW - 24.0f, row.h},
                           m->name(),
                           fade(unavailable ? kUnavailable
                                : !button && !m->actionButton() &&
                                          m != this && m->enabled()
                                      ? kEnabled
                                      : kText,
                                alpha),
                           kTextSize, draw::Align::Left, false);
                drawPreWorldBadge(*m, row.x + 14.0f + nameW, row.y, row.h,
                                  alpha);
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
            const draw::Rect back{x, cy + 2.0f, 62.0f, kDetailHeadH - 6.0f};
            const bool backHover = back.contains(in.mouseX, in.mouseY) &&
                                   mouseInPane;
            roundedBox(back, backHover ? kRowHover : kRow, kBorder, alpha,
                       5.0f);
            draw::text(back, "< 戻る", fade(kText, alpha), kTextSize,
                       draw::Align::Center, false);
            draw::text(draw::Rect{back.right() + 8.0f, cy,
                                  width - 62.0f - kPillW - 16.0f,
                                  kDetailHeadH},
                       module.name(), fade(kEnabled, alpha), 11.5f,
                       draw::Align::Left, false);
            drawPreWorldBadge(
                module,
                back.right() + 14.0f +
                    draw::measureText(module.name(), 11.5f),
                cy, kDetailHeadH, alpha);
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
            const auto lines = wrapText(module.description(), width, 8.5f);
            for (const auto& line : lines) {
                if (intersects(cy, 13.0f, pane))
                    draw::text(draw::Rect{x, cy, width, 13.0f}, line,
                               fade(kTextDim, alpha), 8.5f,
                               draw::Align::Left, false);
                cy += 13.0f;
            }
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
            // World-only action (Open Code Builder / Spawn Agent) on
            // the main menu: grey ワールド内のみ, click refused.
            const bool worldOnly =
                s.requiresWorld && !renderbridge::inWorld();
            if (hover && !worldOnly)
                draw::fillRoundedRect(row, fade(kRowHover, alpha * 0.8f),
                                      5.0f);
            draw::text(draw::Rect{row.x + 4.0f, row.y, row.w - 8.0f, row.h},
                       s.name,
                       fade(worldOnly ? kUnavailable
                            : s.type == SettingType::Action ? kAccent
                                                            : kTextDim,
                            alpha),
                       kTextSize, draw::Align::Left, false);
            std::string value;
            if (worldOnly) {
                value = "ワールド内のみ";
            } else if (!s.bindName.empty()) {
                value = (listeningKey_ && listeningBind_ == s.bindName)
                            ? "<press key>"
                            : gameinput::keyName(binds::get(s.bindName));
            } else if (s.isKeybind) {
                value = (listeningKey_ && keybindTarget_ == &module &&
                         listeningBind_.empty())
                            ? "<press key>"
                            : gameinput::keyName(s.asInt());
            } else {
                value = s.valueText();
            }
            draw::text(draw::Rect{row.x + 4.0f, row.y, row.w - 8.0f, row.h},
                       value,
                       fade(worldOnly ? kUnavailable
                            : hover     ? kAccent
                                        : kText,
                            alpha),
                       kTextSize, draw::Align::Right, false);
            if (!worldOnly && handleInput && hover &&
                gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                if (!s.bindName.empty()) {
                    listeningKey_ = true;
                    keybindTarget_ = nullptr;
                    listeningBind_ = s.bindName;
                } else if (s.isKeybind) {
                    listeningKey_ = true;
                    keybindTarget_ = &module;
                    listeningBind_.clear();
                } else {
                    s.stepUp();
                }
            }
            if (!worldOnly && handleInput && hover &&
                gameinput::rightClickAvailable()) {
                gameinput::consumeRightClick();
                if (!s.bindName.empty()) binds::set(s.bindName, 0);
                else if (s.isKeybind) s.setInt(0);
                else s.stepDown();
            }
            cy += kSettingH;
        }
        if (outHeight) *outHeight = cy - y;
    }

    void ClickGui::drawTooltip(const draw::Rect& hoveredRow, IModule& module) {
        const float a = alphaOf(openFrames_);
        std::string desc = module.description();
        if (!module.preWorldBadge().empty()) {
            if (!desc.empty()) desc += " ";
            desc += "(" + module.preWorldBadge() + ")";
        }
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
        roundedBox(draw::Rect{x, y, w, h},
                   draw::Color::rgba(0x0A0C10F2), kBorder, a, 6.0f);
        draw::text(draw::Rect{x + pad, y + pad, w - pad * 2, h - pad * 2},
                   desc, fade(kText, a), kTextSize, draw::Align::Left, false);
    }


    void ClickGui::drawClassic(const gameinput::State& in, float alpha) {
        // Classic category-column ClickGui (pre-2026-12-21 layout),
        // kept behind the "Insert UI" setting. Left click toggles /
        // opens, right click expands the module's settings inline.
        if (expanded_ && expanded_->textEditing() &&
            (gameinput::leftClickAvailable() ||
             gameinput::rightClickAvailable())) {
            expanded_->commitTextEdit();
        }
        const auto vs = draw::virtualScreen();
        constexpr float kColW = 176.0f;
        constexpr float kHeadH = 22.0f;
        constexpr float kClassicRowH = 21.0f;
        int cols = 0;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i)
            if (categoryHasModules(static_cast<Category>(i))) ++cols;
        if (cols == 0) return;
        const float totalW = kColW * static_cast<float>(cols) +
                             8.0f * static_cast<float>(cols - 1);
        if (vs.w > 0.0f)
            x_ = std::clamp(x_, 0.0f, std::max(0.0f, vs.w - totalW));
        if (vs.h > 0.0f)
            y_ = std::clamp(y_, 0.0f, std::max(0.0f, vs.h - 60.0f));

        float maxBottom = y_;
        float colX = x_;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            const auto category = static_cast<Category>(i);
            if (!categoryHasModules(category)) continue;
            const auto modules = ModuleMgr::get().inCategory(category);
            float colH = kHeadH + kClassicRowH *
                                       static_cast<float>(modules.size());
            if (expanded_ && expanded_->category() == category) {
                colH += kSettingH *
                            static_cast<float>(expanded_->settings().size()) +
                        expanded_->customSettingsHeight() + 4.0f;
            }
            const draw::Rect col{colX, y_, kColW, colH};
            roundedBox(col, kPanel, kBorder, alpha, 8.0f);
            const draw::Rect head{colX + 1.0f, y_ + 1.0f, kColW - 2.0f,
                                  kHeadH - 1.0f};
            draw::fillRoundedRect(head, fade(kTitle, alpha), 7.0f,
                                  draw::Corners::Top);
            draw::text(draw::Rect{colX + 8.0f, y_, kColW - 16.0f, kHeadH},
                       categoryName(category), fade(kEnabled, alpha),
                       11.0f, draw::Align::Left, false);
            // Drag the whole classic GUI by any column header.
            if (head.contains(in.mouseX, in.mouseY) &&
                gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                dragging_ = true;
                dragOffsetX_ = in.mouseX - x_;
                dragOffsetY_ = in.mouseY - y_;
            }
            float cy = y_ + kHeadH;
            for (auto* m : modules) {
                const draw::Rect row{colX + 3.0f, cy, kColW - 6.0f,
                                     kClassicRowH - 2.0f};
                const bool unavailable =
                    m->requiresWorld() && !renderbridge::inWorld();
                const bool hover = row.contains(in.mouseX, in.mouseY);
                if (hover) {
                    hovered_ = m;
                    hoveredRow_ = row;
                }
                draw::fillRoundedRect(
                    row,
                    fade(unavailable ? kRowUnavailable
                         : hover     ? kRowHover
                                     : kRow,
                         alpha),
                    5.0f);
                const bool on = !m->pressToOpen() && !m->actionButton() &&
                                m != this && m->enabled();
                draw::text(
                    draw::Rect{row.x + 7.0f, row.y, row.w - 14.0f, row.h},
                    m->name(),
                    fade(unavailable ? kUnavailable
                         : on        ? kEnabled
                                     : kText,
                         alpha),
                    kTextSize, draw::Align::Left, false);
                const char* state = unavailable ? "入場後"
                                    : m == this ? "Insert"
                                    : m->actionButton() ? "実行"
                                    : m->pressToOpen()  ? "開く"
                                    : on                ? "ON"
                                                        : "off";
                draw::text(
                    draw::Rect{row.x + 7.0f, row.y, row.w - 14.0f, row.h},
                    state,
                    fade(unavailable ? kUnavailable : kTextDim, alpha),
                    kTextSize, draw::Align::Right, false);
                if (hover && gameinput::rightClickAvailable()) {
                    gameinput::consumeRightClick();
                    if (expanded_ && expanded_->textEditing())
                        expanded_->commitTextEdit();
                    expanded_ = expanded_ == m ? nullptr : m;
                } else if (hover && gameinput::leftClickAvailable()) {
                    gameinput::consumeLeftClick();
                    if (unavailable) {
                        expanded_ = m;
                    } else if (m == this) {
                        setEnabled(false);
                        return;
                    } else if (m->pressToOpen()) {
                        openPressToOpen(*m);
                        return;
                    } else if (m->actionButton()) {
                        m->setEnabled(true);
                    } else {
                        m->toggle();
                    }
                }
                cy += kClassicRowH;
                if (expanded_ == m) {
                    float used = 0.0f;
                    drawSettings(*m, colX + 8.0f, cy, kColW - 16.0f, in,
                                 &used, true, alpha);
                    cy += used;
                    const float customH = m->customSettingsHeight();
                    if (customH > 0.0f) {
                        m->renderCustomSettings(colX + 8.0f, cy,
                                                kColW - 16.0f, true, alpha);
                        cy += customH;
                    }
                    cy += 4.0f;
                }
            }
            maxBottom = std::max(maxBottom, col.bottom());
            colX += kColW + 8.0f;
        }
        panel_ = draw::Rect{x_, y_, totalW, maxBottom - y_};
        if (dragging_ && in.leftDown) {
            x_ = in.mouseX - dragOffsetX_;
            y_ = in.mouseY - dragOffsetY_;
        }
        if (!in.leftDown) dragging_ = false;
        if (hovered_ && showTooltips_)
            drawTooltip(hoveredRow_, *hovered_);
        if (cursorVisible_ && !renderbridge::cursorReleased()) {
            constexpr float k = 5.0f;
            draw::fillRect(draw::Rect{cursorX_ - k, cursorY_, k * 2.0f, 1.0f},
                           fade(kCursor, alpha));
            draw::fillRect(draw::Rect{cursorX_, cursorY_ - k, 1.0f, k * 2.0f},
                           fade(kCursor, alpha));
        }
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
        if (uiStyle_ == 1) {
            drawClassic(in, alphaOf(openFrames_));
            return;
        }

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

        roundedBox(panel_, kPanel, kBorder, a, 10.0f);
        draw::fillRoundedRect(
            draw::Rect{panel_.x + 1.0f, panel_.y + 1.0f, panelW - 2.0f,
                       kTitleH - 1.0f},
            fade(kTitle, a), 9.0f, draw::Corners::Top);
        draw::fillRect(
            draw::Rect{panel_.x + 1.0f, panel_.y + kTitleH - 1.0f,
                       panelW - 2.0f, 1.0f},
            fade(kAccent, a));
        draw::text(draw::Rect{panel_.x + kPad + 2.0f, panel_.y,
                              panelW - kTitleH, kTitleH},
                   detail_ ? "Moonlit 設定  /  " + detail_->name()
                           : std::string("Moonlit 設定"),
                   fade(kText, a), 11.0f, draw::Align::Left, false);
        const draw::Rect drawnClose{panel_.right() - kTitleH, panel_.y,
                                    kTitleH, kTitleH};
        if (drawnClose.contains(in.mouseX, in.mouseY))
            draw::fillRoundedRect(
                draw::Rect{drawnClose.x + 3.0f, drawnClose.y + 3.0f,
                           drawnClose.w - 6.0f, drawnClose.h - 6.0f},
                fade(kRowHover, a), 5.0f);
        draw::text(drawnClose, "x", fade(kTextDim, a), 11.0f,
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
        draw::fillRoundedRect(
            draw::Rect{footer.x + 1.0f, footer.y, panelW - 2.0f,
                       kFooterH - 1.0f},
            fade(kTitle, a), 9.0f, draw::Corners::Bottom);
        draw::text(draw::Rect{footer.x + kPad + 2.0f, footer.y,
                              panelW - kPad * 2, kFooterH},
                   detail_ ? "Esc: 戻る   右クリック: 値を戻す"
                           : "モジュール名: 詳細   ON/off: 切替   Esc: 閉じる",
                   fade(kTextDim, a), 8.5f, draw::Align::Left, false);
        if (maxScroll > 0.0f && bodyH > 0.0f) {
            const float thumbH = std::max(16.0f, viewH * viewH / bodyH);
            const float thumbY =
                body.y + (viewH - thumbH) * (scroll_ / maxScroll);
            draw::fillRoundedRect(
                draw::Rect{panel_.right() - 4.0f, thumbY, 3.0f, thumbH},
                fade(kBorder, a), 1.5f);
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
