#pragma once

// Part 7: Integration glue for the Liquid GUI (Parts 1-5).
// - Owns one PresentHook and the Blur / SdfRenderer / TextRenderer / LiquidUi instances.
// - Host keeps its old draw path (mc::draw immediate mode + command queue) and
//   switches between old UI and Liquid with its own flag.
// - Input (virtual 854x480 mouse coords, down, click edge, open/close) comes from
//   the game thread. Drawing runs in the Present callback (possibly another thread).
// - Input snapshot is passed through a mutex; the click edge is consumed on read.
// - Config saving stays in the host (MoonlitConfig.txt). Toggle / Slider values are
//   written directly through UiItem pointers; Action / List clicks go to ActionCallback.
// - No exceptions. No dynamic allocation inside the Present frame callback.
// - install() must NOT be called under the loader lock (for example inside DllMain).

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "liquid_blur.hpp"
#include "liquid_present.hpp"
#include "liquid_sdf.hpp"
#include "liquid_text.hpp"
#include "liquid_ui.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace liquid {

class LiquidGlue {
public:
    using LogCallback = std::function<void(const char* message)>;
    // flat_index of the clicked row; right_click distinguishes a
    // right-click report from a left-click Action. setting_index >= 0
    // is a detail setting row click; -1 is the module row itself;
    // flat_index == -2 is the panel close button.
    using ActionCallback = std::function<void(int flat_index, bool right_click,
                                              int setting_index)>;

    LiquidGlue() noexcept;
    ~LiquidGlue();

    LiquidGlue(const LiquidGlue&) = delete;
    LiquidGlue& operator=(const LiquidGlue&) = delete;

    // Installs the Present hook. Blur/Sdf/Text are initialized lazily on the first
    // Present with the swapchain device. Returns false on install failure.
    // Never throws. Call outside the loader lock.
    bool install(LogCallback log_callback, ActionCallback on_action) noexcept;

    // Shuts down the Present hook first (with in-flight wait), then Blur/Sdf/Text.
    // Safe to call more than once. Never throws.
    void shutdown() noexcept;

    // True when the Present hook is installed and drawing is available.
    bool active() const noexcept;

    // True when installation or lazy initialization failed. Host should fall back
    // to the old UI when this is true.
    bool failed() const noexcept;

    // Caller owns the pointed-to category data and must keep it alive.
    void set_categories(const UiCategory* categories, size_t count) noexcept;

    // HUD snapshot (watermark + ArrayList) fed from the game thread.
    // Positions/scales are the host's design units (virtual canvas);
    // array_x <= 0 keeps the legacy right-edge anchor. Drawn every
    // Present while visible, panel or not, under the panel.
    struct HudSnapshot {
        bool visible = false;
        bool show_array_list = true;
        float virtual_width = 854.0f;
        float watermark_x = 4.0f;
        float watermark_y = 4.0f;
        float watermark_scale = 1.0f;
        float array_x = 0.0f;
        float array_y = 4.0f;
        float array_scale = 1.0f;
        std::wstring watermark_name;
        std::wstring watermark_version;
        std::vector<std::wstring> entries; // enabled module names
    };
    void set_hud(HudSnapshot snapshot) noexcept;

    void set_open(bool open) noexcept;
    bool is_open() const noexcept;

    // Search typing / panel keys from the game thread (queued,
    // consumed on the next Present frame).
    void feed_search_char(wchar_t ch) noexcept;
    void feed_panel_key(int vk) noexcept;
    [[nodiscard]] bool search_focused() const noexcept {
        return search_focused_.load(std::memory_order_acquire);
    }
    [[nodiscard]] bool detail_open() const noexcept {
        return detail_open_.load(std::memory_order_acquire);
    }
    [[nodiscard]] int detail_item_index() const noexcept {
        return detail_item_.load(std::memory_order_acquire);
    }
    // Custom-editor rect (virtual units) for the open detail item.
    void detail_custom_rect(float* x, float* y, float* w, float* h) const noexcept {
        if (x) *x = custom_rect_[0].load(std::memory_order_acquire);
        if (y) *y = custom_rect_[1].load(std::memory_order_acquire);
        if (w) *w = custom_rect_[2].load(std::memory_order_acquire);
        if (h) *h = custom_rect_[3].load(std::memory_order_acquire);
    }
    // Runs `fn` under the UI lock (host refreshes setting value
    // buffers / mirrors that the Present thread reads).
    template <typename Fn>
    void with_ui_lock(Fn&& fn) noexcept {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        fn();
    }

    // Generic Liquid overlay: the old mc::draw panels (Items, NBT
    // keys, HUD editor, menu button, ...) recorded as rects/texts in
    // virtual design units and drawn here (blur + SDF + DWrite)
    // instead of through the game renderer. Item icons stay on the
    // game path (they need the game's item renderer) and therefore
    // sit UNDER this overlay; `has_items` caps large-fill alpha so
    // they stay visible through the glass.
    struct OverlayRect {
        float x = 0, y = 0, w = 0, h = 0, radius = 0;
        float fill[4] = {0, 0, 0, 0};
        bool overlay = false; // tooltip phase: above texts
    };
    struct OverlayText {
        float x = 0, y = 0, w = 0, h = 0, size = 10;
        int align = 0; // 0 left, 1 center, 2 right
        float color[4] = {1, 1, 1, 1};
        bool overlay = false;
        std::wstring text;
    };
    struct OverlaySnapshot {
        std::vector<OverlayRect> rects;
        std::vector<OverlayText> texts;
        bool has_items = false;
    };
    void set_overlay(OverlaySnapshot snapshot) noexcept;
    void clear_overlay() noexcept;

    // Input snapshot from the game thread. Coordinates are virtual 854x480 units.
    // The click edge stays set until the next Present frame consumes it.
    void feed_input(float mouse_x, float mouse_y, bool mouse_down, bool mouse_clicked,
                    float wheel_delta = 0.0f,
                    bool mouse_right_clicked = false) noexcept;

private:
    struct InputState {
        float mouse_x = 0.0f;
        float mouse_y = 0.0f;
        bool mouse_down = false;
        bool mouse_clicked = false;
        bool mouse_right_clicked = false;
        float wheel_delta = 0.0f;
    };

    static constexpr size_t kMaxBlurRegions = 96;
    static constexpr size_t kMaxSdfRects = 4096;
    static constexpr size_t kMaxTextDraws = 1024;
    static constexpr float kVirtualWidth = 854.0f;
    static constexpr float kVirtualHeight = 480.0f;
    static constexpr float kMaxDt = 0.1f;
    static constexpr float kPanelCornerRadius = 16.0f;

    void on_present(ID3D11Device* device,
                    ID3D11DeviceContext* context,
                    ID3D11RenderTargetView* target,
                    UINT width,
                    UINT height) noexcept;
    bool initialize_components(ID3D11Device* device) noexcept;
    // Appends HUD blur/rect/text entries at the given counts.
    void build_hud(float scale, const HudSnapshot& hud,
                   size_t& blur_count, size_t& rect_count,
                   size_t& text_count) noexcept;
    void shutdown_components() noexcept;
    void log(const char* message) noexcept;

    LogCallback log_;
    std::string last_error_;

    PresentHook hook_;
    Blur blur_;
    SdfRenderer sdf_;
    TextRenderer text_;
    LiquidUi ui_;
    ActionCallback on_action_;

    std::atomic<bool> installed_{false};
    std::atomic<bool> failed_{false};
    std::atomic<bool> shutting_down_{false};
    bool components_initialized_ = false; // Present-thread only

    // QPC timing (Present-thread only).
    LONGLONG qpc_freq_ = 1;
    LONGLONG last_qpc_ = 0;
    bool have_last_qpc_ = false;

    std::atomic<bool> search_focused_{false};
    std::atomic<bool> detail_open_{false};
    std::atomic<int> detail_item_{-1};
    std::atomic<float> custom_rect_[4] = {};
    // Queued search chars / panel keys (game -> Present).
    mutable std::mutex key_mutex_;
    std::wstring pending_chars_;
    int pending_keys_[8] = {};
    size_t pending_key_count_ = 0;

    // Overlay handoff + expiry (stale panels must not linger when
    // the producer stops, e.g. settings opened over the menu button).
    mutable std::mutex overlay_mutex_;
    std::shared_ptr<const OverlaySnapshot> overlay_;
    std::atomic<unsigned long long> overlay_stamp_ms_{0};

    // HUD handoff (game thread -> Present thread). Shared so the
    // Present frame can hold the strings its text draws point at.
    mutable std::mutex hud_mutex_;
    std::shared_ptr<const HudSnapshot> hud_;

    // Input handoff (game thread -> Present thread).
    mutable std::mutex input_mutex_;
    InputState input_;

    // Protects ui_ (set_categories/set_open from game thread vs update/build in Present).
    mutable std::mutex ui_mutex_;

    // Fixed-capacity frame buffers (no heap allocation in the frame callback).
    RECT raw_blur_[kMaxBlurRegions] = {};
    BlurRegion blur_regions_[kMaxBlurRegions] = {};
    SdfRect sdf_rects_[kMaxSdfRects] = {};
    LiquidUi::TextDraw text_draws_[kMaxTextDraws] = {};
};

} // namespace liquid
