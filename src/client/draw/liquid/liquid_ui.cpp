#include "liquid_ui.hpp"

#include <algorithm>
#include <cmath>

namespace liquid {

namespace {

// ---- Layout constants (virtual 854x480 canvas) ----
constexpr float kCanvasW = 854.0f;
constexpr float kCanvasH = 480.0f;
constexpr float kPanelW = 640.0f;
constexpr float kPanelH = 400.0f;
constexpr float kPanelX = (kCanvasW - kPanelW) * 0.5f; // 107
constexpr float kPanelY = (kCanvasH - kPanelH) * 0.5f; // 40

constexpr float kLeftW = 180.0f;
constexpr float kLeftX = kPanelX + 12.0f;
constexpr float kLeftRowW = kLeftW - 24.0f;
constexpr float kRowH = 30.0f;
constexpr float kRowStep = 36.0f; // 30 + 6 gap
constexpr float kColY = kPanelY + 52.0f;
constexpr size_t kMaxCatRows = 9;

constexpr float kRightX = kPanelX + kLeftW + 12.0f;
constexpr float kRightW = kPanelW - kLeftW - 24.0f;
constexpr float kSearchH = 26.0f;
constexpr float kSearchY = kPanelY + 14.0f;
// Top-right close button; the search box shrinks to make room.
constexpr float kCloseSize = 26.0f;
constexpr float kCloseX = kPanelX + kPanelW - 12.0f - kCloseSize;
constexpr float kCloseY = kSearchY;
constexpr float kSearchW = kRightW - kCloseSize - 8.0f;
// Detail view geometry (right pane): header + description fixed,
// settings (+ custom editor) scroll below.
constexpr float kDetailHeadY = kPanelY + 52.0f;
constexpr float kDetailHeadH = 30.0f;
constexpr float kDetailDescY = kDetailHeadY + 36.0f;
constexpr float kDetailListY = kPanelY + 136.0f;
constexpr float kDetailListBottom = kPanelY + kPanelH - 12.0f;
constexpr size_t kMaxDetailRows = 7;
constexpr float kListY = kPanelY + 52.0f;
constexpr size_t kMaxListRows = 7;

constexpr float kDetailX = kRightX;
constexpr float kDetailW = kRightW;
constexpr float kDetailY = kPanelY + kPanelH - 92.0f;
constexpr float kDetailH = 80.0f;

constexpr float kPillW = 42.0f;
constexpr float kPillH = 20.0f;
constexpr float kPillRight = 12.0f;
constexpr float kKnobSize = 14.0f;
constexpr float kKnobTravel = kPillW - kKnobSize - 6.0f; // 22

constexpr float kTrackW = 110.0f;
constexpr float kTrackH = 6.0f;
constexpr float kTrackRight = 12.0f;
constexpr float kSliderKnob = 14.0f;

// ---- Animation rates ----
constexpr float kOpenRate = 10.0f;
constexpr float kScrollRate = 18.0f;
constexpr float kWheelRows = 2.0f; // rows per wheel notch
constexpr float kHoverRate = 14.0f;
constexpr float kToggleRate = 16.0f;

// ---- Colors (RGBA, straight alpha) ----
const float kPanelFill[4]   = {0.055f, 0.070f, 0.090f, 0.86f};
const float kPanelBorder[4] = {0.35f, 0.55f, 0.65f, 0.55f};
const float kPanelShadow[4] = {0.0f, 0.0f, 0.0f, 0.0f}; // shadow color fixed in shader
const float kClear[4]       = {0.0f, 0.0f, 0.0f, 0.0f};

const float kRowFill[4]     = {1.0f, 1.0f, 1.0f, 0.07f};
const float kRowSelected[4] = {0.16f, 0.62f, 0.70f, 0.32f};
const float kRowBorder[4]   = {1.0f, 1.0f, 1.0f, 0.10f};

const float kDetailFill[4]   = {0.0f, 0.0f, 0.0f, 0.22f};
const float kDetailBorder[4] = {1.0f, 1.0f, 1.0f, 0.10f};

const float kSearchFill[4]   = {1.0f, 1.0f, 1.0f, 0.05f};
const float kSearchBorder[4] = {1.0f, 1.0f, 1.0f, 0.12f};

const float kToggleOff[4]   = {0.35f, 0.38f, 0.42f, 0.85f};
const float kToggleOn[4]    = {0.20f, 0.55f, 0.98f, 0.95f};
const float kKnobFill[4]    = {1.0f, 1.0f, 1.0f, 0.95f};
const float kTrackFill[4]   = {1.0f, 1.0f, 1.0f, 0.14f};

const float kTextCol[4]     = {0.94f, 0.96f, 0.98f, 1.0f};
const float kTextDim[4]     = {0.72f, 0.76f, 0.80f, 0.92f};
const float kCloseFill[4]   = {1.0f, 1.0f, 1.0f, 0.07f};
const float kCloseHover[4]  = {0.88f, 0.30f, 0.34f, 0.55f};
const float kSearchFocus[4] = {0.16f, 0.62f, 0.70f, 0.65f};

wchar_t fold_w(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}
bool contains_fold(const wchar_t* hay, const wchar_t* needle, size_t needle_len) noexcept {
    if (!hay || needle_len == 0) return false;
    for (const wchar_t* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < needle_len && p[i] && fold_w(p[i]) == fold_w(needle[i])) ++i;
        if (i == needle_len) return true;
    }
    return false;
}
bool contains_fold_id(const char* hay, const wchar_t* needle, size_t needle_len) noexcept {
    if (!hay || needle_len == 0) return false;
    for (const char* p = hay; *p; ++p) {
        size_t i = 0;
        while (i < needle_len && p[i] &&
               fold_w(static_cast<wchar_t>(static_cast<unsigned char>(p[i]))) ==
                   fold_w(needle[i]))
            ++i;
        if (i == needle_len) return true;
    }
    return false;
}

float anim_factor(float dt, float rate) noexcept {
    if (dt <= 0.0f) return 0.0f;
    return 1.0f - std::exp(-dt * rate);
}

float approach(float current, float target, float factor) noexcept {
    float v = current + (target - current) * factor;
    if (std::fabs(target - v) < 0.0005f) v = target;
    return v;
}

void copy_color(float dst[4], const float src[4], float alpha_mul) noexcept {
    dst[0] = src[0];
    dst[1] = src[1];
    dst[2] = src[2];
    dst[3] = src[3] * alpha_mul;
}

void mix_color(float out[4], const float a[4], const float b[4], float t) noexcept {
    for (int i = 0; i < 4; ++i) out[i] = a[i] + (b[i] - a[i]) * t;
}

bool point_in_rect(float px, float py, float x, float y, float w, float h) noexcept {
    return px >= x && px <= x + w && py >= y && py <= y + h;
}

float max_scroll(size_t count, size_t visible) noexcept {
    return count > visible ? static_cast<float>(count - visible) : 0.0f;
}

// Alpha for a row sliding through a list viewport: fully visible rows
// keep alpha 1, rows crossing the viewport edge fade out (there is no
// clip rect in the SDF/text paths, so fading is the clipping).
float row_fade(float y, float top, float bottom) noexcept {
    const float in_top = (y + kRowH - top) / kRowH;
    const float in_bottom = (bottom - y) / kRowH;
    return std::clamp(std::min(in_top, in_bottom), 0.0f, 1.0f);
}

constexpr float kCatViewBottom = kColY + static_cast<float>(kMaxCatRows) * kRowStep - 6.0f;
constexpr float kListViewBottom = kListY + static_cast<float>(kMaxListRows) * kRowStep - 6.0f;

// Row fill: base row, brightened on hover, tinted when selected.
void row_fill(float out[4], float hover, float selected) noexcept {
    float base[4];
    float t = std::clamp(hover, 0.0f, 1.0f);
    base[0] = kRowFill[0] + (1.0f - kRowFill[0]) * 0.0f;
    base[1] = kRowFill[1];
    base[2] = kRowFill[2];
    base[3] = kRowFill[3] + 0.07f * t;
    float sel[4];
    mix_color(sel, base, kRowSelected, 0.90f * std::clamp(selected, 0.0f, 1.0f));
    // When selected, keep hover brightening.
    sel[3] += 0.05f * t;
    for (int i = 0; i < 4; ++i) out[i] = sel[i];
}

// Applied to all virtual geometry for the open/close animation.
struct OpenXform {
    float s;
    float alpha;
    float scale; // pixel scale
    float cx, cy;
};

float tx(const OpenXform& xf, float vx) noexcept {
    return (xf.cx + (vx - xf.cx) * xf.s) * xf.scale;
}
float ty(const OpenXform& xf, float vy) noexcept {
    return (xf.cy + (vy - xf.cy) * xf.s) * xf.scale;
}

} // namespace

void LiquidUi::set_categories(const UiCategory* categories, size_t count) noexcept {
    categories_ = categories;
    category_count_ = categories ? count : 0;
    selected_category_ = 0;
    selected_item_ = -1;
    hovered_category_ = -1;
    hovered_item_ = -1;
    drag_item_ = -1;
    clicked_item_ = -1;
    clicked_setting_ = -1;
    clicked_right_ = false;
    close_requested_ = false;
    hovered_close_ = false;
    query_[0] = L'\0';
    query_len_ = 0;
    search_focused_ = false;
    detail_item_ = -1;
    hovered_setting_ = -1;
    drag_setting_ = -1;
    detail_scroll_ = detail_scroll_target_ = 0.0f;
    custom_x_ = custom_y_ = custom_w_ = custom_h_ = 0.0f;
    cat_scroll_ = cat_scroll_target_ = 0.0f;
    item_scroll_ = item_scroll_target_ = 0.0f;

    for (size_t i = 0; i < kMaxItems; ++i) {
        hover_item_anim_[i] = 0.0f;
        toggle_anim_[i] = 0.0f;
    }
    for (size_t i = 0; i < kMaxCategories; ++i) {
        hover_cat_anim_[i] = 0.0f;
    }

    const size_t total = total_items();
    const size_t capped = std::min(total, kMaxItems);
    for (size_t i = 0; i < capped; ++i) {
        const UiItem* item = nullptr;
        int cat = 0, local = 0;
        if (item_from_global(static_cast<int>(i), &item, &cat, &local) && item) {
            if (item->kind == UiItem::Toggle && item->toggle_value) {
                toggle_anim_[i] = *item->toggle_value ? 1.0f : 0.0f;
            }
        }
    }
    if (category_count_ > 0) {
        const UiCategory& c0 = categories_[0];
        if (c0.items && c0.item_count > 0) selected_item_ = 0;
    }
}

size_t LiquidUi::total_items() const noexcept {
    if (!categories_) return 0;
    size_t total = 0;
    for (size_t c = 0; c < category_count_; ++c) {
        if (categories_[c].items) total += categories_[c].item_count;
    }
    return total;
}

int LiquidUi::item_global_index(int category, int local) const noexcept {
    if (!categories_ || category < 0 || static_cast<size_t>(category) >= category_count_ ||
        local < 0) {
        return -1;
    }
    int base = 0;
    for (int c = 0; c < category; ++c) {
        if (categories_[c].items) base += static_cast<int>(categories_[c].item_count);
    }
    const UiCategory& cat = categories_[category];
    if (!cat.items || static_cast<size_t>(local) >= cat.item_count) return -1;
    return base + local;
}

bool LiquidUi::item_from_global(int global, const UiItem** out_item,
                                int* out_category, int* out_local) const noexcept {
    if (!categories_ || global < 0) return false;
    int rem = global;
    for (size_t c = 0; c < category_count_; ++c) {
        const UiCategory& cat = categories_[c];
        if (!cat.items) continue;
        if (static_cast<size_t>(rem) < cat.item_count) {
            if (out_item) *out_item = &cat.items[rem];
            if (out_category) *out_category = static_cast<int>(c);
            if (out_local) *out_local = rem;
            return true;
        }
        rem -= static_cast<int>(cat.item_count);
    }
    return false;
}

void LiquidUi::set_open(bool open) noexcept {
    if (open && !open_) {
        // Reopen on the list, not a stale detail/search.
        detail_item_ = -1;
        search_focused_ = false;
        query_[0] = L'\0';
        query_len_ = 0;
        item_scroll_ = item_scroll_target_ = 0.0f;
        detail_scroll_ = detail_scroll_target_ = 0.0f;
    }
    open_ = open;
    if (!open) {
        drag_item_ = -1;
        drag_setting_ = -1;
        hovered_category_ = -1;
        hovered_item_ = -1;
        hovered_setting_ = -1;
        hovered_close_ = false;
        search_focused_ = false;
    }
}

const UiItem* LiquidUi::item_ptr(int global) const noexcept {
    const UiItem* item = nullptr;
    int cat = 0, local = 0;
    return item_from_global(global, &item, &cat, &local) ? item : nullptr;
}

size_t LiquidUi::visible_items(int* out, size_t capacity) const noexcept {
    if (!categories_ || !out || capacity == 0) return 0;
    size_t n = 0;
    if (query_len_ == 0) {
        if (selected_category_ < 0 ||
            static_cast<size_t>(selected_category_) >= category_count_)
            return 0;
        const UiCategory& cat = categories_[selected_category_];
        if (!cat.items) return 0;
        for (size_t l = 0; l < cat.item_count && n < capacity; ++l) {
            const int g = item_global_index(selected_category_, static_cast<int>(l));
            if (g >= 0) out[n++] = g;
        }
        return n;
    }
    const size_t total = total_items();
    for (size_t g = 0; g < total && n < capacity; ++g) {
        const UiItem* item = item_ptr(static_cast<int>(g));
        if (!item) continue;
        if (contains_fold(item->label, query_, query_len_) ||
            contains_fold_id(item->id, query_, query_len_) ||
            contains_fold(item->description, query_, query_len_))
            out[n++] = static_cast<int>(g);
    }
    return n;
}

void LiquidUi::search_char(wchar_t ch) noexcept {
    if (!open_ || !search_focused_ || ch < 0x20) return;
    if (query_len_ + 1 >= sizeof(query_) / sizeof(query_[0])) return;
    query_[query_len_++] = ch;
    query_[query_len_] = L'\0';
    detail_item_ = -1;
    item_scroll_ = item_scroll_target_ = 0.0f;
}

bool LiquidUi::panel_key(int vk) noexcept {
    if (!open_) return false;
    if (search_focused_) {
        if (vk == 8) { // Backspace
            if (query_len_ > 0) query_[--query_len_] = L'\0';
            item_scroll_ = item_scroll_target_ = 0.0f;
            return true;
        }
        if (vk == 46) { // Delete: clear
            query_len_ = 0;
            query_[0] = L'\0';
            item_scroll_ = item_scroll_target_ = 0.0f;
            return true;
        }
        if (vk == 27 || vk == 13) { // Esc / Enter: leave the box
            search_focused_ = false;
            return true;
        }
        return true; // typing owns the keyboard
    }
    if (vk == 27 && detail_item_ >= 0) { // Esc: detail -> list
        detail_item_ = -1;
        drag_setting_ = -1;
        return true;
    }
    return false;
}

int LiquidUi::clicked_item_index() noexcept {
    const int v = clicked_item_;
    clicked_item_ = -1;
    clicked_setting_ = -1;
    clicked_right_ = false;
    return v;
}

void LiquidUi::update(float dt_seconds,
                      float mouse_x,
                      float mouse_y,
                      bool mouse_down,
                      bool mouse_clicked,
                      float wheel_delta,
                      bool mouse_right_clicked) noexcept {
    float dt = dt_seconds;
    if (!std::isfinite(dt) || dt < 0.0f) dt = 0.0f;
    if (dt > 0.1f) dt = 0.1f;

    const float f_open = anim_factor(dt, kOpenRate);
    const float f_hover = anim_factor(dt, kHoverRate);
    const float f_toggle = anim_factor(dt, kToggleRate);

    open_anim_ = approach(open_anim_, open_ ? 1.0f : 0.0f, f_open);
    open_anim_ = std::clamp(open_anim_, 0.0f, 1.0f);

    const UiItem* detail = detail_item_ >= 0 ? item_ptr(detail_item_) : nullptr;
    if (detail_item_ >= 0 && !detail) detail_item_ = -1;

    int visible[kMaxItems];
    const size_t visible_count = visible_items(visible, kMaxItems);

    // Wheel scrolling: left column = categories, right side = item
    // list or detail settings. wheel_delta > 0 is wheel-up.
    if (open_ && categories_ && wheel_delta != 0.0f &&
        std::isfinite(wheel_delta)) {
        const bool over_left =
            point_in_rect(mouse_x, mouse_y, kPanelX, kPanelY, kLeftW, kPanelH);
        const bool over_panel =
            point_in_rect(mouse_x, mouse_y, kPanelX, kPanelY, kPanelW, kPanelH);
        if (over_left) {
            cat_scroll_target_ = std::clamp(
                cat_scroll_target_ - wheel_delta * kWheelRows, 0.0f,
                max_scroll(category_count_, kMaxCatRows));
        } else if (over_panel && detail) {
            const float content_h =
                static_cast<float>(detail->setting_count) * kRowStep +
                (detail->custom_height > 0.0f ? detail->custom_height + 8.0f : 0.0f);
            const float view_h = kDetailListBottom - kDetailListY;
            const float max_off = std::max(0.0f, (content_h - view_h) / kRowStep);
            detail_scroll_target_ = std::clamp(
                detail_scroll_target_ - wheel_delta * kWheelRows, 0.0f, max_off);
        } else if (over_panel) {
            item_scroll_target_ = std::clamp(
                item_scroll_target_ - wheel_delta * kWheelRows, 0.0f,
                max_scroll(visible_count, kMaxListRows));
        }
    }
    const float f_scroll = anim_factor(dt, kScrollRate);
    cat_scroll_ = approach(cat_scroll_, cat_scroll_target_, f_scroll);
    item_scroll_ = approach(item_scroll_, item_scroll_target_, f_scroll);
    detail_scroll_ = approach(detail_scroll_, detail_scroll_target_, f_scroll);

    // Hover detection.
    hovered_category_ = -1;
    hovered_item_ = -1;
    hovered_setting_ = -1;
    hovered_close_ = false;
    if (open_ && categories_) {
        hovered_close_ = point_in_rect(mouse_x, mouse_y, kCloseX, kCloseY,
                                       kCloseSize, kCloseSize);
        if (mouse_y >= kColY && mouse_y <= kCatViewBottom) {
            for (size_t c = 0; c < category_count_; ++c) {
                const float y = kColY +
                    (static_cast<float>(c) - cat_scroll_) * kRowStep;
                if (point_in_rect(mouse_x, mouse_y, kLeftX, y, kLeftRowW, kRowH)) {
                    hovered_category_ = static_cast<int>(c);
                    break;
                }
            }
        }
        if (detail) {
            if (mouse_y >= kDetailListY && mouse_y <= kDetailListBottom) {
                for (size_t i = 0; i < detail->setting_count; ++i) {
                    const float y = kDetailListY +
                        static_cast<float>(i) * kRowStep -
                        detail_scroll_ * kRowStep;
                    if (point_in_rect(mouse_x, mouse_y, kRightX, y, kRightW, kRowH)) {
                        hovered_setting_ = static_cast<int>(i);
                        break;
                    }
                }
            }
        } else if (mouse_y >= kListY && mouse_y <= kListViewBottom) {
            for (size_t l = 0; l < visible_count; ++l) {
                const float y = kListY +
                    (static_cast<float>(l) - item_scroll_) * kRowStep;
                if (point_in_rect(mouse_x, mouse_y, kRightX, y, kRightW, kRowH)) {
                    hovered_item_ = visible[l];
                    break;
                }
            }
        }
    }
    hover_close_anim_ = approach(hover_close_anim_,
                                 hovered_close_ ? 1.0f : 0.0f, f_hover);

    // Custom-editor rect for the host (FlatLayers), virtual units.
    custom_x_ = custom_y_ = custom_w_ = custom_h_ = 0.0f;
    if (open_ && detail && detail->custom_height > 0.0f) {
        custom_x_ = kRightX;
        custom_y_ = kDetailListY +
                    static_cast<float>(detail->setting_count) * kRowStep + 8.0f -
                    detail_scroll_ * kRowStep;
        custom_w_ = kRightW;
        custom_h_ = detail->custom_height;
    }

    // Animations.
    for (size_t c = 0; c < category_count_ && c < kMaxCategories; ++c) {
        const float target = (static_cast<int>(c) == hovered_category_) ? 1.0f : 0.0f;
        hover_cat_anim_[c] = approach(hover_cat_anim_[c], target, f_hover);
    }
    const size_t total = std::min(total_items(), kMaxItems);
    for (size_t i = 0; i < total; ++i) {
        const float hover_target = (static_cast<int>(i) == hovered_item_) ? 1.0f : 0.0f;
        hover_item_anim_[i] = approach(hover_item_anim_[i], hover_target, f_hover);
        const UiItem* item = item_ptr(static_cast<int>(i));
        float toggle_target = 0.0f;
        if (item && item->kind == UiItem::Toggle && item->toggle_value)
            toggle_target = *item->toggle_value ? 1.0f : 0.0f;
        toggle_anim_[i] = approach(toggle_anim_[i], toggle_target, f_toggle);
    }
    if (detail && detail->settings) {
        const size_t n = std::min(detail->setting_count, kMaxSettings);
        for (size_t i = 0; i < n; ++i) {
            const float ht = (static_cast<int>(i) == hovered_setting_) ? 1.0f : 0.0f;
            hover_setting_anim_[i] = approach(hover_setting_anim_[i], ht, f_hover);
            const UiSetting& s = detail->settings[i];
            const float tt = (s.kind == UiSetting::Bool && s.bool_value &&
                              *s.bool_value) ? 1.0f : 0.0f;
            toggle_setting_anim_[i] =
                approach(toggle_setting_anim_[i], tt, f_toggle);
        }
    }

    auto apply_slider = [mouse_x](float* value, float lo, float hi) {
        if (!value) return;
        const float track_x = kRightX + kRightW - kTrackRight - kTrackW;
        float t = std::clamp((mouse_x - track_x) / kTrackW, 0.0f, 1.0f);
        *value = lo + (hi - lo) * t;
    };

    if (!open_ || !categories_) {
        drag_item_ = -1;
        drag_setting_ = -1;
        return;
    }

    const bool over_search = point_in_rect(mouse_x, mouse_y, kRightX, kSearchY,
                                           kSearchW, kSearchH);
    const bool over_back = detail && point_in_rect(
        mouse_x, mouse_y, kRightX, kDetailHeadY, 64.0f, kDetailHeadH);
    // Pill zone of a module row / detail header (toggle or action);
    // the rest of the row opens the detail view, like the old panel.
    const bool over_pill = mouse_x >= kRightX + kRightW - kPillRight - kPillW - 8.0f;

    if (mouse_right_clicked && hovered_close_) {
        // Right-clicking the close button does nothing.
    } else if (mouse_right_clicked && detail && hovered_setting_ >= 0) {
        const UiSetting& s = detail->settings[hovered_setting_];
        if (!s.disabled) {
            clicked_item_ = detail_item_;
            clicked_setting_ = hovered_setting_;
            clicked_right_ = true;
        }
    } else if (mouse_right_clicked && !detail && hovered_item_ >= 0) {
        selected_item_ = hovered_item_;
        detail_item_ = hovered_item_;
        detail_scroll_ = detail_scroll_target_ = 0.0f;
        search_focused_ = false;
    } else if (mouse_clicked) {
        if (hovered_close_) {
            close_requested_ = true;
            search_focused_ = false;
        } else if (over_search) {
            search_focused_ = true;
            detail_item_ = -1;
        } else if (over_back) {
            detail_item_ = -1;
            drag_setting_ = -1;
            search_focused_ = false;
        } else if (hovered_category_ >= 0) {
            search_focused_ = false;
            detail_item_ = -1;
            if (selected_category_ != hovered_category_ || query_len_ > 0) {
                selected_category_ = hovered_category_;
                query_len_ = 0;
                query_[0] = L'\0';
                item_scroll_ = item_scroll_target_ = 0.0f;
                int vis[kMaxItems];
                const size_t vc = visible_items(vis, kMaxItems);
                selected_item_ = vc > 0 ? vis[0] : -1;
            }
        } else if (detail && hovered_setting_ >= 0) {
            search_focused_ = false;
            const UiSetting& s = detail->settings[hovered_setting_];
            if (!s.disabled) {
                if (s.kind == UiSetting::Bool) {
                    if (s.bool_value) *s.bool_value = !*s.bool_value;
                } else if (s.kind == UiSetting::Slider) {
                    drag_setting_ = hovered_setting_;
                    apply_slider(s.slider_value, s.slider_min, s.slider_max);
                } else {
                    clicked_item_ = detail_item_;
                    clicked_setting_ = hovered_setting_;
                    clicked_right_ = false;
                }
            }
        } else if (detail && over_pill &&
                   point_in_rect(mouse_x, mouse_y, kRightX, kDetailHeadY,
                                 kRightW, kDetailHeadH)) {
            // Header pill: toggle / run the module itself.
            search_focused_ = false;
            if (detail->kind == UiItem::Toggle) {
                if (detail->toggle_value)
                    *detail->toggle_value = !*detail->toggle_value;
            } else if (detail->kind == UiItem::Action ||
                       detail->kind == UiItem::List) {
                clicked_item_ = detail_item_;
                clicked_setting_ = -1;
                clicked_right_ = false;
            }
        } else if (!detail && hovered_item_ >= 0) {
            search_focused_ = false;
            const UiItem* item = item_ptr(hovered_item_);
            if (item) {
                selected_item_ = hovered_item_;
                if (!over_pill) {
                    detail_item_ = hovered_item_;
                    detail_scroll_ = detail_scroll_target_ = 0.0f;
                } else if (item->kind == UiItem::Toggle) {
                    if (item->toggle_value)
                        *item->toggle_value = !*item->toggle_value;
                } else if (item->kind == UiItem::Action ||
                           item->kind == UiItem::List) {
                    clicked_item_ = hovered_item_;
                    clicked_setting_ = -1;
                    clicked_right_ = false;
                } else if (item->kind == UiItem::Slider) {
                    drag_item_ = hovered_item_;
                    apply_slider(item->slider_value, item->slider_min,
                                 item->slider_max);
                }
            }
        } else {
            search_focused_ = false;
        }
    }

    if (drag_item_ >= 0) {
        if (!mouse_down) {
            drag_item_ = -1;
        } else if (const UiItem* item = item_ptr(drag_item_)) {
            apply_slider(item->slider_value, item->slider_min, item->slider_max);
        } else {
            drag_item_ = -1;
        }
    }
    if (drag_setting_ >= 0) {
        if (!mouse_down || !detail || !detail->settings ||
            static_cast<size_t>(drag_setting_) >= detail->setting_count) {
            drag_setting_ = -1;
        } else {
            const UiSetting& s = detail->settings[drag_setting_];
            apply_slider(s.slider_value, s.slider_min, s.slider_max);
        }
    }
}

size_t LiquidUi::build_rects(float scale, SdfRect* out, size_t capacity) noexcept {
    if (!out || capacity == 0 || !categories_) return 0;
    const float alpha_mul = std::clamp(open_anim_, 0.0f, 1.0f);
    if (alpha_mul <= 0.001f || !std::isfinite(scale) || scale <= 0.0f) return 0;

    OpenXform xf;
    xf.s = 0.94f + 0.06f * alpha_mul;
    xf.alpha = alpha_mul;
    xf.scale = scale;
    xf.cx = kPanelX + kPanelW * 0.5f;
    xf.cy = kPanelY + kPanelH * 0.5f;

    size_t n = 0;
    auto add = [&](float vx, float vy, float vw, float vh, float radius,
                   const float fill[4], const float border[4], float border_w,
                   float shadow_alpha, float shadow_oy, float shadow_blur,
                   float alpha_mul = 1.0f) {
        if (n >= capacity) return;
        SdfRect& r = out[n++];
        r.x = tx(xf, vx);
        r.y = ty(xf, vy);
        r.w = vw * xf.s * xf.scale;
        r.h = vh * xf.s * xf.scale;
        r.radius = radius * xf.s * xf.scale;
        copy_color(r.fill, fill, xf.alpha * alpha_mul);
        copy_color(r.border, border, xf.alpha * alpha_mul);
        r.border_width = border_w * xf.s * xf.scale;
        r.shadow_alpha = shadow_alpha * xf.alpha * alpha_mul;
        r.shadow_offset_y = shadow_oy * xf.s * xf.scale;
        r.shadow_blur = shadow_blur * xf.s * xf.scale;
    };
    auto add_pill = [&](float row_y, float anim, float fade) {
        const float pill_x = kRightX + kRightW - kPillRight - kPillW;
        const float pill_y = row_y + (kRowH - kPillH) * 0.5f;
        float pill_fill[4];
        mix_color(pill_fill, kToggleOff, kToggleOn, anim);
        add(pill_x, pill_y, kPillW, kPillH, kPillH * 0.5f,
            pill_fill, kClear, 0.0f, 0.0f, 0.0f, 0.0f, fade);
        const float knob_x = pill_x + 3.0f + anim * kKnobTravel;
        add(knob_x, pill_y + 3.0f, kKnobSize, kKnobSize, kKnobSize * 0.5f,
            kKnobFill, kClear, 0.0f, 0.0f, 0.0f, 0.0f, fade);
    };
    auto add_slider = [&](float row_y, float t, float fade) {
        t = std::clamp(t, 0.0f, 1.0f);
        const float track_x = kRightX + kRightW - kTrackRight - kTrackW;
        const float track_y = row_y + (kRowH - kTrackH) * 0.5f;
        add(track_x, track_y, kTrackW, kTrackH, kTrackH * 0.5f,
            kTrackFill, kClear, 0.0f, 0.0f, 0.0f, 0.0f, fade);
        const float knob_x = track_x + t * (kTrackW - kSliderKnob);
        add(knob_x, row_y + (kRowH - kSliderKnob) * 0.5f,
            kSliderKnob, kSliderKnob, kSliderKnob * 0.5f,
            kKnobFill, kClear, 0.0f, 0.0f, 0.0f, 0.0f, fade);
    };

    // Panel.
    add(kPanelX, kPanelY, kPanelW, kPanelH, 12.0f,
        kPanelFill, kPanelBorder, 1.0f, 0.35f, 6.0f, 18.0f);

    // Search box + close button (top-right).
    add(kRightX, kSearchY, kSearchW, kSearchH, 8.0f,
        kSearchFill, search_focused_ ? kSearchFocus : kSearchBorder,
        search_focused_ ? 1.5f : 1.0f, 0.0f, 0.0f, 0.0f);
    {
        float close_fill[4];
        mix_color(close_fill, kCloseFill, kCloseHover, hover_close_anim_);
        add(kCloseX, kCloseY, kCloseSize, kCloseSize, 8.0f,
            close_fill, kSearchBorder, 1.0f, 0.0f, 0.0f, 0.0f);
    }

    // Category rows (scrolled; edge rows fade).
    for (size_t c = 0; c < category_count_; ++c) {
        const float y = kColY +
            (static_cast<float>(c) - cat_scroll_) * kRowStep;
        const float fade = row_fade(y, kColY, kCatViewBottom);
        if (fade <= 0.01f) continue;
        float fill[4];
        const float selected = (static_cast<int>(c) == selected_category_ &&
                                query_len_ == 0) ? 1.0f : 0.0f;
        row_fill(fill, hover_cat_anim_[std::min(c, kMaxCategories - 1)], selected);
        add(kLeftX, y, kLeftRowW, kRowH, 7.0f, fill, kRowBorder, 0.0f, 0.0f, 0.0f, 0.0f, fade);
    }

    const UiItem* detail = detail_item_ >= 0 ? item_ptr(detail_item_) : nullptr;
    int visible[kMaxItems];
    const size_t visible_count = visible_items(visible, kMaxItems);

    if (detail) {
        // Back button + header row.
        float back_fill[4];
        row_fill(back_fill, 0.0f, 0.0f);
        add(kRightX, kDetailHeadY, 64.0f, kDetailHeadH, 7.0f,
            back_fill, kRowBorder, 0.0f, 0.0f, 0.0f, 0.0f);
        if (detail->kind == UiItem::Toggle) {
            const float anim = (detail_item_ < static_cast<int>(kMaxItems))
                                   ? toggle_anim_[detail_item_] : 0.0f;
            add_pill(kDetailHeadY, anim, 1.0f);
        } else if (detail->kind == UiItem::Action ||
                   detail->kind == UiItem::List) {
            const float pill_x = kRightX + kRightW - kPillRight - kPillW;
            add(pill_x, kDetailHeadY + (kRowH - kPillH) * 0.5f,
                kPillW, kPillH, kPillH * 0.5f,
                kToggleOn, kClear, 0.0f, 0.0f, 0.0f, 0.0f);
        }
        // Setting rows.
        if (detail->settings) {
            for (size_t i = 0; i < detail->setting_count; ++i) {
                const UiSetting& s = detail->settings[i];
                const float y = kDetailListY +
                    static_cast<float>(i) * kRowStep -
                    detail_scroll_ * kRowStep;
                const float fade = row_fade(y, kDetailListY, kDetailListBottom);
                if (fade <= 0.01f) continue;
                float fill[4];
                const float hover = i < kMaxSettings ? hover_setting_anim_[i] : 0.0f;
                row_fill(fill, s.disabled ? 0.0f : hover, 0.0f);
                add(kRightX, y, kRightW, kRowH, 7.0f, fill, kRowBorder,
                    0.0f, 0.0f, 0.0f, 0.0f, fade * (s.disabled ? 0.45f : 1.0f));
                if (s.kind == UiSetting::Bool) {
                    const float anim = i < kMaxSettings
                                           ? toggle_setting_anim_[i] : 0.0f;
                    add_pill(y, anim, fade);
                } else if (s.kind == UiSetting::Slider) {
                    float t = 0.0f;
                    if (s.slider_value && s.slider_max > s.slider_min)
                        t = (*s.slider_value - s.slider_min) /
                            (s.slider_max - s.slider_min);
                    add_slider(y, t, fade);
                }
            }
        }
    } else {
        // Module rows (selected category, or search matches).
        for (size_t l = 0; l < visible_count; ++l) {
            const int global = visible[l];
            const UiItem* item = item_ptr(global);
            if (!item) continue;
            const float y = kListY +
                (static_cast<float>(l) - item_scroll_) * kRowStep;
            const float fade = row_fade(y, kListY, kListViewBottom);
            if (fade <= 0.01f) continue;
            const float hover = (global < static_cast<int>(kMaxItems))
                                    ? hover_item_anim_[global] : 0.0f;
            const float selected = (global == selected_item_) ? 1.0f : 0.0f;
            float fill[4];
            row_fill(fill, hover, selected);
            add(kRightX, y, kRightW, kRowH, 7.0f, fill, kRowBorder, 0.0f, 0.0f, 0.0f, 0.0f, fade);
            if (item->kind == UiItem::Toggle) {
                const float anim = (global < static_cast<int>(kMaxItems))
                                       ? toggle_anim_[global] : 0.0f;
                add_pill(y, anim, fade);
            } else if (item->kind == UiItem::Action ||
                       item->kind == UiItem::List) {
                const float pill_x = kRightX + kRightW - kPillRight - kPillW;
                add(pill_x, y + (kRowH - kPillH) * 0.5f,
                    kPillW, kPillH, kPillH * 0.5f,
                    kToggleOn, kClear, 0.0f, 0.0f, 0.0f, 0.0f, fade);
            } else if (item->kind == UiItem::Slider) {
                float t = 0.0f;
                if (item->slider_value && item->slider_max > item->slider_min)
                    t = (*item->slider_value - item->slider_min) /
                        (item->slider_max - item->slider_min);
                add_slider(y, t, fade);
            }
        }
        // Detail box (selected module summary).
        add(kDetailX, kDetailY, kDetailW, kDetailH, 8.0f,
            kDetailFill, kDetailBorder, 1.0f, 0.0f, 0.0f, 0.0f);
    }

    // Scrollbars (only when a list overflows its viewport).
    auto scrollbar = [&](float x, float top, float bottom, size_t count,
                         size_t visible_rows, float scroll) {
        const float ms = max_scroll(count, visible_rows);
        if (ms <= 0.0f) return;
        const float track_h = bottom - top;
        const float thumb_h = std::max(
            24.0f, track_h * static_cast<float>(visible_rows) /
                       static_cast<float>(count));
        const float thumb_y =
            top + (track_h - thumb_h) * std::clamp(scroll / ms, 0.0f, 1.0f);
        add(x, top, 3.0f, track_h, 1.5f, kRowFill, kClear, 0.0f, 0.0f, 0.0f, 0.0f);
        add(x, thumb_y, 3.0f, thumb_h, 1.5f, kRowSelected, kClear,
            0.0f, 0.0f, 0.0f, 0.0f);
    };
    scrollbar(kLeftX + kLeftRowW + 4.0f, kColY, kCatViewBottom,
              category_count_, kMaxCatRows, cat_scroll_);
    if (detail) {
        const float content_h =
            static_cast<float>(detail->setting_count) * kRowStep +
            (detail->custom_height > 0.0f ? detail->custom_height + 8.0f : 0.0f);
        const size_t rows = static_cast<size_t>(std::ceil(content_h / kRowStep));
        scrollbar(kRightX + kRightW + 4.0f, kDetailListY, kDetailListBottom,
                  rows, kMaxDetailRows, detail_scroll_);
    } else {
        scrollbar(kRightX + kRightW + 4.0f, kListY, kListViewBottom,
                  visible_count, kMaxListRows, item_scroll_);
    }

    return n;
}

size_t LiquidUi::build_texts(float scale, TextDraw* out, size_t capacity) noexcept {
    if (!out || capacity == 0 || !categories_) return 0;
    const float alpha_mul = std::clamp(open_anim_, 0.0f, 1.0f);
    if (alpha_mul <= 0.001f || !std::isfinite(scale) || scale <= 0.0f) return 0;

    OpenXform xf;
    xf.s = 0.94f + 0.06f * alpha_mul;
    xf.alpha = alpha_mul;
    xf.scale = scale;
    xf.cx = kPanelX + kPanelW * 0.5f;
    xf.cy = kPanelY + kPanelH * 0.5f;

    size_t n = 0;
    // Query / cursor text lives in member buffers; the glue copies
    // text draws before releasing the UI lock is NOT done, so the
    // search string is rendered from a thread-local snapshot buffer
    // refreshed here (Present thread only).
    static thread_local wchar_t search_buf[80];
    auto add = [&](float vx, float vy, const wchar_t* text, float size_v,
                   const float color[4], bool bold, float alpha_mul = 1.0f) {
        if (n >= capacity || !text || !text[0]) return;
        TextDraw& t = out[n++];
        t.x = tx(xf, vx);
        t.y = ty(xf, vy);
        t.text = text;
        t.style.size_px = size_v * xf.s * xf.scale;
        copy_color(t.style.color, color, xf.alpha * alpha_mul);
        t.style.bold = bold;
    };

    // Search text / placeholder + close glyph.
    if (query_len_ > 0 || search_focused_) {
        size_t i = 0;
        for (; i < query_len_ && i < 70; ++i) search_buf[i] = query_[i];
        if (search_focused_) search_buf[i++] = L'_';
        search_buf[i] = L'\0';
        add(kRightX + 10.0f, kSearchY + 4.0f, search_buf, 13.0f, kTextCol, false);
    } else {
        add(kRightX + 10.0f, kSearchY + 4.0f, L"Search...", 13.0f, kTextDim, false);
    }
    add(kCloseX + 8.0f, kCloseY + 3.0f, L"\u00D7", 16.0f, kTextCol, true);

    // Category labels.
    for (size_t c = 0; c < category_count_; ++c) {
        const float y = kColY +
            (static_cast<float>(c) - cat_scroll_) * kRowStep;
        const float fade = row_fade(y, kColY, kCatViewBottom);
        if (fade <= 0.01f) continue;
        add(kLeftX + 12.0f, y + 7.0f, categories_[c].label, 15.0f, kTextCol,
            static_cast<int>(c) == selected_category_ && query_len_ == 0, fade);
    }

    const UiItem* detail = detail_item_ >= 0 ? item_ptr(detail_item_) : nullptr;
    if (detail) {
        add(kRightX + 10.0f, kDetailHeadY + 7.0f, L"< BACK", 13.0f, kTextCol, true);
        add(kRightX + 76.0f, kDetailHeadY + 6.0f, detail->label, 16.0f, kTextCol, true);
        if ((detail->kind == UiItem::Action || detail->kind == UiItem::List) &&
            detail->action_label) {
            add(kRightX + kRightW - kPillRight - kPillW + 8.0f,
                kDetailHeadY + 8.0f, detail->action_label, 12.0f, kTextCol, true);
        }
        // Description, wrapped by estimated character width (max 2 lines).
        if (detail->description && detail->description[0]) {
            static thread_local wchar_t line_buf[2][96];
            const wchar_t* p = detail->description;
            for (int line = 0; line < 2 && *p; ++line) {
                float w = 0.0f;
                size_t i = 0;
                while (*p && i < 94) {
                    const float cw = (*p >= 0x2E7F) ? 13.0f : 7.0f;
                    if (w + cw > kRightW - 8.0f && i > 0) break;
                    w += cw;
                    line_buf[line][i++] = *p++;
                }
                line_buf[line][i] = L'\0';
                add(kRightX + 2.0f, kDetailDescY + static_cast<float>(line) * 17.0f,
                    line_buf[line], 12.0f, kTextDim, false);
            }
        }
        if (detail->settings) {
            for (size_t i = 0; i < detail->setting_count; ++i) {
                const UiSetting& s = detail->settings[i];
                const float y = kDetailListY +
                    static_cast<float>(i) * kRowStep -
                    detail_scroll_ * kRowStep;
                const float fade = row_fade(y, kDetailListY, kDetailListBottom);
                if (fade <= 0.01f) continue;
                const float a = fade * (s.disabled ? 0.45f : 1.0f);
                add(kRightX + 12.0f, y + 7.0f, s.label, 14.0f, kTextCol, false, a);
                if (s.kind != UiSetting::Bool && s.value[0]) {
                    // Right-aligned by estimate: value sits left of the
                    // pill/slider zone.
                    float vw = 0.0f;
                    for (const wchar_t* p = s.value; *p; ++p)
                        vw += (*p >= 0x2E7F) ? 13.0f : 7.0f;
                    const float zone = (s.kind == UiSetting::Slider)
                                           ? kTrackW + kTrackRight + 8.0f
                                           : 12.0f;
                    add(kRightX + kRightW - zone - vw, y + 7.0f, s.value,
                        13.0f, kTextDim, false, a);
                }
            }
        }
        return n;
    }

    int visible[kMaxItems];
    const size_t visible_count = visible_items(visible, kMaxItems);
    for (size_t l = 0; l < visible_count; ++l) {
        const int global = visible[l];
        const UiItem* item = item_ptr(global);
        if (!item) continue;
        const float y = kListY +
            (static_cast<float>(l) - item_scroll_) * kRowStep;
        const float fade = row_fade(y, kListY, kListViewBottom);
        if (fade <= 0.01f) continue;
        add(kRightX + 12.0f, y + 7.0f, item->label, 15.0f, kTextCol,
            global == selected_item_, fade);
        if ((item->kind == UiItem::Action || item->kind == UiItem::List) &&
            item->action_label) {
            add(kRightX + kRightW - kPillRight - kPillW + 8.0f, y + 8.0f,
                item->action_label, 12.0f, kTextCol, true, fade);
        }
    }
    if (visible_count == 0) {
        add(kRightX + 12.0f, kListY + 7.0f, L"No modules found", 14.0f,
            kTextDim, false);
    }

    // Detail summary box.
    const UiItem* sel = selected_item_ >= 0 ? item_ptr(selected_item_) : nullptr;
    if (sel) {
        add(kDetailX + 14.0f, kDetailY + 10.0f, sel->label, 15.0f, kTextCol, true);
        add(kDetailX + 14.0f, kDetailY + 34.0f, sel->description, 13.0f, kTextDim, false);
    }

    return n;
}

void LiquidUi::blur_regions(float scale, RECT* out, size_t* count) noexcept {
    if (!out || !count) return;
    if (*count == 0) return;
    if (!categories_ || open_anim_ <= 0.001f || !std::isfinite(scale) || scale <= 0.0f) {
        *count = 0;
        return;
    }

    const float s = 0.94f + 0.06f * std::clamp(open_anim_, 0.0f, 1.0f);
    const float cx = kPanelX + kPanelW * 0.5f;
    const float cy = kPanelY + kPanelH * 0.5f;
    const float x0 = (cx + (kPanelX - cx) * s) * scale;
    const float y0 = (cy + (kPanelY - cy) * s) * scale;
    const float x1 = (cx + (kPanelX + kPanelW - cx) * s) * scale;
    const float y1 = (cy + (kPanelY + kPanelH - cy) * s) * scale;

    out[0].left = static_cast<LONG>(std::floor(x0));
    out[0].top = static_cast<LONG>(std::floor(y0));
    out[0].right = static_cast<LONG>(std::ceil(x1));
    out[0].bottom = static_cast<LONG>(std::ceil(y1));
    *count = 1;
}

/*
Open questions (未確定点):
- Mouse coordinates in update() are assumed to be virtual 854x480 canvas units.
  The input source must scale pixel mouse coordinates by 1/scale before calling.
  Confirm the existing input path's coordinate space.
- Click handling uses mouse_clicked as the press edge and mouse_down for slider
  drag. If the existing path sends mouse_clicked on release, adjust the logic.
- Category/item lists scroll with the wheel (smooth, edge rows fade instead
  of clipping). Scrollbars show only on overflow.
- Search filters module rows across categories (name/id/description);
  text entry arrives via search_char/panel_key from the host.
- Detail descriptions wrap by estimated character width (max 2 lines);
  the list summary box description is still single-line.
- Row label text is not clipped to the row width; long labels can overlap the
  toggle pill or slider on the right.
- Selected item and category are internal UI state, not saved to MoonlitConfig.
  Reopening the UI starts at category 0, item 0.
- Toggle values and slider values are mutated through the caller's pointers in
  update(). Saving is the caller's job (existing MoonlitConfig path).
- Category/item counts over kMaxItems (128) are not animated or drawn correctly:
  arrays are capped, click indices can exceed 128, hover/toggle animation is 0.
  Increase kMaxItems if the real settings exceed 128.
- Hit testing uses the unscaled layout while open_ is true. During the 0.94..1.0
  open animation, drawn geometry is slightly smaller than hit areas. Accepted.
- clicked_item_index() returns the flat index across all categories in order.
  The caller must map it back to its own item table.
- build_rects/build_texts truncate output when capacity is too small and return
  the number written. Callers should provide capacity >= rect/text count.
- Slider hit starts when the row is clicked anywhere on the slider row (not just
  the track); apply_slider maps mouse_x to the track range. Clicking the row
  label of a Slider also starts a drag. Confirm this is desired.
- Open/close animation scales the whole UI around the panel center and fades
  alpha. Part 2 blur uses the same scaled panel rectangle.
- No keyboard navigation, gamepad, or sound feedback. Input is mouse only.
- Thread safety: update() and build functions are expected on the Present/UI
  thread, like Parts 1-4.
- Part 5 does not call Part 2/3/4 directly; the Present callback orchestrates
  blur_regions -> Blur::render, build_rects -> SdfRenderer::draw,
  build_texts -> TextRenderer::draw in that order.
*/
} // namespace liquid
