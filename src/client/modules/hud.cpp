//
// Moonlit Client - HUD (watermark + ArrayList)
//
#include "hud.hpp"

#include "../draw/draw.hpp"
#include "../version.hpp"

#include <algorithm>
#include <format>
#include <string>
#include <unordered_map>
#include <vector>

namespace mc::modules {
    namespace {
        constexpr float kTextSize = 9.0f;

        constexpr draw::Color kText   = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kDim    = draw::Color::rgba(0x96A0B4FF);
        constexpr draw::Color kAccent = draw::Color::rgba(0x4FC3F7FF);
        constexpr draw::Color kBar    = draw::Color::rgba(0x14161CD0);
        constexpr draw::Color kShadow = draw::Color::rgba(0x000000A0);

        // The game's text measurement is a GAME CALL and costs about 1 ms per call
        // on this build. The HUD used to measure the watermark and every module
        // name on every frame -- ~11 calls -- which alone put 12 ms on a frame
        // (measured: perf/mod HUD=12.03ms while the game's own render was 0.81ms).
        // These strings never change, so each width is measured once. The result
        // is in DESIGN units, so a uiScale change does not invalidate it.
        std::unordered_map<std::string, float> g_widths;

        [[nodiscard]] float widthOf(const std::string& text, float size) {
            const auto it = g_widths.find(text);
            if (it != g_widths.end()) return it->second;
            const float w = draw::measureText(text, size);
            g_widths.emplace(text, w);
            return w;
        }

        HudModule* g_instance = nullptr;
    } // namespace

    HudModule::HudModule()
        : IModule("HUD", Category::Visual,
                  "画面左上にウォーターマーク、右端に有効なモジュール名を表示します。"
                  "HUD を無効にすると両方消えます。") {
        addBool("Show ArrayList", &showArrayList_, "有効なモジュール名の一覧を表示");
        g_instance = this;
    }

    HudModule* HudModule::instance() { return g_instance; }

    void HudModule::onRenderPost() {
        // The watermark is OUTSIDE the ArrayList gate: turning the list off must
        // not remove the client's mark.
        drawWatermark();
        if (!showArrayList_) return;
        drawArrayList();
        // A -Wextra-clean reminder that the palette is shared by both halves.
        (void)kShadow;
    }

    void HudModule::drawWatermark() {
        using namespace draw;

        // Design units: the draw layer converts once (draw::uiScale).
        const auto screenSize = virtualScreen();
        if (screenSize.w <= 1.0f) return;

        const std::string name{mc::kClientName};
        const std::string version{"v" + std::string{mc::kClientVersion}};
        const float nameW = widthOf(name, kTextSize + 1.0f);
        const float verW  = widthOf(version, kTextSize);
        const float lineH = lineHeight(kTextSize + 1.0f);
        const float padX  = 5.0f;
        const float x = 4.0f;
        const float y = 4.0f;

        // A thin plate behind the text keeps it readable over bright terrain
        // (the same reason the game's own HUD uses a dark background).
        const Rect plate{x, y, padX * 2.0f + nameW + 6.0f + verW, lineH + 2.0f};
        fillRect(plate, kBar);
        fillRect(Rect{x, y, 1.5f, plate.h}, kAccent);

        text(Rect{x + padX, y + 1.0f, nameW, lineH}, name, kText, kTextSize + 1.0f,
             Align::Left, true);
        text(Rect{x + padX + nameW + 6.0f, y + 1.5f, verW, lineH}, version, kDim, kTextSize,
             Align::Left, true);
    }

    void HudModule::drawArrayList() {
        using namespace draw;

        struct Entry {
            std::string name;
            float       width;
        };
        std::vector<Entry> entries;
        for (const auto& m : ModuleMgr::get().all()) {
            if (!m->enabled()) continue;
            if (m->name() == "HUD") continue;  // the HUD itself is not listed
            entries.push_back(Entry{m->name(), widthOf(m->name(), kTextSize)});
        }
        std::sort(entries.begin(), entries.end(),
                  [](const Entry& a, const Entry& b) { return a.width > b.width; });

        const auto screenSize = virtualScreen();
        if (screenSize.w <= 1.0f) return;
        const float lineH = lineHeight(kTextSize) + 1.0f;
        float y = 4.0f;
        for (const auto& e : entries) {
            const float w = e.width + 10.0f;
            const float x = screenSize.w - w - 3.0f;
            fillRect(Rect{x, y, w, lineH}, kBar);
            fillRect(Rect{x, y, 1.5f, lineH}, kAccent);
            text(Rect{x + 5.0f, y, w - 6.0f, lineH}, e.name, kText, kTextSize,
                 Align::Left, true);
            y += lineH;
        }
    }

} // namespace mc::modules
