//
// Moonlit Client - HUD (watermark + ArrayList)
//
#include "hud.hpp"

#include "../draw/draw.hpp"
#include "../draw/liquid/liquid_host.hpp"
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
        constexpr draw::Color kDim    = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent = draw::Color::rgba(0x6FCF97FF);  // mock green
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
            // Key includes the size: HUD Editor scroll-resize changes it.
            const std::string key =
                text + "@" + std::to_string(static_cast<int>(size * 10.0f));
            const auto it = g_widths.find(key);
            if (it != g_widths.end()) return it->second;
            const float w = draw::measureText(text, size);
            g_widths.emplace(key, w);
            return w;
        }

        HudModule* g_instance = nullptr;
    } // namespace

    HudModule::HudModule()
        : IModule("HUD", Category::Visual,
                  "画面左上にウォーターマーク、右端に有効なモジュール名を表示します。"
                  "HUD を無効にすると両方消えます。") {
        addBool("Show ArrayList", &showArrayList_, "有効なモジュール名の一覧を表示");
        addFloat("Watermark X", &watermarkX_, 0.0f, 4000.0f,
                 "ウォーターマークの横位置 (HUD Editorでドラッグ可)", 1.0f);
        addFloat("Watermark Y", &watermarkY_, 0.0f, 4000.0f,
                 "ウォーターマークの縦位置 (HUD Editorでドラッグ可)", 1.0f);
        addFloat("ArrayList X", &arrayListX_, 0.0f, 4000.0f,
                 "ArrayListの横位置。0で右端に固定 (HUD Editorでドラッグ可)", 1.0f);
        addFloat("ArrayList Y", &arrayListY_, 0.0f, 4000.0f,
                 "ArrayListの縦位置 (HUD Editorでドラッグ可)", 1.0f);
        addFloat("Watermark Scale", &watermarkScale_, 0.5f, 3.0f,
                 "ウォーターマークの大きさ (HUD Editorでホイール可)",
                 0.1f);
        addFloat("ArrayList Scale", &arrayListScale_, 0.5f, 3.0f,
                 "ArrayListの大きさ (HUD Editorでホイール可)", 0.1f);
        g_instance = this;
    }

    HudModule* HudModule::instance() { return g_instance; }

    void HudModule::onRenderPost() {
        // Liquid only: watermark/ArrayList are drawn by the Present
        // path (blur + SDF + DWrite); here only the editor rects are
        // kept up to date. No old-HUD fallback (retired 2026-12-30).
        const bool draw = false;
        // The watermark is OUTSIDE the ArrayList gate: turning the list off must
        // not remove the client's mark.
        drawWatermark(draw);
        if (!showArrayList_) { arrayListRect_ = draw::Rect{}; return; }
        drawArrayList(draw);
        // A -Wextra-clean reminder that the palette is shared by both halves.
        (void)kShadow;
    }

    void HudModule::drawWatermark(bool draw) {
        using namespace draw;

        // Design units: the draw layer converts once (draw::uiScale).
        const auto screenSize = virtualScreen();
        if (screenSize.w <= 1.0f) return;

        const float scale = std::clamp(watermarkScale_, 0.5f, 3.0f);
        const std::string name{mc::kClientName};
        const std::string version{"v" + std::string{mc::kClientVersion}};
        const float nameW = widthOf(name, (kTextSize + 1.0f) * scale);
        const float verW  = widthOf(version, kTextSize * scale);
        const float lineH = lineHeight((kTextSize + 1.0f) * scale);
        const float padX  = 5.0f * scale;
        const float x = watermarkX_;
        const float y = watermarkY_;

        // A thin plate behind the text keeps it readable over bright terrain
        // (the same reason the game's own HUD uses a dark background).
        const Rect plate{x, y,
                         padX * 2.0f + nameW + 6.0f * scale + verW,
                         lineH + 2.0f * scale};
        watermarkRect_ = plate;
        if (!draw) return;
        fillRoundedRect(plate, kBar, 6.0f * scale);
        fillRoundedRect(Rect{x, y, 1.5f * scale, plate.h}, kAccent,
                        0.75f * scale);

        text(Rect{x + padX, y + scale, nameW, lineH}, name, kText,
             (kTextSize + 1.0f) * scale, Align::Left, true);
        text(Rect{x + padX + nameW + 6.0f * scale, y + 1.5f * scale, verW,
                  lineH},
             version, kDim, kTextSize * scale, Align::Left, true);
    }

    void HudModule::drawArrayList(bool draw) {
        using namespace draw;

        struct Entry {
            std::string name;
            float       width;
        };
        std::vector<Entry> entries;
        for (const auto& m : ModuleMgr::get().all()) {
            if (!m->enabled()) continue;
            // Press-to-open windows are buttons, not an ON state: the list
            // windows' feature gate is always on and must not list them
            // permanently, and the HUD editor must not list itself while
            // it is being used to drag this very list.
            if (m->pressToOpen()) continue;
            if (m->name() == "HUD") continue;  // the HUD itself is not listed
            entries.push_back(Entry{
                m->name(),
                widthOf(m->name(),
                        kTextSize * std::clamp(arrayListScale_, 0.5f, 3.0f))});
        }
        std::sort(entries.begin(), entries.end(),
                  [](const Entry& a, const Entry& b) { return a.width > b.width; });

        const auto screenSize = virtualScreen();
        if (screenSize.w <= 1.0f) return;
        const float scale = std::clamp(arrayListScale_, 0.5f, 3.0f);
        const float lineH = lineHeight(kTextSize * scale) + scale;
        float y = arrayListY_;
        float maxW = 0.0f;
        for (const auto& e : entries) {
            const float w = e.width + 10.0f * scale;
            maxW = std::max(maxW, w);
            const float x = arrayListX_ > 0.0f ? arrayListX_
                                               : screenSize.w - w - 3.0f;
            if (draw) fillRoundedRect(Rect{x, y, w, lineH}, kBar, 6.0f * scale);
            if (draw) {
                fillRoundedRect(Rect{x, y, 1.5f * scale, lineH}, kAccent,
                                0.75f * scale);
                text(Rect{x + 5.0f * scale, y, w - 6.0f * scale, lineH},
                     e.name, kText, kTextSize * scale, Align::Left, true);
            }
            y += lineH;
        }
        // Bounding box for the HUD editor (empty when nothing is listed).
        arrayListRect_ = entries.empty()
            ? Rect{}
            : Rect{arrayListX_ > 0.0f ? arrayListX_
                                      : screenSize.w - maxW - 3.0f,
                   arrayListY_, maxW, y - arrayListY_};
    }

} // namespace mc::modules
