#include "liquid_glue.hpp"

#include <algorithm>
#include <cmath>

namespace liquid {

LiquidGlue::LiquidGlue() noexcept = default;

LiquidGlue::~LiquidGlue() {
    shutdown();
}

void LiquidGlue::log(const char* message) noexcept {
    if (!message) {
        return;
    }
    last_error_ = message;
    if (!log_) {
        return;
    }
    try {
        log_(message);
    } catch (...) {
        // Logging must not break the hook or the game.
    }
}

bool LiquidGlue::install(LogCallback log_callback, ActionCallback on_action) noexcept {
    try {
        if (installed_.load(std::memory_order_acquire) || hook_.installed()) {
            return false;
        }

        shutting_down_.store(false, std::memory_order_release);
        failed_.store(false, std::memory_order_release);
        log_ = std::move(log_callback);
        on_action_ = std::move(on_action);
        last_error_.clear();
        have_last_qpc_ = false;

        LARGE_INTEGER freq{};
        if (QueryPerformanceFrequency(&freq) && freq.QuadPart > 0) {
            qpc_freq_ = freq.QuadPart;
        } else {
            qpc_freq_ = 1;
        }

        {
            std::lock_guard<std::mutex> lock(input_mutex_);
            input_ = InputState{};
        }

        auto hook_log = [this](const char* message) {
            this->log(message);
        };
        auto draw_cb = [this](ID3D11Device* device,
                              ID3D11DeviceContext* context,
                              ID3D11RenderTargetView* target,
                              UINT width,
                              UINT height) {
            this->on_present(device, context, target, width, height);
        };

        if (!hook_.install(hook_log, draw_cb)) {
            failed_.store(true, std::memory_order_release);
            log("glue: PresentHook::install failed");
            return false;
        }

        installed_.store(true, std::memory_order_release);
        log("glue: installed");
        return true;
    } catch (...) {
        failed_.store(true, std::memory_order_release);
        log("glue: install failed with exception");
        return false;
    }
}

void LiquidGlue::shutdown() noexcept {
    try {
        shutting_down_.store(true, std::memory_order_release);
        installed_.store(false, std::memory_order_release);

        // PresentHook::shutdown waits for in-flight Present calls before returning.
        hook_.shutdown();
        shutdown_components();

        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            ui_.set_categories(nullptr, 0);
        }
        {
            std::lock_guard<std::mutex> lock(input_mutex_);
            input_ = InputState{};
        }
        {
            std::lock_guard<std::mutex> lock(hud_mutex_);
            hud_.reset();
        }
        clear_overlay();
        {
            std::lock_guard<std::mutex> lock(key_mutex_);
            pending_chars_.clear();
            pending_key_count_ = 0;
        }
        search_focused_.store(false, std::memory_order_release);
        detail_open_.store(false, std::memory_order_release);
        detail_item_.store(-1, std::memory_order_release);
        have_last_qpc_ = false;

        log("glue: shutdown complete");
        on_action_ = nullptr;
        log_ = nullptr;
        last_error_.clear();
    } catch (...) {
        // Never propagate exceptions out of shutdown.
    }
}

bool LiquidGlue::active() const noexcept {
    return installed_.load(std::memory_order_acquire) &&
           !failed() &&
           !shutting_down_.load(std::memory_order_acquire);
}

bool LiquidGlue::failed() const noexcept {
    // PresentHook disables itself when the swapchain cannot be drawn on
    // (neither D3D11 nor D3D12/D3D11On12); surface that so the host falls
    // back to the old UI instead of suppressing it with nothing drawn.
    return failed_.load(std::memory_order_acquire) || hook_.disabled();
}

void LiquidGlue::set_categories(const UiCategory* categories, size_t count) noexcept {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    ui_.set_categories(categories, count);
}

void LiquidGlue::set_hud(HudSnapshot snapshot) noexcept {
    auto shared = std::make_shared<const HudSnapshot>(std::move(snapshot));
    std::lock_guard<std::mutex> lock(hud_mutex_);
    hud_ = std::move(shared);
}

void LiquidGlue::set_open(bool open) noexcept {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    ui_.set_open(open);
}

bool LiquidGlue::is_open() const noexcept {
    std::lock_guard<std::mutex> lock(ui_mutex_);
    return ui_.is_open();
}

void LiquidGlue::feed_search_char(wchar_t ch) noexcept {
    std::lock_guard<std::mutex> lock(key_mutex_);
    if (pending_chars_.size() < 64) pending_chars_.push_back(ch);
}

void LiquidGlue::feed_panel_key(int vk) noexcept {
    std::lock_guard<std::mutex> lock(key_mutex_);
    if (pending_key_count_ < 8) pending_keys_[pending_key_count_++] = vk;
}

void LiquidGlue::set_overlay(OverlaySnapshot snapshot) noexcept {
    auto shared = std::make_shared<const OverlaySnapshot>(std::move(snapshot));
    {
        std::lock_guard<std::mutex> lock(overlay_mutex_);
        overlay_ = std::move(shared);
    }
    overlay_stamp_ms_.store(GetTickCount64(), std::memory_order_release);
}

void LiquidGlue::clear_overlay() noexcept {
    {
        std::lock_guard<std::mutex> lock(overlay_mutex_);
        overlay_.reset();
    }
    overlay_stamp_ms_.store(0, std::memory_order_release);
}

void LiquidGlue::feed_input(float mouse_x, float mouse_y, bool mouse_down,
                            bool mouse_clicked, float wheel_delta,
                            bool mouse_right_clicked) noexcept {
    std::lock_guard<std::mutex> lock(input_mutex_);
    input_.mouse_x = mouse_x;
    input_.mouse_y = mouse_y;
    input_.mouse_down = mouse_down;
    if (mouse_clicked) {
        input_.mouse_clicked = true; // Stays set until the next Present consumes it.
    }
    if (mouse_right_clicked) {
        input_.mouse_right_clicked = true; // Same sticky edge.
    }
    input_.wheel_delta += wheel_delta; // Accumulated until consumed.
}

bool LiquidGlue::initialize_components(ID3D11Device* device) noexcept {
    auto component_log = [this](const char* message) {
        this->log(message);
    };

    if (!blur_.initialize(device, component_log)) {
        log("glue: Blur::initialize failed");
        shutdown_components();
        return false;
    }
    if (!sdf_.initialize(device, component_log)) {
        log("glue: SdfRenderer::initialize failed");
        shutdown_components();
        return false;
    }
    if (!text_.initialize(device, component_log)) {
        log("glue: TextRenderer::initialize failed");
        shutdown_components();
        return false;
    }
    return true;
}

void LiquidGlue::shutdown_components() noexcept {
    text_.shutdown();
    sdf_.shutdown();
    blur_.shutdown();
    components_initialized_ = false;
}


void LiquidGlue::build_hud(float scale, const HudSnapshot& hud,
                           size_t& blur_count, size_t& rect_count,
                           size_t& text_count) noexcept {
    // Same layout constants as the old HUD (hud.cpp), in design units:
    // 9-unit text (watermark name 10), 5-unit padding, accent bar.
    const float kText[4] = {0.91f, 0.93f, 0.96f, 1.0f};
    const float kDim[4] = {0.60f, 0.64f, 0.71f, 1.0f};
    const float kAccent[4] = {0.44f, 0.81f, 0.59f, 1.0f};
    const float kPlate[4] = {0.05f, 0.06f, 0.08f, 0.55f};
    const float kBorder[4] = {1.0f, 1.0f, 1.0f, 0.14f};

    auto add_plate = [&](float x, float y, float w, float h,
                         float hud_scale) {
        if (blur_count < kMaxBlurRegions) {
            BlurRegion& b = blur_regions_[blur_count++];
            b.rect = RECT{static_cast<LONG>(x), static_cast<LONG>(y),
                          static_cast<LONG>(x + w),
                          static_cast<LONG>(y + h)};
            b.radius = 6.0f * hud_scale * scale;
        }
        if (rect_count < kMaxSdfRects) {
            SdfRect& r = sdf_rects_[rect_count++];
            r = SdfRect{};
            r.x = x; r.y = y; r.w = w; r.h = h;
            r.radius = 6.0f * hud_scale * scale;
            std::copy(std::begin(kPlate), std::end(kPlate), r.fill);
            std::copy(std::begin(kBorder), std::end(kBorder), r.border);
            r.border_width = 1.0f;
            r.shadow_alpha = 0.35f;
            r.shadow_offset_y = 2.0f * scale;
            r.shadow_blur = 8.0f * scale;
        }
        if (rect_count < kMaxSdfRects) {
            SdfRect& r = sdf_rects_[rect_count++];
            r = SdfRect{};
            r.x = x; r.y = y;
            r.w = 1.5f * hud_scale * scale; r.h = h;
            r.radius = 0.75f * hud_scale * scale;
            std::copy(std::begin(kAccent), std::end(kAccent), r.fill);
        }
    };
    auto add_text = [&](float x, float y, const wchar_t* text,
                        float size_px, const float color[4], bool bold) {
        if (text_count >= kMaxTextDraws || !text || !text[0]) return;
        LiquidUi::TextDraw& d = text_draws_[text_count++];
        d.x = x; d.y = y; d.text = text;
        d.style.size_px = size_px;
        std::copy(color, color + 4, d.style.color);
        d.style.bold = bold;
    };
    auto measure = [&](const std::wstring& text, float size_px,
                       bool bold) {
        TextStyle style{};
        style.size_px = size_px;
        style.bold = bold;
        TextMetrics m{};
        if (!text_.measure(text.c_str(), style, &m)) {
            m.width = size_px * 0.6f * static_cast<float>(text.size());
            m.height = size_px * 1.3f;
        }
        return m;
    };

    // Watermark.
    {
        const float hs = std::clamp(hud.watermark_scale, 0.5f, 3.0f);
        const float name_size = 10.0f * hs * scale;
        const float ver_size = 9.0f * hs * scale;
        const TextMetrics name_m =
            measure(hud.watermark_name, name_size, true);
        const TextMetrics ver_m =
            measure(hud.watermark_version, ver_size, false);
        const float pad = 5.0f * hs * scale;
        const float gap = 6.0f * hs * scale;
        const float plate_w = pad * 2.0f + name_m.width + gap + ver_m.width;
        const float plate_h = name_m.height + 2.0f * hs * scale;
        const float x = hud.watermark_x * scale;
        const float y = hud.watermark_y * scale;
        add_plate(x, y, plate_w, plate_h, hs);
        add_text(x + pad, y + (plate_h - name_m.height) * 0.5f,
                 hud.watermark_name.c_str(), name_size, kText, true);
        add_text(x + pad + name_m.width + gap,
                 y + (plate_h - ver_m.height) * 0.5f,
                 hud.watermark_version.c_str(), ver_size, kDim, false);
    }

    // ArrayList (widest first, like the old HUD).
    if (hud.show_array_list && !hud.entries.empty()) {
        const float hs = std::clamp(hud.array_scale, 0.5f, 3.0f);
        const float size = 9.0f * hs * scale;
        struct Row { const std::wstring* name; float width; float height; };
        Row rows[48];
        size_t row_count = 0;
        for (const auto& e : hud.entries) {
            if (row_count >= 48) break;
            const TextMetrics m = measure(e, size, true);
            rows[row_count++] = Row{&e, m.width, m.height};
        }
        std::sort(rows, rows + row_count,
                  [](const Row& a, const Row& b) {
                      return a.width > b.width;
                  });
        float y = hud.array_y * scale;
        for (size_t i = 0; i < row_count; ++i) {
            const float row_w = rows[i].width + 10.0f * hs * scale;
            const float row_h = rows[i].height + hs * scale;
            const float x = hud.array_x > 0.0f
                ? hud.array_x * scale
                : hud.virtual_width * scale - row_w - 3.0f * scale;
            add_plate(x, y, row_w, row_h, hs);
            add_text(x + 5.0f * hs * scale,
                     y + (row_h - rows[i].height) * 0.5f,
                     rows[i].name->c_str(), size, kText, true);
            y += row_h;
        }
    }
}

void LiquidGlue::on_present(ID3D11Device* device,
                            ID3D11DeviceContext* context,
                            ID3D11RenderTargetView* target,
                            UINT width,
                            UINT height) noexcept {
    if (shutting_down_.load(std::memory_order_acquire) ||
        failed_.load(std::memory_order_acquire)) {
        return;
    }
    if (!context || !target || width == 0 || height == 0) {
        return;
    }

    std::shared_ptr<const HudSnapshot> hud;
    {
        std::lock_guard<std::mutex> lock(hud_mutex_);
        hud = hud_;
    }
    const bool hud_visible = hud && hud->visible;

    std::shared_ptr<const OverlaySnapshot> overlay;
    {
        std::lock_guard<std::mutex> lock(overlay_mutex_);
        overlay = overlay_;
    }
    // Overlay producers refresh every frame; a stale snapshot means
    // the window closed (or the panel took over) -- drop it instead
    // of leaving the last panel painted forever.
    const unsigned long long stamp =
        overlay_stamp_ms_.load(std::memory_order_acquire);
    const bool overlay_visible = overlay && stamp != 0 &&
        GetTickCount64() - stamp < 250 &&
        (!overlay->rects.empty() || !overlay->texts.empty());

    // Lazy initialization: only once something Liquid actually
    // draws, so an idle menu never compiles shaders / creates D2D
    // resources on the Present thread.
    if (!components_initialized_) {
        bool open = false;
        {
            std::lock_guard<std::mutex> lock(ui_mutex_);
            open = ui_.is_open();
        }
        if (!open && !hud_visible && !overlay_visible) return;
        if (!device || !initialize_components(device)) {
            failed_.store(true, std::memory_order_release);
            log("glue: component initialization failed; Liquid UI unavailable");
            return;
        }
        components_initialized_ = true;
    }

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = 0.0f;
    if (have_last_qpc_ && qpc_freq_ > 0) {
        const double elapsed = static_cast<double>(now.QuadPart - last_qpc_)
                             / static_cast<double>(qpc_freq_);
        if (std::isfinite(elapsed) && elapsed > 0.0) {
            dt = static_cast<float>(std::min(elapsed, static_cast<double>(kMaxDt)));
        }
    }
    last_qpc_ = now.QuadPart;
    have_last_qpc_ = true;

    InputState in;
    {
        std::lock_guard<std::mutex> lock(input_mutex_);
        in = input_;
        input_.mouse_clicked = false;
        input_.mouse_right_clicked = false;
        input_.wheel_delta = 0.0f;
    }
    std::wstring chars;
    int keys[8] = {};
    size_t key_count = 0;
    {
        std::lock_guard<std::mutex> lock(key_mutex_);
        chars.swap(pending_chars_);
        key_count = pending_key_count_;
        for (size_t i = 0; i < key_count; ++i) keys[i] = pending_keys_[i];
        pending_key_count_ = 0;
    }

    const float scale = std::min(static_cast<float>(width) / kVirtualWidth,
                                 static_cast<float>(height) / kVirtualHeight);

    size_t blur_count = 0;
    size_t rect_count = 0;
    size_t text_count = 0;
    int clicked = -1;
    int clicked_setting = -1;
    bool clicked_right = false;
    bool close_requested = false;

    auto add_overlay_phase = [&](bool overlay_phase) {
        if (!overlay_visible) return;
        for (const OverlayRect& r : overlay->rects) {
            if (r.overlay != overlay_phase) continue;
            if (rect_count >= kMaxSdfRects) break;
            // Large panel fills get backdrop blur (not when item
            // icons sit under the overlay: blur would smear them).
            if (!overlay_phase && !overlay->has_items &&
                r.w > 180.0f && r.h > 90.0f && r.fill[3] > 0.5f &&
                blur_count < kMaxBlurRegions) {
                BlurRegion& b = blur_regions_[blur_count++];
                b.rect = RECT{static_cast<LONG>(r.x * scale),
                              static_cast<LONG>(r.y * scale),
                              static_cast<LONG>((r.x + r.w) * scale),
                              static_cast<LONG>((r.y + r.h) * scale)};
                b.radius = std::max(r.radius, 8.0f) * scale;
            }
            SdfRect& d = sdf_rects_[rect_count++];
            d = SdfRect{};
            d.x = r.x * scale; d.y = r.y * scale;
            d.w = r.w * scale; d.h = r.h * scale;
            d.radius = r.radius * scale;
            std::copy(std::begin(r.fill), std::end(r.fill), d.fill);
            // Icons are game-drawn under this overlay; cap the
            // alpha of large fills so they stay visible through it.
            if (overlay->has_items && r.w > 180.0f && r.h > 90.0f)
                d.fill[3] = std::min(d.fill[3], 0.62f);
            if (r.w > 180.0f && r.h > 90.0f) {
                d.shadow_alpha = 0.35f;
                d.shadow_offset_y = 6.0f * scale;
                d.shadow_blur = 18.0f * scale;
            }
        }
        for (const OverlayText& t : overlay->texts) {
            if (t.overlay != overlay_phase) continue;
            if (text_count >= kMaxTextDraws) break;
            LiquidUi::TextDraw& d = text_draws_[text_count++];
            d.x = t.x * scale; d.y = t.y * scale;
            d.box_w = t.w * scale; d.box_h = t.h * scale;
            d.align = t.align;
            d.text = t.text.c_str();
            d.style.size_px = t.size * scale;
            std::copy(std::begin(t.color), std::end(t.color), d.style.color);
            d.style.bold = false;
        }
    };

    // HUD first, then overlay panels, then the Liquid panel, then
    // tooltip-phase overlay (FlatLayers custom editor / tooltips
    // must sit above the panel).
    if (hud_visible) {
        build_hud(scale, *hud, blur_count, rect_count, text_count);
    }
    add_overlay_phase(false);

    {
        std::lock_guard<std::mutex> lock(ui_mutex_);
        for (wchar_t ch : chars) ui_.search_char(ch);
        for (size_t i = 0; i < key_count; ++i) (void)ui_.panel_key(keys[i]);
        ui_.update(dt, in.mouse_x, in.mouse_y, in.mouse_down, in.mouse_clicked,
                   in.wheel_delta, in.mouse_right_clicked);

        size_t panel_blur = kMaxBlurRegions - blur_count;
        ui_.blur_regions(scale, raw_blur_, &panel_blur);
        if (panel_blur > kMaxBlurRegions - blur_count)
            panel_blur = kMaxBlurRegions - blur_count;
        const float corner_radius = kPanelCornerRadius * scale;
        for (size_t i = 0; i < panel_blur; ++i) {
            blur_regions_[blur_count].rect = raw_blur_[i];
            blur_regions_[blur_count].radius = corner_radius;
            ++blur_count;
        }
        rect_count += ui_.build_rects(scale, sdf_rects_ + rect_count,
                                       kMaxSdfRects - rect_count);
        text_count += ui_.build_texts(scale, text_draws_ + text_count,
                                       kMaxTextDraws - text_count);
        clicked_right = ui_.clicked_item_right();
        clicked_setting = ui_.clicked_setting_index();
        clicked = ui_.clicked_item_index();
        close_requested = ui_.take_close_request();
        search_focused_.store(ui_.search_focused(), std::memory_order_release);
        detail_open_.store(ui_.detail_open(), std::memory_order_release);
        detail_item_.store(ui_.detail_item_index(), std::memory_order_release);
        float cx = 0, cy = 0, cw = 0, ch = 0;
        ui_.detail_custom_rect(&cx, &cy, &cw, &ch);
        custom_rect_[0].store(cx, std::memory_order_release);
        custom_rect_[1].store(cy, std::memory_order_release);
        custom_rect_[2].store(cw, std::memory_order_release);
        custom_rect_[3].store(ch, std::memory_order_release);
    }
    add_overlay_phase(true);

    if (on_action_ && (clicked >= 0 || close_requested)) {
        try {
            if (close_requested) on_action_(-2, false, -1);
            if (clicked >= 0) on_action_(clicked, clicked_right, clicked_setting);
        } catch (...) {
            // Keep the game running even if host callback code throws.
        }
    }

    if (scale <= 0.0f ||
        (blur_count == 0 && rect_count == 0 && text_count == 0)) {
        return;
    }

    if (blur_count > 0) {
        blur_.render(context, target, width, height, blur_regions_, blur_count, 1.0f);
    }
    if (rect_count > 0) {
        sdf_.draw(context, width, height, sdf_rects_, rect_count);
    }
    if (text_count > 0 && text_.begin(context, target, width, height)) {
        for (size_t i = 0; i < text_count; ++i) {
            LiquidUi::TextDraw d = text_draws_[i];
            if (d.box_w > 0.0f && d.text) {
                TextMetrics m{};
                if (text_.measure(d.text, d.style, &m)) {
                    if (d.align == 1)
                        d.x += std::max(0.0f, (d.box_w - m.width) * 0.5f);
                    else if (d.align == 2)
                        d.x += std::max(0.0f, d.box_w - m.width);
                    if (d.box_h > 0.0f)
                        d.y += std::max(0.0f, (d.box_h - m.height) * 0.5f);
                }
            }
            text_.draw_text(d.x, d.y, d.text, d.style);
        }
        text_.end();
    }
}

} // namespace liquid

/*
Open points (未確定点):
- Aspect ratio other than 16:9: scale = min(width/854, height/480) keeps the panel
  anchored at the top-left of the virtual canvas. On wider/taller targets the panel
  is not centered and may sit away from the screen center. Decide whether to add an
  offset (for example center the virtual canvas) if the game uses non-16:9 targets.
- Item icons: LiquidUi has no icon draw data. If existing items draw icons through
  the old path, keep those calls on the host side; the Liquid path draws labels,
  toggles, and sliders only.
- Text batch: if TextRenderer::begin fails (EndDraw failure drops the cached target),
  text for that frame is skipped; the next frame recreates the render target.
- Existing old-UI draw path: the host still owns the flag that selects Liquid vs old
  UI. LiquidGlue::active() and failed() are the status flags. LiquidGlue never saves
  or loads MoonlitConfig.txt; Toggle/Slider values are mutated through UiItem
  pointers, and the host saves them at its normal save point.
- Device/swapchain change: components are initialized once with the first Present's
  device and are not re-initialized if the swapchain switches to another device.
  Restart the glue after a device recreation.
- Threading: feed_input / set_open / set_categories may be called from the game
  thread; set_open and set_categories take ui_mutex_, so they can block briefly while
  a Present frame is building layout. is_open() also takes ui_mutex_.
- The click edge is a single flag: a second click before the next Present frame is
  merged into the same edge (both become one click).
- Blur region radius uses a fixed 16 * scale to match the panel corner radius in
  Part 5. If the panel radius changes, update kPanelCornerRadius.
- Blur time step: dt is measured inside the Present callback. If Present is paused
  (minimized), the first frame after resume gets a dt clamped to 0.1 s, so the
  open/close animation takes a few frames to settle.
*/
