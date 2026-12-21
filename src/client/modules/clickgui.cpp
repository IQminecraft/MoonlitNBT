//
// Moonlit Client - ClickGui implementation (immediate mode)
//
// Thin shell over the shared panel in ui_common.hpp (see header):
// the settings-UI layout is identical to the main-menu settings
// window; only the host rules differ. The classic category-column
// layout remains behind the "Insert UI" setting.
//
#include "clickgui.hpp"

#include "../../core/log.hpp"
#include "../draw/render_bridge.hpp"
#include "blocknbtkeys_module.hpp"
#include "entitynbtkeys_module.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "nbtkeys_module.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>

namespace mc::modules {
    namespace {
        ClickGui* g_instance = nullptr;
        constexpr draw::Color kCursor = draw::Color::rgba(0xFFFFFFFF);
    } // namespace

    ClickGui::ClickGui()
        : IModule("ClickGui", Category::Visual,
                  "クリック GUI。Insert で開閉、左でカテゴリ、"
                  "モジュール名で詳細、ON/off で切替。",
                  VK_INSERT) {
        setPersistEnabled(false);
        addBool("Show Tooltips", &showTooltips_,
                "モジュール行にホバーしたとき説明を表示します");
        addEnum("Insert UI", &uiStyle_, {"Settings UI", "ClickGui"},
                "Insertで開くUI。設定UI=左カテゴリ+詳細、"
                "ClickGui=カテゴリ列の旧形式");
        g_instance = this;
    }

    ClickGui* ClickGui::instance() { return g_instance; }

    void ClickGui::onEnable() {
        state_.openFrames = 0.0f;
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
        if (auto* entity = EntityNbtKeys::instance(); entity && entity->isOpen()) {
            entity->requestClose();
            log::info("ClickGui: EntityNbtKeys UI を閉じます (同時表示しない)");
        }
        log::info("ClickGui: 開きました (カーソル解放は renderbridge が行います)");
    }

    void ClickGui::onDisable() {
        state_.resetCapture();
        hovered_ = nullptr;
        state_.openFrames = 0.0f;
        log::info("ClickGui: 閉じました");
    }

    void ClickGui::layoutDefaults() {
        if (state_.initialised) return;
        const auto screen = draw::virtualScreen();
        state_.x = screen.w > 0.0f
                       ? std::max(8.0f, (screen.w - uikit::kPanelW) * 0.5f)
                       : 40.0f;
        state_.y = 36.0f;
        // initialised is set by renderPanel on first draw; classic
        // mode reads x/y directly, so mark it here too.
        state_.initialised = true;
    }

    bool ClickGui::handleKey(int vk) {
        if (!enabled()) return false;
        if (uiStyle_ == 1 && expanded_ && expanded_->textEditing() &&
            expanded_->handleKey(vk)) {
            return true;
        }
        uikit::PanelHost host;
        host.mode = uikit::PanelMode::World;
        host.self = this;
        host.ctx = this;
        host.onClose = [](void* ctx) {
            static_cast<ClickGui*>(ctx)->setEnabled(false);
        };
        host.logTag = "ClickGui";
        // Classic mode: Esc collapses the expanded module first.
        if (uiStyle_ == 1 && vk == VK_ESCAPE && expanded_ &&
            !state_.listeningKey) {
            if (expanded_->textEditing()) expanded_->commitTextEdit();
            expanded_ = nullptr;
            return true;
        }
        return uikit::handlePanelKey(state_, host, vk);
    }

    draw::Rect ClickGui::windowRect(Category c) const {
        return c == state_.category ? panel_ : draw::Rect{};
    }

    bool ClickGui::hitAnyWindow(float x, float y) const {
        return panel_.contains(x, y);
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
        } else if (&module == EntityNbtKeys::instance()) {
            EntityNbtKeys::instance()->requestOpen();
        }
        // HudEditor: enabled IS its window-open flag (onEnable closes
        // this GUI); nothing more to call.
        log::info("ClickGui: {} を開きます", module.name());
    }

    void ClickGui::drawTooltip(const draw::Rect& hoveredRow, IModule& module) {
        const float a = uikit::alphaOf(state_.openFrames);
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
        // Cache the measured width per module: this runs every frame
        // while hovering, and measureText builds a cache-key string
        // (allocation + hash) even on a hit.
        static const IModule* s_tipModule = nullptr;
        static std::string s_tipDesc;
        static float s_tipW = 0.0f;
        if (s_tipModule != &module || s_tipDesc != desc) {
            s_tipModule = &module;
            s_tipDesc = desc;
            s_tipW = draw::measureText(desc, uikit::kTextSize);
        }
        const float w = s_tipW + pad * 2.0f;
        const float h = draw::lineHeight(uikit::kTextSize) + pad * 2.0f;
        const auto vs = draw::virtualScreen();
        float x = std::min(cursorX_ + 12.0f, std::max(0.0f, vs.w - w - 2.0f));
        float y = hoveredRow.bottom() + 2.0f;
        if (y + h > vs.h) y = hoveredRow.y - h - 2.0f;
        uikit::roundedBox(draw::Rect{x, y, w, h},
                   draw::Color::rgba(0x0A0C10FF), uikit::kBorder, a, uikit::kRadiusRow);
        draw::text(draw::Rect{x + pad, y + pad, w - pad * 2, h - pad * 2},
                   desc, uikit::fade(uikit::kText, a), uikit::kTextSize, draw::Align::Left, false);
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
            if (uikit::categoryHasModules(static_cast<Category>(i))) ++cols;
        if (cols == 0) return;
        const float totalW = kColW * static_cast<float>(cols) +
                             8.0f * static_cast<float>(cols - 1);
        if (vs.w > 0.0f)
            state_.x = std::clamp(state_.x, 0.0f, std::max(0.0f, vs.w - totalW));
        if (vs.h > 0.0f)
            state_.y = std::clamp(state_.y, 0.0f, std::max(0.0f, vs.h - 60.0f));

        float maxBottom = state_.y;
        float colX = state_.x;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            const auto category = static_cast<Category>(i);
            if (!uikit::categoryHasModules(category)) continue;
            const auto modules = ModuleMgr::get().inCategory(category);
            float colH = kHeadH + kClassicRowH *
                                       static_cast<float>(modules.size());
            if (expanded_ && expanded_->category() == category) {
                colH += uikit::kSettingH *
                            static_cast<float>(expanded_->settings().size()) +
                        expanded_->customSettingsHeight() + 4.0f;
            }
            const draw::Rect col{colX, state_.y, kColW, colH};
            uikit::roundedBox(col, uikit::kPanel, uikit::kBorder, alpha, uikit::kRadiusPanel);
            const draw::Rect head{colX + 1.0f, state_.y + 1.0f, kColW - 2.0f,
                                  kHeadH - 1.0f};
            draw::fillRoundedRect(head, uikit::fade(uikit::kTitle, alpha), uikit::kRadiusPanel - 1.0f,
                                  draw::Corners::Top);
            draw::text(draw::Rect{colX + 8.0f, state_.y, kColW - 16.0f, kHeadH},
                       categoryName(category), uikit::fade(uikit::kEnabled, alpha),
                       11.0f, draw::Align::Left, false);
            // Drag the whole classic GUI by any column header.
            if (head.contains(in.mouseX, in.mouseY) &&
                gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                state_.dragging = true;
                state_.dragOffsetX = in.mouseX - state_.x;
                state_.dragOffsetY = in.mouseY - state_.y;
            }
            float cy = state_.y + kHeadH;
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
                    uikit::fade(unavailable ? uikit::kRowUnavailable
                         : hover     ? uikit::kRowHover
                                     : uikit::kRow,
                         alpha),
                    uikit::kRadiusControl);
                const bool on = !m->pressToOpen() && !m->actionButton() &&
                                m != this && m->enabled();
                draw::text(
                    draw::Rect{row.x + 7.0f, row.y, row.w - 14.0f, row.h},
                    m->name(),
                    uikit::fade(unavailable ? uikit::kUnavailable
                         : on        ? uikit::kEnabled
                                     : uikit::kText,
                         alpha),
                    uikit::kTextSize, draw::Align::Left, false);
                const char* state = unavailable ? "IN WORLD"
                                    : m == this ? "Insert"
                                    : m->actionButton() ? "RUN"
                                    : m->pressToOpen()  ? "OPEN"
                                    : on                ? "ON"
                                                        : "off";
                draw::text(
                    draw::Rect{row.x + 7.0f, row.y, row.w - 14.0f, row.h},
                    state,
                    uikit::fade(unavailable ? uikit::kUnavailable : uikit::kTextDim, alpha),
                    uikit::kTextSize, draw::Align::Right, false);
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
                    uikit::drawSettings(state_, *m, colX + 8.0f, cy, kColW - 16.0f, in,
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
        panel_ = draw::Rect{state_.x, state_.y, totalW, maxBottom - state_.y};
        if (state_.dragging && in.leftDown) {
            state_.x = in.mouseX - state_.dragOffsetX;
            state_.y = in.mouseY - state_.dragOffsetY;
        }
        if (!in.leftDown) state_.dragging = false;
        if (hovered_ && showTooltips_)
            drawTooltip(hoveredRow_, *hovered_);
        if (cursorVisible_ && !renderbridge::cursorReleased()) {
            constexpr float k = 5.0f;
            draw::fillRect(draw::Rect{cursorX_ - k, cursorY_, k * 2.0f, 1.0f},
                           uikit::fade(kCursor, alpha));
            draw::fillRect(draw::Rect{cursorX_, cursorY_ - k, 1.0f, k * 2.0f},
                           uikit::fade(kCursor, alpha));
        }
    }

    void ClickGui::onRenderPost() {
        if (!enabled()) return;
        const auto& in = gameinput::state();
        state_.openFrames = std::min(state_.openFrames + 1.0f, 8.0f);
        cursorX_ = in.mouseX;
        cursorY_ = in.mouseY;
        cursorVisible_ = in.valid;
        hovered_ = nullptr;
        layoutDefaults();
        const float a = uikit::alphaOf(state_.openFrames);
        if (uiStyle_ == 1) {
            drawClassic(in, a);
            return;
        }

        uikit::PanelHost host;
        host.mode = uikit::PanelMode::World;
        host.self = this;
        host.ctx = this;
        host.onClose = [](void* ctx) {
            static_cast<ClickGui*>(ctx)->setEnabled(false);
        };
        host.openPressToOpen = [](void* ctx, IModule& module) {
            static_cast<ClickGui*>(ctx)->openPressToOpen(module);
        };
        host.hoveredOut = &hovered_;
        host.hoveredRowOut = &hoveredRow_;
        host.minPanelH = 150.0f;
        host.logTag = "ClickGui";
        const auto buildStart = std::chrono::steady_clock::now();
        panel_ = uikit::renderPanel(state_, host, true, a);
        const double buildMs =
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - buildStart)
                .count();
        // Always-on slow-build log (throttled): the menu panel logs
        // its build on open, the in-world panel had no timing at
        // all, which made "Insertが重い" undiagnosable from the log.
        static std::uint64_t s_lastSlowLogMs = 0;
        static bool s_loggedFirstBuild = false;
        const std::uint64_t nowMs = GetTickCount64();
        if (!s_loggedFirstBuild || (buildMs > 8.0 &&
                                    nowMs - s_lastSlowLogMs >= 1000)) {
            s_loggedFirstBuild = true;
            s_lastSlowLogMs = nowMs;
            log::info("ClickGui: パネル構築 {:.3f}ms commands={}",
                      buildMs, draw::queuedCount());
        }
        if (!enabled()) return;  // a pill opened another UI / closed us

        if (!state_.detail && hovered_ && showTooltips_)
            drawTooltip(hoveredRow_, *hovered_);

        // Fallback cursor only while the game still has the mouse
        // captured (release failed); two cursors must never show.
        if (cursorVisible_ && !renderbridge::cursorReleased()) {
            constexpr float k = 5.0f;
            draw::fillRect(draw::Rect{cursorX_ - k, cursorY_, k * 2.0f, 1.0f},
                           uikit::fade(kCursor, a));
            draw::fillRect(draw::Rect{cursorX_, cursorY_ - k, 1.0f, k * 2.0f},
                           uikit::fade(kCursor, a));
        }
    }

} // namespace mc::modules
