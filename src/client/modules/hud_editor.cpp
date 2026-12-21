//
// Moonlit Client - HUD editor implementation
//
#include "hud_editor.hpp"

#include "../../core/log.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "clickgui.hpp"
#include "config.hpp"
#include "entitylist_module.hpp"
#include "hud.hpp"
#include "itemlist_module.hpp"
#include "blocknbtkeys_module.hpp"
#include "nbtkeys_module.hpp"
#include "ui_common.hpp"

#include <windows.h>

#include <algorithm>

namespace mc::modules {
    namespace {
        // Mock palette (ui_common): green accent, charcoal plate.
        constexpr draw::Color kOutline  = uikit::kAccent;
        constexpr draw::Color kOutlineHot = uikit::kEnabled;
        constexpr draw::Color kPlate    = draw::Color::rgba(0x101418E6);
        constexpr draw::Color kText     = uikit::kText;

        HudEditor* g_instance = nullptr;
    } // namespace

    HudEditor::HudEditor()
        : IModule("HUD Editor", Category::Visual,
                  "HUD要素（ウォーターマーク / ArrayList）をドラッグで移動、"
                  "要素の上でホイールで大きさ変更します。"
                  "位置と大きさは設定として保存されます。Escで閉じます。") {
        // Button, not a toggle: no ON/OFF row, and never restored as open
        // (`enabled` is the window-open flag and is not persisted).
        setPressToOpen(true);
        // The HUD only renders in a world, so editing needs one too.
        setRequiresWorld(true);
        g_instance = this;
    }

    HudEditor* HudEditor::instance() { return g_instance; }

    void HudEditor::onEnable() {
        dragTarget_ = -1;
        // Mutually exclusive with the other windows, same as they are
        // with each other.
        if (auto* gui = ClickGui::instance(); gui && gui->isOpen()) {
            gui->setEnabled(false);
        }
        if (auto* list = ItemList::instance(); list && list->isOpen()) {
            list->requestClose();
        }
        if (auto* entities = EntityList::instance();
            entities && entities->isOpen()) {
            entities->requestClose();
        }
        if (auto* nbtkeys = NbtKeys::instance();
            nbtkeys && nbtkeys->isOpen()) {
            nbtkeys->requestClose();
        }
        if (auto* block = BlockNbtKeys::instance();
            block && block->isOpen()) {
            block->requestClose();
        }
        log::info("HUD Editor: 開きました");
    }

    void HudEditor::onDisable() {
        dragTarget_ = -1;
        log::info("HUD Editor: 閉じました");
    }

    bool HudEditor::handleKey(int vk) {
        if (!enabled()) return false;
        if (vk == VK_ESCAPE) {
            setEnabled(false);
            return true;
        }
        return false;
    }

    void HudEditor::onRenderPost() {
        using namespace draw;
        auto* hud = HudModule::instance();
        if (!hud) return;
        const auto screenSize = virtualScreen();
        if (screenSize.w <= 1.0f) return;
        const auto& in = gameinput::state();

        // Element rectangles as drawn last frame. When the ArrayList is
        // empty (nothing enabled / hidden) fall back to a placeholder
        // plate at its anchor so it can still be grabbed.
        Rect rects[2] = {hud->watermarkRect(), hud->arrayListRect()};
        const char* labels[2] = {"Watermark", "ArrayList"};
        if (rects[1].w <= 1.0f || rects[1].h <= 1.0f) {
            const float w = 90.0f;
            const float x = hud->arrayListX() > 0.0f
                                ? hud->arrayListX()
                                : screenSize.w - w - 3.0f;
            rects[1] = Rect{x, hud->arrayListY(), w, 14.0f};
        }
        if (rects[0].w <= 1.0f) rects[0] = Rect{hud->watermarkX(),
                                                hud->watermarkY(), 110.0f, 14.0f};

        // ---- wheel resize: hovered (or dragged) element scales
        {
            const float wheel = gameinput::wheelAvailable();
            if (wheel != 0.0f) {
                int target = dragTarget_;
                if (target < 0) {
                    for (int i = 1; i >= 0; --i) {
                        if (rects[i].contains(in.mouseX, in.mouseY)) {
                            target = i;
                            break;
                        }
                    }
                }
                if (target >= 0) {
                    gameinput::consumeWheel();
                    const float step = wheel > 0.0f ? 0.1f : -0.1f;
                    if (target == 0) {
                        hud->setWatermarkScale(std::clamp(
                            hud->watermarkScale() + step, 0.5f, 3.0f));
                    } else {
                        hud->setArrayListScale(std::clamp(
                            hud->arrayListScale() + step, 0.5f, 3.0f));
                    }
                    config::save();
                    log::info("HUD Editor: {} scale {:.1f}", labels[target],
                              target == 0 ? hud->watermarkScale()
                                          : hud->arrayListScale());
                }
            }
        }

        // ---- dragging
        if (dragTarget_ < 0 && in.leftPressed &&
            gameinput::leftClickAvailable()) {
            for (int i = 1; i >= 0; --i) {  // ArrayList first (drawn later)
                if (!rects[i].contains(in.mouseX, in.mouseY)) continue;
                dragTarget_ = i;
                dragOffsetX_ = in.mouseX - rects[i].x;
                dragOffsetY_ = in.mouseY - rects[i].y;
                gameinput::consumeLeftClick();
                break;
            }
        }
        if (dragTarget_ >= 0) {
            if (in.leftDown) {
                const Rect& r = rects[dragTarget_];
                const float nx = std::clamp(in.mouseX - dragOffsetX_, 0.0f,
                                            std::max(0.0f, screenSize.w - r.w));
                const float ny = std::clamp(in.mouseY - dragOffsetY_, 0.0f,
                                            std::max(0.0f, screenSize.h - r.h));
                if (dragTarget_ == 0) {
                    hud->setWatermarkPos(nx, ny);
                } else {
                    // 0 is the "auto right edge" sentinel; a dragged
                    // position is always explicit.
                    hud->setArrayListPos(std::max(1.0f, nx), ny);
                }
                rects[dragTarget_].x = nx;
                rects[dragTarget_].y = ny;
            } else {
                // Save once, on release -- not every drag frame.
                config::save();
                log::info("HUD Editor: {} を ({:.0f}, {:.0f}) に保存しました",
                          labels[dragTarget_], rects[dragTarget_].x,
                          rects[dragTarget_].y);
                dragTarget_ = -1;
            }
        }

        // ---- overlay: outlines + labels + hint
        for (int i = 0; i < 2; ++i) {
            const bool hot = dragTarget_ == i ||
                             rects[i].contains(in.mouseX, in.mouseY);
            strokeRect(rects[i], hot ? kOutlineHot : kOutline, 1.0f);
            const float labelY = rects[i].y >= 14.0f ? rects[i].y - 13.0f
                                                     : rects[i].bottom() + 1.0f;
            const float scale =
                i == 0 ? hud->watermarkScale() : hud->arrayListScale();
            const std::string label =
                std::string(labels[i]) + " x" +
                std::to_string(static_cast<int>(scale * 10.0f) / 10) + "." +
                std::to_string(static_cast<int>(scale * 10.0f) % 10);
            const float labelW = measureText(label, 8.0f) + 8.0f;
            uikit::roundedBox(Rect{rects[i].x, labelY, labelW, 12.0f}, kPlate,
                           uikit::kBorder, 1.0f, uikit::kRadiusControl);
            text(Rect{rects[i].x + 3.0f, labelY, labelW - 4.0f, 12.0f},
                 label, kText, 8.0f, Align::Left, true);
        }
        const char* hint =
            "HUD Editor: ドラッグで移動 / 要素の上でホイールで大きさ / "
            "Esc: CLOSE";
        const float hintW = measureText(hint, 9.0f) + 12.0f;
        const Rect hintRect{(screenSize.w - hintW) / 2.0f, 6.0f, hintW, 16.0f};
        uikit::roundedBox(hintRect, kPlate, uikit::kBorder, 1.0f,
                       uikit::kRadiusRow);
        text(hintRect, hint, kText, 9.0f, Align::Center, true);
    }

} // namespace mc::modules
