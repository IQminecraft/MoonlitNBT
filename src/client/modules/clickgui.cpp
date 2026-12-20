//
// Moonlit Client - ClickGui implementation (immediate mode)
//
#include "clickgui.hpp"

#include "../../core/log.hpp"
#include "../draw/render_bridge.hpp"
#include "entitylist_module.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "blocknbtkeys_module.hpp"
#include "nbtkeys_module.hpp"

#include <windows.h>

#include <algorithm>
#include <format>

namespace mc::modules {
    namespace {
        constexpr float kWindowW    = 198.0f;
        constexpr float kTitleH     = 18.0f;
        constexpr float kRowH       = 15.0f;
        constexpr float kSettingH   = 14.0f;
        constexpr float kPad        = 4.0f;
        constexpr float kTextSize   = 9.0f;
        constexpr float kTitleSize  = 10.0f;

        constexpr draw::Color kPanel      = draw::Color::rgba(0x14161CE8);
        constexpr draw::Color kTitle      = draw::Color::rgba(0x1F3A5AF2);
        constexpr draw::Color kTitleHover = draw::Color::rgba(0x26507CF2);
        constexpr draw::Color kBorder     = draw::Color::rgba(0x4A5568FF);
        constexpr draw::Color kRow        = draw::Color::rgba(0x1C202ACC);
        constexpr draw::Color kRowHover    = draw::Color::rgba(0x2A3446F0);
        constexpr draw::Color kText        = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kTextDim     = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent      = draw::Color::rgba(0x4FC3F7FF);
        constexpr draw::Color kEnabled     = draw::Color::rgba(0x8CE99AFF);
        // World-required module while on the main menu: visibly grey, and the
        // row refuses clicks (see drawModuleRow).
        constexpr draw::Color kUnavailable = draw::Color::rgba(0x5A6270FF);
        constexpr draw::Color kRowUnavailable = draw::Color::rgba(0x14161C99);
        constexpr draw::Color kCursor      = draw::Color::rgba(0xFFFFFFFF);

        ClickGui* g_instance = nullptr;

        [[nodiscard]] float alphaOf(float frames) {
            return std::clamp(frames / 6.0f, 0.0f, 1.0f);
        }

        [[nodiscard]] draw::Color fade(draw::Color c, float a) {
            return c.withAlpha(c.a * a);
        }
    } // namespace

    ClickGui::ClickGui()
        : IModule("ClickGui", Category::Visual,
                  "Horion 方式のクリック GUI。Insert で開閉し、行をクリックでモジュールを "
                  "トグル、行を展開すると設定を編集できます。",
                  VK_INSERT) {
        setPersistEnabled(false);
        addBool("Show Tooltips", &showTooltips_,
                "モジュール行にホバーしたとき説明を表示します");
        g_instance = this;
    }

    ClickGui* ClickGui::instance() { return g_instance; }

    void ClickGui::onEnable() {
        openFrames_ = 0.0f;
        layoutDefaults();
        // The Items window is a SEPARATE UI now, and the two are mutually
        // exclusive: opening one closes the other (see ItemList::openNow).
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
        expanded_ = nullptr;
        dragCategory_ = -1;
        listeningKey_ = false;
        keybindTarget_ = nullptr;
        hovered_ = nullptr;
        openFrames_ = 0.0f;
        log::info("ClickGui: 閉じました");
    }

    void ClickGui::layoutDefaults() {
        // VIRTUAL design units: at uiScale 0.57 the virtual canvas is ~898x480,
        // so the six windows fit side by side instead of covering the screen.
        const auto screen = draw::virtualScreen();
        const float baseY = 24.0f;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            auto& w = windows_[i];
            if (w.initialised) continue;
            // Two columns of three windows, clamped to the game's UI size.
            const int col = i / 3;
            const int row = i % 3;
            w.x = 24.0f + static_cast<float>(col) * (kWindowW + 16.0f);
            w.y = baseY + static_cast<float>(row) * 130.0f;
            if (screen.w > 0.0f && w.x + kWindowW > screen.w) {
                w.x = std::max(0.0f, screen.w - kWindowW - 4.0f);
            }
            if (screen.h > 0.0f && w.y > screen.h - 40.0f) {
                w.y = std::max(0.0f, screen.h - 80.0f);
            }
            w.initialised = true;
        }
    }

    bool ClickGui::handleKey(int vk) {
        if (!enabled()) return false;
        if (!listeningKey_) {
            // Esc closes the GUI (the settings button / Insert reopen it).
            // This matters on the main menu, where there is no pause screen
            // for Esc to fall through to.
            if (vk == VK_ESCAPE) {
                setEnabled(false);
                return true;
            }
            return false;
        }
        if (vk == VK_ESCAPE) {
            listeningKey_ = false;
            keybindTarget_ = nullptr;
            return true;
        }
        if (keybindTarget_) {
            keybindTarget_->setKeybind(vk);
            log::info("ClickGui: {} のキーバインドを {} に設定", keybindTarget_->name(),
                      gameinput::keyName(vk));
        }
        listeningKey_ = false;
        keybindTarget_ = nullptr;
        return true;
    }

    draw::Rect ClickGui::windowRect(Category c) const {
        const int i = static_cast<int>(c);
        if (i < 0 || i >= static_cast<int>(Category::Count)) return {};
        const auto& w = windows_[i];
        // Height is only used for overlap tests; the exact body height is decided
        // while drawing.
        float h = kTitleH + 4.0f;
        if (!w.collapsed) {
            for (auto* m : ModuleMgr::get().inCategory(c)) {
                h += kRowH;
                if (expanded_ == m) h += kSettingH * static_cast<float>(m->settings().size());
            }
        }
        return draw::Rect{w.x, w.y, kWindowW, h};
    }

    bool ClickGui::hitAnyWindow(float x, float y) const {
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            if (windowRect(static_cast<Category>(i)).contains(x, y)) return true;
        }
        return false;
    }

    void ClickGui::drawWindow(Category category, const gameinput::State& in) {
        const int ci = static_cast<int>(category);
        auto& win = windows_[ci];
        const float a = alphaOf(openFrames_);

        auto modules = ModuleMgr::get().inCategory(category);

        // Body height first, so the panel and border are right.
        float bodyH = 0.0f;
        if (!win.collapsed) {
            for (auto* m : modules) {
                bodyH += kRowH;
                if (expanded_ == m) {
                    bodyH += kSettingH * static_cast<float>(m->settings().size());
                    bodyH += 2.0f;
                }
            }
            bodyH += kPad;
        }
        const draw::Rect panel{win.x, win.y, kWindowW, kTitleH + bodyH};

        draw::fillRect(panel, fade(kPanel, a));
        draw::strokeRect(panel, fade(kBorder, a), 1.0f);

        const draw::Rect title{win.x, win.y, kWindowW, kTitleH};
        const bool titleHover = title.contains(in.mouseX, in.mouseY);
        draw::fillRect(title, fade(titleHover ? kTitleHover : kTitle, a));
        draw::text(title, categoryName(category), fade(kText, a), kTitleSize,
                   draw::Align::Left, false);
        draw::text(title, win.collapsed ? "+" : "-", fade(kTextDim, a), kTitleSize,
                   draw::Align::Right, false);

        // ---- dragging
        if (gameinput::leftClickAvailable() && titleHover) {
            gameinput::consumeLeftClick();
            dragCategory_ = ci;
            dragOffsetX_ = in.mouseX - win.x;
            dragOffsetY_ = in.mouseY - win.y;
        }
        if (dragCategory_ == ci && in.leftDown) {
            win.x = in.mouseX - dragOffsetX_;
            win.y = in.mouseY - dragOffsetY_;
            // Keep the window reachable.
            const auto screen = draw::virtualScreen();
            win.x = std::clamp(win.x, -kWindowW + 40.0f, std::max(0.0f, screen.w - 40.0f));
            win.y = std::clamp(win.y, 0.0f, std::max(0.0f, screen.h - kTitleH));
            // The prompt asks for the window position to live on the module too;
            // keep every module in this category in sync.
            for (auto* m : modules) {
                m->windowX = win.x;
                m->windowY = win.y;
            }
        }
        if (dragCategory_ == ci && !in.leftDown) dragCategory_ = -1;

        if (win.collapsed) return;

        float y = win.y + kTitleH;
        for (auto* m : modules) {
            const draw::Rect row{win.x + 2.0f, y, kWindowW - 4.0f, kRowH};
            drawModuleRow(*m, row, in);

            if (expanded_ == m) {
                float used = 0.0f;
                drawSettings(*m, win.x + 8.0f, y + kRowH, kWindowW - 16.0f, in, &used);
                y += used + 2.0f;
            }
            y += kRowH;
        }
    }

    void ClickGui::drawModuleRow(IModule& module, const draw::Rect& row,
                                 const gameinput::State& in) {
        const float a = alphaOf(openFrames_);
        const bool hover = row.contains(in.mouseX, in.mouseY);
        // A world-required module (ItemList / EntityList) cannot run from the
        // main menu: grey the row and refuse the click below. Everything else
        // (NoPhotoTransfer, HUD, Eject, ...) stays usable before entering a
        // world, which is the point of opening the GUI from the menu.
        const bool unavailable = module.requiresWorld() && !renderbridge::inWorld();
        if (hover) {
            draw::fillRect(row, fade(unavailable ? kRowUnavailable : kRowHover, a));
            hovered_ = &module;
            hoveredRow_ = row;
        } else {
            draw::fillRect(row, fade(unavailable ? kRowUnavailable : kRow, a * 0.6f));
        }

        // Press-to-open rows (ItemList / EntityList / NbtKeys / HUD Editor)
        // are buttons: no ON/OFF, and the name is not tinted by `enabled`
        // (the list windows' gate is always on, the editor's flag is the
        // window itself -- neither is a state to display).
        const bool button = module.pressToOpen();
        const draw::Color nameColor = unavailable ? fade(kUnavailable, a)
                                      : !button && module.enabled()
                                          ? fade(kEnabled, a)
                                          : fade(kText, a);
        draw::text(row, module.name(), nameColor, kTextSize, draw::Align::Left);
        draw::text(row,
                   unavailable ? "---"
                   : button    ? "開く"
                               : (module.enabled() ? "ON" : "off"),
                   unavailable ? fade(kUnavailable, a)
                   : button    ? fade(kAccent, a)
                   : module.enabled() ? fade(kAccent, a)
                                      : fade(kTextDim, a),
                   kTextSize, draw::Align::Right);
        // Expand marker just left of the ON/off (or open-button) text.
        const draw::Rect expand{row.right() - 34.0f, row.y, 12.0f, row.h};
        draw::text(expand, expanded_ == &module ? "v" : ">", fade(kTextDim, a), kTextSize,
                   draw::Align::Center, false);

        // ---- click: right strip expands, the rest toggles the module.
        if (gameinput::leftClickAvailable() && hover) {
            gameinput::consumeLeftClick();
            if (unavailable) {
                // Swallowed on purpose: a greyed row must not toggle, open its
                // window, or let the click fall through to the menu behind it.
                // Right-click still expands the settings.
                log::info("ClickGui: {} はワールド入場後に使用できます", module.name());
            } else if (expand.contains(in.mouseX, in.mouseY)) {
                expanded_ = (expanded_ == &module) ? nullptr : &module;
            } else if (&module == ItemList::instance()) {
                // The item browser is its own window now: this row OPENS it and
                // the window closes the ClickGui (they never overlap). Toggling
                // the module here would only switch the FEATURE off.
                module.setEnabled(true);
                if (auto* list = ItemList::instance()) list->requestOpen({});
                log::info("ClickGui: ItemList 行 -> Items UI を開きます");
            } else if (&module == EntityList::instance()) {
                module.setEnabled(true);
                if (auto* entities = EntityList::instance()) entities->requestOpen({});
                log::info("ClickGui: EntityList 行 -> Entities UI を開きます");
            } else if (&module == NbtKeys::instance()) {
                module.setEnabled(true);
                if (auto* nbtkeys = NbtKeys::instance()) nbtkeys->requestOpen();
                log::info("ClickGui: NbtKeys 行 -> NbtKeys UI を開きます");
            } else if (&module == BlockNbtKeys::instance()) {
                module.setEnabled(true);
                if (auto* block = BlockNbtKeys::instance()) block->requestOpen();
                log::info("ClickGui: BlockNbtKeys 行 -> BlockNbtKeys UI を開きます");
            } else if (&module == HudEditor::instance()) {
                // Opens the editor (its onEnable closes this GUI). Not a
                // toggle: from here it can only be opening, and the
                // editor's own Esc / Insert closes it.
                module.setEnabled(true);
                log::info("ClickGui: HUD Editor 行 -> HUD Editor を開きます");
            } else {
                module.toggle();
            }
        }
        if (gameinput::rightClickAvailable() && hover) {
            gameinput::consumeRightClick();
            expanded_ = (expanded_ == &module) ? nullptr : &module;
        }
    }

    void ClickGui::drawSettings(IModule& module, float x, float y, float width,
                                const gameinput::State& in, float* outHeight) {
        const float a = alphaOf(openFrames_);
        float cy = y;
        for (auto& s : module.settings()) {
            const draw::Rect row{x, cy, width, kSettingH};
            const bool hover = row.contains(in.mouseX, in.mouseY);
            if (hover) draw::fillRect(row, fade(kRowHover, a * 0.8f));

            // Action rows are buttons: accent the name so they do not
            // read as another value setting.
            draw::text(row, s.name,
                       fade(s.type == SettingType::Action ? kAccent : kTextDim, a),
                       kTextSize, draw::Align::Left, false);

            std::string value;
            if (s.isKeybind) {
                if (listeningKey_ && keybindTarget_ == &module) {
                    value = "<press key>";
                } else {
                    value = gameinput::keyName(s.asInt());
                }
            } else {
                value = s.valueText();
            }
            draw::text(row, value, fade(hover ? kAccent : kText, a), kTextSize,
                       draw::Align::Right, false);

            if (hover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                if (s.isKeybind) {
                    listeningKey_ = true;
                    keybindTarget_ = &module;
                } else {
                    s.stepUp();
                }
            }
            if (hover && gameinput::rightClickAvailable()) {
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

        draw::fillRect(draw::Rect{x, y, w, h}, fade(draw::Color::rgba(0x0A0C10F2), a));
        draw::strokeRect(draw::Rect{x, y, w, h}, fade(kBorder, a), 1.0f);
        draw::text(draw::Rect{x + pad, y + pad, w - pad * 2, h - pad * 2}, desc,
                   fade(kText, a), kTextSize, draw::Align::Left, false);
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

        if (!in.leftDown) dragCategory_ = -1;

        // Draw on top of the game. Input is handled inline while drawing, so a
        // click lands on exactly the rectangle that was drawn this frame.
        // A category with no modules gets no window at all: an empty frame is
        // clutter, and the Player category became empty when its NBT rows were
        // removed on request.
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            if (ModuleMgr::get().inCategory(static_cast<Category>(i)).empty()) continue;
            drawWindow(static_cast<Category>(i), in);
        }

        if (hovered_ && showTooltips_) drawTooltip(hoveredRow_, *hovered_);

        // The cursor is drawn by us ONLY while the game still has the mouse
        // captured (release failed, e.g. the ClientInstance check did not pass).
        // Once the OS cursor is visible this fallback must stay off: two cursors
        // on screen is worse than none.
        if (cursorVisible_ && !renderbridge::cursorReleased()) {
            constexpr float k = 5.0f;
            const float a = alphaOf(openFrames_);
            draw::fillRect(draw::Rect{cursorX_ - k, cursorY_, k * 2.0f, 1.0f},
                           fade(kCursor, a));
            draw::fillRect(draw::Rect{cursorX_, cursorY_ - k, 1.0f, k * 2.0f},
                           fade(kCursor, a));
        }
    }

} // namespace mc::modules
