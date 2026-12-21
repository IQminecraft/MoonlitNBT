#pragma once
//
// Moonlit Client - shared settings-UI components (mock: Space
// she-ding-uimotuku, ~/workspace/proactivity/settings-ui-mock)
// ----------------------------------------------------------------
// ONE implementation of the sidebar + module list + detail panel,
// used by BOTH the main-menu settings window (settings_window) and
// the in-world ClickGui (clickgui). Before 2026-12-21 the two files
// each carried a near-verbatim copy of this panel (palette, radii,
// badge, wrap, pill, sidebar, list, detail, settings rows), so every
// visual fix had to be made twice and the copies had already drifted
// (pill behaviour, panel minimum height). The shells now only own
// their open/close state and the host callbacks below; everything
// drawn comes from here, so the two UIs cannot diverge again.
//
// Geometry: the mock is 864 CSS px wide with a 430px-minimum body;
// the panel here is 440 design units wide with a 292-unit minimum
// body (854x480 canvas, see draw.hpp). It was 540 wide with no
// minimum height until 2026-12-21, which read as a wide, short
// slab in game ("横長すぎる / もっと縦も長くて良い"), so the
// panel is now narrower and taller than the mock ratio. Radii map
// as panel 16->10, row/toast 10->6, category/input/button 8->5,
// pill fully round (h/2). Colours are the mock's exact hex values.
//
// Performance contract (the "settings is heavy" fix, 2026-12-21):
// building this panel must not call the game per frame for anything
// static. Text widths go through draw::measureText, which caches
// (a game measure call measured ~1 ms on this build; the old
// per-character description wrap alone cost >100 ms per build).
// Wrapped description lines are cached here. The menu shell builds
// once per frame and the bridge replays the recorded commands at
// every flushText instead of rebuilding (draw::snapshotQueue).
//
#include "module.hpp"

#include "../../core/log.hpp"
#include "../binds.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "../draw/render_bridge.hpp"

#include <windows.h>

#include <algorithm>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mc::modules::uikit {

    // ---- geometry (design units; mock px x 0.625) -------------------
    inline constexpr float kPanelW      = 440.0f;
    inline constexpr float kSidebarW    = 96.0f;
    inline constexpr float kTitleH      = 26.0f;
    inline constexpr float kFooterH     = 20.0f;
    inline constexpr float kCatRowH     = 32.0f;
    inline constexpr float kRowH        = 30.0f;
    inline constexpr float kDetailHeadH = 32.0f;
    inline constexpr float kSettingH    = 18.0f;
    inline constexpr float kPad         = 8.0f;
    inline constexpr float kTextSize    = 10.0f;   // mock 16
    inline constexpr float kPillW       = 60.0f;
    // Minimum body height so few-module categories still get a
    // tall panel instead of collapsing to the content height.
    inline constexpr float kMinBodyH    = 292.0f;

    // ---- radii (mock 16 / 10 / 8 / full, x 0.625) -------------------
    inline constexpr float kRadiusPanel   = 10.0f;
    inline constexpr float kRadiusRow     = 6.0f;
    inline constexpr float kRadiusControl = 5.0f;
    // Pills/badges: radius = h/2 at the call site (fully round).

    // ---- palette (mock hex, verbatim) -------------------------------
    inline constexpr draw::Color kPanel    = draw::Color::rgba(0x101418FF);
    inline constexpr draw::Color kSidebar  = draw::Color::rgba(0x0C1014FF);
    inline constexpr draw::Color kTitle    = draw::Color::rgba(0x1D2B22FF);
    inline constexpr draw::Color kBorder   = draw::Color::rgba(0x3E5C48FF);
    inline constexpr draw::Color kAccent   = draw::Color::rgba(0x6FCF97FF);
    inline constexpr draw::Color kCatSel   = draw::Color::rgba(0x22392CFF);
    inline constexpr draw::Color kRow      = draw::Color::rgba(0x1A2028FF);
    inline constexpr draw::Color kRowHover = draw::Color::rgba(0x26313EFF);
    inline constexpr draw::Color kText     = draw::Color::rgba(0xE8ECF4FF);
    inline constexpr draw::Color kTextDim  = draw::Color::rgba(0x98A2B4FF);
    inline constexpr draw::Color kEnabled  = draw::Color::rgba(0x8CE99AFF);
    inline constexpr draw::Color kPillOn   = draw::Color::rgba(0x2E7D4FFF);
    inline constexpr draw::Color kPillOff  = draw::Color::rgba(0x2A313CFF);
    inline constexpr draw::Color kField    = draw::Color::rgba(0x0D1117FF);
    inline constexpr draw::Color kFocus    = draw::Color::rgba(0x2B4A3AFF);
    inline constexpr draw::Color kWarn     = draw::Color::rgba(0xFFB74DFF);
    // World-required module while not in a world: grey, toggle refused.
    inline constexpr draw::Color kUnavailable    = draw::Color::rgba(0x5A6270FF);
    inline constexpr draw::Color kRowUnavailable = draw::Color::rgba(0x14161CFF);

    [[nodiscard]] inline float alphaOf(float frames) {
        return std::clamp(frames / 6.0f, 0.0f, 1.0f);
    }
    [[nodiscard]] inline draw::Color fade(draw::Color c, float a) {
        return c.withAlpha(c.a * a);
    }
    [[nodiscard]] inline bool intersects(float y, float h,
                                         const draw::Rect& view) {
        return y + h > view.y && y < view.bottom();
    }
    [[nodiscard]] inline bool categoryHasModules(Category c) {
        return !ModuleMgr::get().inCategory(c).empty();
    }

    // Rounded box with a 1px border: outer rounded fill in the border
    // colour, inner rounded fill inset by 1.
    inline void roundedBox(const draw::Rect& r, draw::Color fill,
                           draw::Color border, float alpha, float radius,
                           draw::Corners corners = draw::Corners::All) {
        draw::fillRoundedRect(r, fade(border, alpha), radius, corners);
        draw::fillRoundedRect(
            draw::Rect{r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 2.0f},
            fade(fill, alpha), radius > 1.0f ? radius - 1.0f : radius,
            corners, /*fringe=*/false);
    }

    // Grey pre-world badge (※ワールド生成前にON必須) after a module
    // name; returns the width used (0 = no badge).
    inline float drawPreWorldBadge(const IModule& module, float x, float cy,
                                   float rowH, float alpha) {
        const std::string& badge = module.preWorldBadge();
        if (badge.empty()) return 0.0f;
        const float w = draw::measureText(badge, 8.0f) + 12.0f;
        const draw::Rect r{x, cy + (rowH - 14.0f) * 0.5f, w, 14.0f};
        roundedBox(r, kPillOff, kBorder, alpha, r.h * 0.5f);
        draw::text(r, badge, fade(kTextDim, alpha), 8.0f,
                   draw::Align::Center, false);
        return w;
    }

    // UTF-8 aware wrap for the detail description (max 3 lines),
    // CACHED by (text, width, size). The uncached version measured
    // the growing line once per character through a ~1 ms game call
    // and ran twice per build (contentHeight + drawDetail) in both
    // UIs -- the single largest cost of opening the settings.
    inline const std::vector<std::string>& wrapText(const std::string& text,
                                                    float width, float size) {
        static std::unordered_map<std::string, std::vector<std::string>>
            cache;
        std::string key = text;
        key += '@';
        key += std::to_string(static_cast<int>(width * 2.0f));
        key += '@';
        key += std::to_string(static_cast<int>(size * 10.0f));
        if (const auto it = cache.find(key); it != cache.end())
            return it->second;
        if (cache.size() >= 64) cache.clear();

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
            if (!line.empty() && draw::measureText(next, size) > width) {
                lines.push_back(line);
                if (lines.size() >= 3) break;
                line = text.substr(i, len);
            } else {
                line = std::move(next);
            }
            i += len;
        }
        if (!line.empty() && lines.size() < 3) lines.push_back(line);
        return cache.emplace(std::move(key), std::move(lines))
            .first->second;
    }

    // ------------------------------------------------------------ state
    // Everything the panel itself remembers between frames. The
    // shells embed one of these instead of duplicating the fields.
    struct PanelState {
        float    x{0.0f};
        float    y{0.0f};
        bool     initialised{false};
        float    scroll{0.0f};
        bool     dragging{false};
        float    dragOffsetX{0.0f};
        float    dragOffsetY{0.0f};
        Category category{Category::Visual};
        IModule* detail{};  // nullptr = module list
        bool     listeningKey{false};
        IModule* keybindTarget{};
        std::string listeningBind;  // .bind name being captured
        float    openFrames{0.0f};

        void openDetail(IModule* module) {
            if (detail && detail->textEditing()) detail->commitTextEdit();
            detail = module;
            scroll = 0.0f;
            listeningKey = false;
            keybindTarget = nullptr;
            listeningBind.clear();
        }
        void closeDetail() {
            if (detail && detail->textEditing()) detail->commitTextEdit();
            detail = nullptr;
            scroll = 0.0f;
            listeningKey = false;
            keybindTarget = nullptr;
            listeningBind.clear();
        }
        // Drop transient capture state (window closed / disabled).
        void resetCapture() {
            if (detail && detail->textEditing()) detail->commitTextEdit();
            dragging = false;
            listeningKey = false;
            keybindTarget = nullptr;
            listeningBind.clear();
        }
    };

    // ------------------------------------------------------------- host
    // How the two shells differ. Everything else is shared.
    enum class PanelMode {
        Menu,   // main-menu settings: press-to-open / ClickGui rows
                // open their detail page (cannot run from the menu)
        World,  // in-world ClickGui: press-to-open rows open their
                // window; the ClickGui's own pill closes the GUI
    };
    struct PanelHost {
        PanelMode mode{PanelMode::Menu};
        IModule*  self{};  // the ClickGui module (its row is special)
        void*     ctx{};
        // Close the whole panel (title x / Esc at list level).
        void (*onClose)(void* ctx){};
        // World mode: open a press-to-open module's own window.
        void (*openPressToOpen)(void* ctx, IModule& module){};
        // World mode tooltip: hovered list row is reported here.
        IModule**   hoveredOut{};
        draw::Rect* hoveredRowOut{};
        // Menu mode: publish the panel rect as the click-through
        // guard for the game's own menu buttons underneath.
        bool setBlockedRect{false};
        float minPanelH{160.0f};
        // First open: centre the panel (menu) instead of keeping the
        // shell-provided x/y (ClickGui: centred x, y = 36).
        bool centerInitial{false};
        // Log tag for keybind capture ("settings" / "ClickGui").
        const char* logTag{"settings"};
    };

    // Right-pane content height (list or detail), for panel sizing
    // and scrolling.
    [[nodiscard]] inline float contentHeight(const PanelState& st) {
        if (st.detail) {
            float h = kPad + kDetailHeadH;
            if (!st.detail->description().empty()) {
                const auto vs = draw::virtualScreen();
                const float paneW =
                    (vs.w > 0.0f ? std::clamp(vs.w - 16.0f, 320.0f, kPanelW)
                                  : kPanelW) -
                    kSidebarW - kPad * 2;
                h += 13.0f * static_cast<float>(
                                 wrapText(st.detail->description(), paneW,
                                          8.5f)
                                     .size());
            }
            h += kSettingH *
                 static_cast<float>(st.detail->settings().size());
            h += st.detail->customSettingsHeight();
            return h + kPad;
        }
        return kPad * 2 +
               kRowH * static_cast<float>(
                           ModuleMgr::get().inCategory(st.category).size());
    }

    // Key events while the panel is open. A focused text field owns
    // the keyboard first; then keybind capture; Esc goes
    // detail -> list -> close (host.onClose). Returns true when
    // consumed. Shell-specific keys (Insert-to-close on the menu,
    // classic-mode Esc) stay in the shells.
    inline bool handlePanelKey(PanelState& st, const PanelHost& host,
                               int vk) {
        if (st.detail && st.detail->textEditing() &&
            st.detail->handleKey(vk)) {
            return true;
        }
        if (st.listeningKey) {
            if (vk != VK_ESCAPE && !st.listeningBind.empty()) {
                binds::set(st.listeningBind, vk);
                log::info("bind: {} のキーバインドを {} に設定",
                          st.listeningBind, gameinput::keyName(vk));
            } else if (vk != VK_ESCAPE && st.keybindTarget) {
                st.keybindTarget->setKeybind(vk);
                log::info("{}: {} のキーバインドを {} に設定", host.logTag,
                          st.keybindTarget->name(),
                          gameinput::keyName(vk));
            }
            st.listeningKey = false;
            st.keybindTarget = nullptr;
            st.listeningBind.clear();
            return true;
        }
        if (vk == VK_ESCAPE) {
            if (st.detail) st.closeDetail();
            else if (host.onClose) host.onClose(host.ctx);
            return true;
        }
        return false;
    }

    // -------------------------------------------------------- settings
    // Declarative setting rows (shared by the detail page and the
    // classic ClickGui expansion). Left click steps up / starts
    // keybind capture, right click steps down / clears the bind.
    inline void drawSettings(PanelState& st, IModule& module, float x,
                             float y, float width,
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
                                      kRadiusControl);
            draw::text(draw::Rect{row.x + 4.0f, row.y, row.w - 8.0f, row.h},
                       s.name,
                       fade(worldOnly ? kUnavailable
                            : s.type == SettingType::Action ? kAccent
                                                            : kTextDim,
                            alpha),
                       kTextSize, draw::Align::Left, false);
            std::string value;
            if (worldOnly) {
                value = "IN WORLD ONLY";
            } else if (!s.bindName.empty()) {
                value = (st.listeningKey && st.listeningBind == s.bindName)
                            ? "<press key>"
                            : gameinput::keyName(binds::get(s.bindName));
            } else if (s.isKeybind) {
                value = (st.listeningKey && st.keybindTarget == &module &&
                         st.listeningBind.empty())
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
                    st.listeningKey = true;
                    st.keybindTarget = nullptr;
                    st.listeningBind = s.bindName;
                } else if (s.isKeybind) {
                    st.listeningKey = true;
                    st.keybindTarget = &module;
                    st.listeningBind.clear();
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

    namespace detail {

        // ON/off (or 開く / 実行 / 入場後 / Insert) pill; returns true
        // when a click on it was consumed.
        inline bool drawPill(PanelState& st, const PanelHost& host,
                             IModule& module, const draw::Rect& pill,
                             const gameinput::State& in, bool handleInput,
                             float alpha) {
            const bool unavailable =
                module.requiresWorld() && !renderbridge::inWorld();
            const bool isSelf = &module == host.self;
            const bool button = module.pressToOpen();
            const bool action = module.actionButton();
            const bool on = !button && !action && !isSelf && module.enabled();
            const bool hover = pill.contains(in.mouseX, in.mouseY);
            roundedBox(pill,
                       unavailable || isSelf ? kRowUnavailable
                       : on || action        ? kPillOn
                       : hover               ? kRowHover
                                             : kPillOff,
                       kBorder, alpha, pill.h * 0.5f);
            const char* label = unavailable ? "IN WORLD"
                                : isSelf    ? "Insert"
                                : action    ? "RUN"
                                : button    ? "OPEN"
                                : on        ? "ON"
                                            : "off";
            draw::text(pill, label,
                       fade(unavailable || isSelf ? kUnavailable
                            : on || button || action ? kText
                                                     : kTextDim,
                            alpha),
                       kTextSize, draw::Align::Center, false);
            if (handleInput && hover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                if (unavailable) {
                    // Cannot run here: open the detail page so the
                    // settings can still be prepared.
                    if (st.detail != &module) st.openDetail(&module);
                    log::info("{}: {} はワールド入場後に使用できます",
                              host.logTag, module.name());
                } else if (isSelf) {
                    if (host.mode == PanelMode::World) {
                        module.setEnabled(false);  // pill closes the GUI
                    } else if (st.detail != &module) {
                        st.openDetail(&module);
                    }
                } else if (button) {
                    if (host.mode == PanelMode::World &&
                        host.openPressToOpen) {
                        host.openPressToOpen(host.ctx, module);
                    } else if (st.detail != &module) {
                        // Menu: never toggles a press-to-open gate.
                        st.openDetail(&module);
                    }
                } else if (action) {
                    module.setEnabled(true);  // runs once, switches off
                } else {
                    module.toggle();
                }
                return true;
            }
            return false;
        }

        inline void drawSidebar(PanelState& st, const draw::Rect& body,
                                const gameinput::State& in, bool handleInput,
                                float alpha) {
            const draw::Rect side{body.x + 1.0f, body.y, kSidebarW - 1.0f,
                                  body.h};
            draw::fillRect(side, fade(kSidebar, alpha));
            draw::fillRect(
                draw::Rect{side.right() - 1.0f, side.y, 1.0f, side.h},
                fade(kBorder, alpha));
            float cy = side.y + kPad;
            for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
                const auto category = static_cast<Category>(i);
                if (!categoryHasModules(category)) continue;
                const draw::Rect row{side.x + 4.0f, cy, kSidebarW - 8.0f,
                                     kCatRowH - 4.0f};
                const bool selected = category == st.category;
                const bool hover = row.contains(in.mouseX, in.mouseY);
                if (selected || hover)
                    draw::fillRoundedRect(
                        row, fade(selected ? kCatSel : kRowHover, alpha),
                        kRadiusControl);
                if (selected)
                    draw::fillRoundedRect(
                        draw::Rect{row.x, row.y + 3.0f, 3.0f, row.h - 6.0f},
                        fade(kAccent, alpha), 1.5f);
                draw::text(
                    draw::Rect{row.x + 10.0f, row.y, row.w - 12.0f, row.h},
                    categoryName(category),
                    fade(selected ? kEnabled : kText, alpha), kTextSize,
                    draw::Align::Left, false);
                if (handleInput && hover &&
                    gameinput::leftClickAvailable()) {
                    gameinput::consumeLeftClick();
                    if (category != st.category || st.detail) {
                        st.category = category;
                        st.closeDetail();
                    }
                }
                cy += kCatRowH;
            }
        }

        inline void drawModuleList(PanelState& st, const PanelHost& host,
                                   const draw::Rect& pane,
                                   const gameinput::State& in,
                                   bool handleInput, float alpha) {
            float cy = pane.y + kPad - st.scroll;
            for (auto* m : ModuleMgr::get().inCategory(st.category)) {
                const draw::Rect row{pane.x + kPad, cy, pane.w - kPad * 2,
                                     kRowH - 4.0f};
                if (intersects(cy, kRowH, pane)) {
                    const bool unavailable =
                        m->requiresWorld() && !renderbridge::inWorld();
                    const bool hover = row.contains(in.mouseX, in.mouseY) &&
                                       in.mouseY >= pane.y &&
                                       in.mouseY < pane.bottom();
                    draw::fillRoundedRect(
                        row,
                        fade(unavailable ? kRowUnavailable
                             : hover     ? kRowHover
                                         : kRow,
                             alpha),
                        kRadiusRow);
                    if (hover && host.hoveredOut) {
                        *host.hoveredOut = m;
                        if (host.hoveredRowOut) *host.hoveredRowOut = row;
                    }
                    const bool button = m->pressToOpen();
                    const float nameW =
                        draw::measureText(m->name(), kTextSize);
                    draw::text(
                        draw::Rect{row.x + 8.0f, row.y,
                                   row.w - kPillW - 24.0f, row.h},
                        m->name(),
                        fade(unavailable ? kUnavailable
                             : !button && !m->actionButton() &&
                                       m != host.self && m->enabled()
                                   ? kEnabled
                                   : kText,
                             alpha),
                        kTextSize, draw::Align::Left, false);
                    drawPreWorldBadge(*m, row.x + 14.0f + nameW, row.y,
                                      row.h, alpha);
                    draw::text(draw::Rect{row.right() - kPillW - 16.0f,
                                          row.y, 12.0f, row.h},
                               ">", fade(kTextDim, alpha), kTextSize,
                               draw::Align::Center, false);
                    const draw::Rect pill{row.right() - kPillW - 4.0f,
                                          row.y + 2.0f, kPillW,
                                          row.h - 4.0f};
                    const bool pillClicked = drawPill(
                        st, host, *m, pill, in, handleInput && hover, alpha);
                    if (!pillClicked && handleInput && hover &&
                        gameinput::leftClickAvailable()) {
                        gameinput::consumeLeftClick();
                        st.openDetail(m);
                    }
                    if (handleInput && hover &&
                        gameinput::rightClickAvailable()) {
                        gameinput::consumeRightClick();
                        st.openDetail(m);
                    }
                }
                cy += kRowH;
            }
        }

        inline void drawDetail(PanelState& st, const PanelHost& host,
                               const draw::Rect& pane,
                               const gameinput::State& in, bool handleInput,
                               float alpha) {
            IModule& module = *st.detail;
            const bool mouseInPane = pane.contains(in.mouseX, in.mouseY);
            float cy = pane.y + kPad - st.scroll;
            const float x = pane.x + kPad;
            const float width = pane.w - kPad * 2;

            // Header: back button + name + badge + pill.
            if (intersects(cy, kDetailHeadH, pane)) {
                const draw::Rect back{x, cy + 2.0f, 62.0f,
                                      kDetailHeadH - 6.0f};
                const bool backHover = back.contains(in.mouseX, in.mouseY) &&
                                       mouseInPane;
                roundedBox(back, backHover ? kRowHover : kRow, kBorder,
                           alpha, kRadiusControl);
                draw::text(back, "< BACK", fade(kText, alpha), kTextSize,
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
                (void)drawPill(st, host, module, pill, in,
                               handleInput && mouseInPane, alpha);
                if (handleInput && backHover &&
                    gameinput::leftClickAvailable()) {
                    gameinput::consumeLeftClick();
                    st.closeDetail();
                    return;
                }
            }
            cy += kDetailHeadH;

            if (!module.description().empty()) {
                const auto& lines =
                    wrapText(module.description(), width, 8.5f);
                for (const auto& line : lines) {
                    if (intersects(cy, 13.0f, pane))
                        draw::text(draw::Rect{x, cy, width, 13.0f}, line,
                                   fade(kTextDim, alpha), 8.5f,
                                   draw::Align::Left, false);
                    cy += 13.0f;
                }
            }

            float used = 0.0f;
            drawSettings(st, module, x, cy, width, in, &used,
                         handleInput && mouseInPane, alpha);
            cy += used;

            const float customH = module.customSettingsHeight();
            if (customH > 0.0f && intersects(cy, customH, pane)) {
                // Clicks only while the mouse is inside the pane, so a
                // scrolled-out editor button can never be hit invisibly.
                module.renderCustomSettings(x, cy, width,
                                            handleInput && mouseInPane,
                                            alpha);
            }
        }

    } // namespace detail

    // ------------------------------------------------------------ panel
    // Draw the whole panel (chrome + sidebar + list/detail + footer)
    // with inline input when handleInput. Returns the panel rect
    // (empty when the close button closed it this frame). The caller
    // positions st.x/st.y on first use (st.initialised) and advances
    // st.openFrames; alpha is alphaOf(openFrames).
    inline draw::Rect renderPanel(PanelState& st, const PanelHost& host,
                                  bool handleInput, float alpha) {
        const auto& in = gameinput::state();
        const auto vs = draw::virtualScreen();

        // Any click while a text field is focused first commits the
        // edit and drops focus (the click itself is NOT consumed, so
        // the button under it still works). Without this, typing a
        // FlatLayers count left the keyboard captured and other
        // buttons/keys looked dead until Esc/Enter. Clicking the
        // field itself re-focuses it later in this same frame.
        if (handleInput && st.detail && st.detail->textEditing() &&
            (gameinput::leftClickAvailable() ||
             gameinput::rightClickAvailable())) {
            st.detail->commitTextEdit();
        }

        if (!categoryHasModules(st.category)) {
            for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
                if (categoryHasModules(static_cast<Category>(i))) {
                    st.category = static_cast<Category>(i);
                    break;
                }
            }
        }

        const float panelW = vs.w > 0.0f
                                 ? std::clamp(vs.w - 16.0f, 320.0f, kPanelW)
                                 : kPanelW;
        const float bodyH = contentHeight(st);
        float sidebarH = kPad * 2;
        for (int i = 0; i < static_cast<int>(Category::Count); ++i) {
            if (categoryHasModules(static_cast<Category>(i)))
                sidebarH += kCatRowH;
        }
        const float wantH =
            kTitleH + std::max({bodyH, sidebarH, kMinBodyH}) + kFooterH;
        const float maxPanelH =
            vs.h > 0.0f ? std::max(host.minPanelH, vs.h - 16.0f) : wantH;
        const float panelH = std::min(wantH, maxPanelH);
        const float viewH = panelH - kTitleH - kFooterH;

        if (!st.initialised) {
            if (host.centerInitial) {
                st.x = vs.w > 0.0f ? (vs.w - panelW) * 0.5f : 24.0f;
                st.y = vs.h > 0.0f
                           ? std::max(8.0f, (vs.h - panelH) * 0.5f)
                           : 24.0f;
            }
            st.initialised = true;
        }
        if (vs.w > 0.0f)
            st.x = std::clamp(st.x, 0.0f, std::max(0.0f, vs.w - panelW));
        if (vs.h > 0.0f)
            st.y = std::clamp(st.y, 0.0f, std::max(0.0f, vs.h - panelH));

        draw::Rect panel{st.x, st.y, panelW, panelH};
        if (host.setBlockedRect)
            gameinput::setBlockedRect(panel.x, panel.y, panel.w, panel.h);
        const draw::Rect title{st.x, st.y, panelW, kTitleH};
        const draw::Rect closeBtn{panel.right() - kTitleH, st.y, kTitleH,
                                  kTitleH};

        const float maxScroll = std::max(0.0f, bodyH - viewH);
        if (handleInput && panel.contains(in.mouseX, in.mouseY) &&
            maxScroll > 0.0f) {
            const float wheel = gameinput::wheelAvailable();
            if (wheel != 0.0f) {
                gameinput::consumeWheel();
                st.scroll =
                    std::clamp(st.scroll - wheel * kRowH, 0.0f, maxScroll);
            }
        }
        st.scroll = std::clamp(st.scroll, 0.0f, maxScroll);

        // Chrome input first, so title/close clicks cannot also land
        // on a row underneath in the same frame.
        const bool closeHover = closeBtn.contains(in.mouseX, in.mouseY);
        if (handleInput && closeHover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            if (host.onClose) host.onClose(host.ctx);
            return draw::Rect{};
        }
        if (handleInput && title.contains(in.mouseX, in.mouseY) &&
            !closeHover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            st.dragging = true;
            st.dragOffsetX = in.mouseX - st.x;
            st.dragOffsetY = in.mouseY - st.y;
        }
        if (handleInput && st.dragging && in.leftDown) {
            st.x = in.mouseX - st.dragOffsetX;
            st.y = in.mouseY - st.dragOffsetY;
            if (vs.w > 0.0f)
                st.x = std::clamp(st.x, 0.0f,
                                  std::max(0.0f, vs.w - panelW));
            if (vs.h > 0.0f)
                st.y = std::clamp(st.y, 0.0f,
                                  std::max(0.0f, vs.h - panelH));
            panel = draw::Rect{st.x, st.y, panelW, panelH};
            if (host.setBlockedRect)
                gameinput::setBlockedRect(panel.x, panel.y, panel.w,
                                          panel.h);
        }
        if (handleInput && !in.leftDown) st.dragging = false;

        // ---- chrome
        roundedBox(panel, kPanel, kBorder, alpha, kRadiusPanel);
        draw::fillRoundedRect(
            draw::Rect{panel.x + 1.0f, panel.y + 1.0f, panelW - 2.0f,
                       kTitleH - 1.0f},
            fade(kTitle, alpha), kRadiusPanel - 1.0f, draw::Corners::Top);
        draw::fillRect(draw::Rect{panel.x + 1.0f, panel.y + kTitleH - 1.0f,
                                  panelW - 2.0f, 1.0f},
                       fade(kAccent, alpha));
        draw::text(draw::Rect{panel.x + kPad + 2.0f, panel.y,
                              panelW - kTitleH, kTitleH},
                   st.detail ? "Moonlit Settings  /  " + st.detail->name()
                             : std::string("Moonlit Settings"),
                   fade(kText, alpha), 11.0f, draw::Align::Left, false);
        const draw::Rect drawnClose{panel.right() - kTitleH, panel.y,
                                    kTitleH, kTitleH};
        if (drawnClose.contains(in.mouseX, in.mouseY))
            draw::fillRoundedRect(
                draw::Rect{drawnClose.x + 3.0f, drawnClose.y + 3.0f,
                           drawnClose.w - 6.0f, drawnClose.h - 6.0f},
                fade(kRowHover, alpha), kRadiusControl);
        draw::text(drawnClose, "x", fade(kTextDim, alpha), 11.0f,
                   draw::Align::Center, false);

        const draw::Rect body{panel.x, panel.y + kTitleH, panelW, viewH};
        detail::drawSidebar(st, body, in, handleInput, alpha);
        const draw::Rect pane{panel.x + kSidebarW, body.y,
                              panelW - kSidebarW, viewH};
        if (st.detail) detail::drawDetail(st, host, pane, in, handleInput, alpha);
        else detail::drawModuleList(st, host, pane, in, handleInput, alpha);

        // Footer (filled after the body so scrolled content that
        // overflows the viewport is covered, not painted over it).
        const draw::Rect footer{panel.x, panel.bottom() - kFooterH, panelW,
                                kFooterH};
        draw::fillRoundedRect(
            draw::Rect{footer.x + 1.0f, footer.y, panelW - 2.0f,
                       kFooterH - 1.0f},
            fade(kTitle, alpha), kRadiusPanel - 1.0f,
            draw::Corners::Bottom);
        draw::text(draw::Rect{footer.x + kPad + 2.0f, footer.y,
                              panelW - kPad * 2, kFooterH},
                   st.detail ? "Esc: BACK   Right-click: Reset"
                             : "Module: Detail   ON/off: Toggle   Esc: CLOSE",
                   fade(kTextDim, alpha), 8.5f, draw::Align::Left, false);
        if (maxScroll > 0.0f && bodyH > 0.0f) {
            const float thumbH = std::max(16.0f, viewH * viewH / bodyH);
            const float thumbY =
                body.y + (viewH - thumbH) * (st.scroll / maxScroll);
            draw::fillRoundedRect(
                draw::Rect{panel.right() - 4.0f, thumbY, 3.0f, thumbH},
                fade(kBorder, alpha), 1.5f);
        }
        return panel;
    }

    // Small button (FlatLayers editor, classic columns): rounded box
    // + centred label; returns true on a consumed left click.
    inline bool button(const draw::Rect& r, const char* label, float alpha,
                       bool handleInput, bool enabledBtn = true,
                       float textSize = 9.0f) {
        const auto& in = gameinput::state();
        const bool hover = enabledBtn && r.contains(in.mouseX, in.mouseY);
        roundedBox(r, hover ? kRowHover : kRow, kBorder, alpha,
                   kRadiusControl);
        draw::text(r, label, fade(enabledBtn ? kText : kTextDim, alpha),
                   textSize, draw::Align::Center, false);
        if (handleInput && hover && gameinput::leftClickAvailable()) {
            gameinput::consumeLeftClick();
            return true;
        }
        return false;
    }

} // namespace mc::modules::uikit

