#pragma once

// Part 5: Liquid UI state, layout, and animations.
// - Data model is generic and does not depend on MoonlitConfig.
// - Virtual canvas is 854x480. build_rects/build_texts/blur_regions take a scale
//   and convert virtual coordinates to target pixels.
// - update() receives mouse coordinates in virtual canvas coordinates.
// - Uses SdfRect (Part 3) and TextStyle (Part 4) for rendering output.
// - No exceptions. No saving/loading of config values.
// - Open questions are listed at the end of liquid_ui.cpp.

#include "liquid_sdf.hpp"
#include "liquid_text.hpp"

#include <cstddef>

namespace liquid {

// One editable setting row in the Liquid detail view. The host owns
// the storage; bool/slider values are mirrors the Present thread may
// flip/drag and the game thread reconciles (same contract as the
// module toggle mirror). `value` is a fixed buffer the host refreshes
// under the glue UI lock, so no allocation crosses threads.
struct UiSetting {
    const wchar_t* label = nullptr;
    const wchar_t* description = nullptr;
    enum Kind { Bool, Slider, Enum, Action, Keybind } kind = Bool;
    bool* bool_value = nullptr;    // Bool only; may be null
    float* slider_value = nullptr; // Slider only; may be null
    float slider_min = 0.0f;
    float slider_max = 1.0f;
    bool disabled = false;         // e.g. world-only action on the menu
    wchar_t value[64] = {};        // display text (Enum/Action/Keybind/Slider)
};

struct UiItem {
    const char* id;
    const wchar_t* label;
    const wchar_t* description;
    enum Kind { Toggle, Action, Slider, List } kind;
    bool* toggle_value;    // Toggle only; may be null
    float* slider_value;   // Slider only; may be null
    float slider_min;
    float slider_max;
    // Detail view (settings editor). `settings` may be null.
    const UiSetting* settings = nullptr;
    size_t setting_count = 0;
    // Pill text for Action rows ("OPEN" / "RUN" / "Insert"); null = none.
    const wchar_t* action_label = nullptr;
    // Extra custom-editor height below the settings (FlatLayers);
    // the host draws it through the overlay path at detail_custom_rect().
    float custom_height = 0.0f;
};

struct UiCategory {
    const wchar_t* label;
    const UiItem* items;
    size_t item_count;
};

class LiquidUi {
public:
    struct TextDraw {
        float x, y;
        const wchar_t* text;
        TextStyle style;
        // Overlay texts only: box width (pixels) + alignment
        // (0 left, 1 center, 2 right), resolved by the glue with
        // real text measurement. Panel texts leave these zero.
        float box_w = 0.0f;
        float box_h = 0.0f;
        int align = 0;
    };

    LiquidUi() noexcept = default;

    // Stores the category table. The caller owns the pointed-to data and must
    // keep it alive while the UI uses it.
    void set_categories(const UiCategory* categories, size_t count) noexcept;

    void set_open(bool open) noexcept;
    bool is_open() const noexcept { return open_; }

    // Advances animations, updates hover, and handles clicks and slider drags.
    // Mouse coordinates are in virtual 854x480 canvas units.
    void update(float dt_seconds,
                float mouse_x,
                float mouse_y,
                bool mouse_down,
                bool mouse_clicked,
                float wheel_delta = 0.0f,
                bool mouse_right_clicked = false) noexcept;

    // Layout output for rendering. Returns the number of entries written.
    size_t build_rects(float scale, SdfRect* out, size_t capacity) noexcept;
    size_t build_texts(float scale, TextDraw* out, size_t capacity) noexcept;

    // Writes the blur rectangle(s) in target pixels. *count is in/out capacity.
    void blur_regions(float scale, RECT* out, size_t* count) noexcept;

    // Flat index of the clicked Action/List item, or -1. Clears the value on read.
    int clicked_item_index() noexcept;
    // Setting index of the clicked detail setting row, or -1 when the
    // pending click was a module row. Peek before clicked_item_index().
    int clicked_setting_index() const noexcept { return clicked_setting_; }
    // True once after the top-right close button was clicked.
    bool take_close_request() noexcept {
        const bool v = close_requested_;
        close_requested_ = false;
        return v;
    }
    bool detail_open() const noexcept { return detail_item_ >= 0; }
    int detail_item_index() const noexcept { return detail_item_; }
    bool search_focused() const noexcept { return search_focused_; }
    // Typed character for the search box (game thread via glue queue).
    void search_char(wchar_t ch) noexcept;
    // Search/detail key: 8=Backspace, 46=Delete, 27=Esc, 13=Enter.
    // Returns true when consumed inside the panel.
    bool panel_key(int vk) noexcept;
    // Custom-editor rect in virtual units for the open detail item
    // (w/h zero when none). Updated by update().
    void detail_custom_rect(float* x, float* y, float* w, float* h) const noexcept {
        if (x) *x = custom_x_;
        if (y) *y = custom_y_;
        if (w) *w = custom_w_;
        if (h) *h = custom_h_;
    }
    // True when the pending clicked item came from a right click
    // (any row kind; the host uses it for "open detail"). Peek
    // before clicked_item_index(), which clears it.
    bool clicked_item_right() const noexcept { return clicked_right_; }

private:
    static constexpr size_t kMaxItems = 128;
    static constexpr size_t kMaxCategories = 32;

    size_t total_items() const noexcept;
    // Flat indices matching the search query (all items when empty,
    // restricted to the selected category when empty). Returns count.
    size_t visible_items(int* out, size_t capacity) const noexcept;
    const UiItem* item_ptr(int global) const noexcept;
    int item_global_index(int category, int local) const noexcept;
    bool item_from_global(int global, const UiItem** out_item,
                          int* out_category, int* out_local) const noexcept;

    const UiCategory* categories_ = nullptr;
    size_t category_count_ = 0;

    bool open_ = false;
    float open_anim_ = 0.0f;

    int selected_category_ = 0;
    int selected_item_ = -1;
    int hovered_category_ = -1;
    int hovered_item_ = -1;
    int drag_item_ = -1;
    int clicked_item_ = -1;
    int clicked_setting_ = -1;
    bool clicked_right_ = false;
    bool close_requested_ = false;
    float hover_close_anim_ = 0.0f;
    bool hovered_close_ = false;

    // Search (filters module rows across categories while non-empty).
    wchar_t query_[64] = {};
    size_t query_len_ = 0;
    bool search_focused_ = false;

    // Detail view: flat index of the module whose settings are shown.
    int detail_item_ = -1;
    int hovered_setting_ = -1;
    int drag_setting_ = -1;
    float detail_scroll_ = 0.0f;
    float detail_scroll_target_ = 0.0f;
    float custom_x_ = 0.0f, custom_y_ = 0.0f, custom_w_ = 0.0f, custom_h_ = 0.0f;
    static constexpr size_t kMaxSettings = 64;
    float hover_setting_anim_[kMaxSettings] = {};
    float toggle_setting_anim_[kMaxSettings] = {};

    // Smooth scroll offsets in rows (animated toward the targets).
    float cat_scroll_ = 0.0f;
    float cat_scroll_target_ = 0.0f;
    float item_scroll_ = 0.0f;
    float item_scroll_target_ = 0.0f;

    float hover_item_anim_[kMaxItems] = {};
    float toggle_anim_[kMaxItems] = {};
    float hover_cat_anim_[kMaxCategories] = {};
};

} // namespace liquid
