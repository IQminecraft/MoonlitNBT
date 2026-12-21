//
// Moonlit Client - DrawUtils command queue and backend dispatch
//
#include "draw.hpp"

#include "../../core/log.hpp"
#include "../../core/perf.hpp"
#include "../flags.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace mc::draw {
    namespace {

        constexpr std::size_t kMaxQueued = 8192;

        // The design canvas the modules were laid out for. 854x480 is the size
        // the ClickGui and the item panel were built against; everything below
        // that is scaled down so the windows stop covering the whole screen on
        // the measured 512x274 (guiScale 5) UI.
        constexpr float kDesignW = 854.0f;
        constexpr float kDesignH = 480.0f;
        constexpr float kMinUiScale = 0.45f;

        std::mutex            g_mutex;
        std::vector<Command>  g_commands;
        Size                  g_screen{};
        float                 g_scale{1.0f};
        bool                  g_ready{false};
        bool                  g_overflowLogged{false};
        std::size_t           g_lastFlushed{0};

        // The ONE conversion between design units and game units.
        [[nodiscard]] float uiScaleFor(const Size& screen) noexcept {
            // Before the first metrics refresh the size is 0x0; 1.0 keeps the
            // very first frame from being drawn (or hit-tested) at 0.45.
            if (screen.w <= 1.0f || screen.h <= 1.0f) return 1.0f;
            const float s = std::min(screen.w / kDesignW, screen.h / kDesignH);
            return std::clamp(s, kMinUiScale, 1.0f);
        }

        [[nodiscard]] float scaleLocked() noexcept { return uiScaleFor(g_screen); }

        [[nodiscard]] Rect toGame(const Rect& r, float s) noexcept {
            return Rect{r.x * s, r.y * s, r.w * s, r.h * s};
        }

        void push(Command&& c) {
            // Caller holds g_mutex.
            if (g_commands.size() >= kMaxQueued) {
                if (!g_overflowLogged) {
                    log::warn("draw: コマンドキューが上限に達しました (古いフレームを破棄)");
                    g_overflowLogged = true;
                }
                g_commands.erase(g_commands.begin());
            }
            g_commands.push_back(std::move(c));
        }

    } // namespace

    // One implementation for "execute the queue, or one half of it".
    static bool flushPhase(void* uiContext, backend::Phase phase);


    void beginFrame() {
        // The queue is normally emptied by flush(). If a frame produced commands
        // while no context was available, they stay queued for the next frame;
        // dropping them here would make the UI blink.
        std::scoped_lock lock(g_mutex);
        if (g_commands.size() > kMaxQueued) {
            g_commands.erase(g_commands.begin(),
                             g_commands.begin() +
                                 static_cast<std::ptrdiff_t>(g_commands.size() - kMaxQueued));
        }
        g_overflowLogged = false;
    }

    bool flush(void* uiContext) {
        // Which phase: with fillmode=1 the fills run here, right before the text
        // (they still land under every string, because text is only queued);
        // with fillmode=2 the fills already ran in the context constructor and
        // this call is text-only.
        const auto& flags = mc::flags::get();
        const auto phase = (flags.fill && flags.fillMode == 1) ? backend::Phase::Both
                                                             : backend::Phase::TextOnly;
        return flushPhase(uiContext, phase);
    }

    bool flushFills(void* uiContext) {
        const auto& flags = mc::flags::get();
        if (!flags.fill) return true;
        return flushPhase(uiContext, backend::Phase::FillOnly);
    }

    bool flushPhase(void* uiContext, backend::Phase phase) {
        if (!uiContext) return false;
        std::vector<Command> copy;
        {
            std::scoped_lock lock(g_mutex);
            if (g_commands.empty() && !mc::flags::get().marker) {
                // Nothing to do. This is the common case when the detour happens to
                // be attached to a function the game calls many times per frame --
                // doing validation work here was measurable input/render lag.
                return true;
            }
            if (g_commands.empty()) {
                // Still allow the backend to refresh metrics/font on an empty
                // frame, otherwise the first populated frame has stale metrics.
                g_ready = backend::flush(uiContext, g_commands, phase) || g_ready;
                return true;
            }
            copy.swap(g_commands);
        }
        const bool ok = backend::flush(uiContext, copy, phase);
        {
            std::scoped_lock lock(g_mutex);
            if (ok) {
                g_ready = true;
                if (phase == backend::Phase::FillOnly) {
                    // Fills are done; TEXT commands (and the OVERLAY fills,
                    // which belong above the icons) must stay queued for the
                    // game's flushText, and the normal fill commands must NOT be
                    // replayed. ITEM commands are also skipped by the fill-only
                    // pass, so dropping them here made every icon disappear when
                    // fillmode=2 was used (the icons are drawn in the text pass).
                    for (auto& cmd : copy) {
                        if (cmd.kind == Command::Kind::Text ||
                            cmd.kind == Command::Kind::Item ||
                            (cmd.kind == Command::Kind::Fill && cmd.overlay)) {
                            g_commands.push_back(std::move(cmd));
                        }
                    }
                } else {
                    g_lastFlushed = copy.size();
                }
            } else if (!copy.empty()) {
                // Put the frame back. Dropping it was the old behaviour and it
                // contradicted the comment in beginFrame(): the UI disappeared for
                // a frame whenever the context was momentarily unusable.
                if (copy.size() + g_commands.size() > kMaxQueued) {
                    const std::size_t drop =
                        copy.size() + g_commands.size() - kMaxQueued;
                    if (drop >= copy.size()) {
                        copy.clear();
                    } else {
                        copy.erase(copy.begin(),
                                   copy.begin() + static_cast<std::ptrdiff_t>(drop));
                    }
                }
                copy.insert(copy.end(), g_commands.begin(), g_commands.end());
                g_commands.swap(copy);
            }
        }
        return ok;
    }

    void clearQueue() {
        std::scoped_lock lock(g_mutex);
        g_commands.clear();
    }

    void shutdown() {
        // The process is unloading the client: drop the cached ItemStacks WITHOUT
        // calling game code (the items may already be gone).
        backend::releaseItems(false);
        std::scoped_lock lock(g_mutex);
        g_commands.clear();
        g_ready = false;
        g_screen = {};
        g_scale = 1.0f;
    }

    bool ready() {
        std::scoped_lock lock(g_mutex);
        return g_ready;
    }

    std::size_t lastCommandCount() {
        std::scoped_lock lock(g_mutex);
        return g_lastFlushed;
    }

    void fillRect(const Rect& r, Color color) {
        if (r.w <= 0.0f || r.h <= 0.0f) return;
        mc::perf::fillCmd();
        std::scoped_lock lock(g_mutex);
        const float s = scaleLocked();
        Command c;
        c.kind = Command::Kind::Fill;
        c.rect = toGame(r, s);
        c.color = color;
        push(std::move(c));
    }

    void fillRoundedRect(const Rect& r, Color color, float radius,
                         Corners corners) {
        if (r.w <= 0.0f || r.h <= 0.0f) return;
        const float rad =
            std::clamp(radius, 0.0f, std::min(r.w, r.h) * 0.5f);
        if (rad < 0.75f) {
            fillRect(r, color);
            return;
        }
        const bool roundTop = corners != Corners::Bottom;
        const bool roundBottom = corners != Corners::Top;
        // Horizontal strips: full width through the middle, inset
        // by the circle equation inside the corner bands.
        float y = r.y;
        while (y < r.bottom() - 0.01f) {
            const bool inTop = roundTop && y < r.y + rad;
            const bool inBottom =
                roundBottom && y + 1.0f > r.bottom() - rad;
            if (!inTop && !inBottom) {
                const float midBottom =
                    roundBottom ? r.bottom() - rad : r.bottom();
                fillRect(Rect{r.x, y, r.w, midBottom - y}, color);
                y = midBottom;
                continue;
            }
            const float stripH = std::min(1.0f, r.bottom() - y);
            const float midY = y + stripH * 0.5f;
            const float dy = inTop ? (r.y + rad) - midY
                                   : midY - (r.bottom() - rad);
            const float inset =
                rad - std::sqrt(std::max(0.0f, rad * rad - dy * dy));
            fillRect(Rect{r.x + inset, y, r.w - inset * 2.0f, stripH},
                     color);
            y += stripH;
        }
    }

    void fillRectOverlay(const Rect& r, Color color) {
        if (r.w <= 0.0f || r.h <= 0.0f) return;
        std::scoped_lock lock(g_mutex);
        const float s = scaleLocked();
        Command c;
        c.kind = Command::Kind::Fill;
        c.rect = toGame(r, s);
        c.color = color;
        c.overlay = true;
        push(std::move(c));
    }

    void strokeRect(const Rect& r, Color color, float thickness) {
        if (r.w <= 0.0f || r.h <= 0.0f) return;
        // The rectangles stay in DESIGN units here; fillRect applies the one
        // conversion, so a border is never scaled twice.
        const float t = std::max(0.5f, thickness);
        fillRect(Rect{r.x, r.y, r.w, t}, color);              // top
        fillRect(Rect{r.x, r.y + r.h - t, r.w, t}, color);    // bottom
        fillRect(Rect{r.x, r.y, t, r.h}, color);              // left
        fillRect(Rect{r.x + r.w - t, r.y, t, r.h}, color);    // right
    }

    void strokeRectOverlay(const Rect& r, Color color, float thickness) {
        if (r.w <= 0.0f || r.h <= 0.0f) return;
        const float t = std::max(0.5f, thickness);
        fillRectOverlay(Rect{r.x, r.y, r.w, t}, color);
        fillRectOverlay(Rect{r.x, r.y + r.h - t, r.w, t}, color);
        fillRectOverlay(Rect{r.x, r.y, t, r.h}, color);
        fillRectOverlay(Rect{r.x + r.w - t, r.y, t, r.h}, color);
    }

    void text(const Rect& r, std::string_view str, Color color, float size, Align align,
              bool shadow) {
        if (str.empty()) return;
        mc::perf::textCmd();
        mc::perf::allocOwn();   // the command owns a std::string copy
        std::scoped_lock lock(g_mutex);
        const float s = scaleLocked();
        Command c;
        c.kind = Command::Kind::Text;
        c.rect = toGame(r, s);
        c.color = color;
        c.size = size * s;
        c.align = align;
        c.shadow = shadow;
        c.text.assign(str);
        push(std::move(c));
    }

    void textAt(float x, float y, std::string_view str, Color color, float size,
                bool shadow) {
        const float h = lineHeight(size);
        text(Rect{x, y, 4096.0f, h}, str, color, size, Align::Left, shadow);
    }

    void item(float x, float y, void* itemPtr, std::uint16_t aux, float scale) {
        if (!itemPtr) return;
        mc::perf::itemCmd();
        std::scoped_lock lock(g_mutex);
        const float s = scaleLocked();
        Command c;
        c.kind = Command::Kind::Item;
        c.rect = Rect{x * s, y * s, 0.0f, 0.0f};
        c.item = itemPtr;
        c.aux = aux;
        c.scale = scale;
        push(std::move(c));
    }

    void itemCacheClear(bool destroyGameObjects) {
        backend::releaseItems(destroyGameObjects);
    }

    float measureText(std::string_view str, float size) {
        if (str.empty()) return 0.0f;
        const float s = uiScale();
        // The game's measure runs on the GAME font size; the answer is then
        // returned in DESIGN units so it can be compared with a Rect from the
        // same module.
        return backend::measure(str, size * s) / s;
    }

    float lineHeight(float size) {
        // A layout quantity (design units): the glyph box plus one pixel of
        // leading, exactly as before the scale was introduced.
        return size + 3.0f;
    }

    void refreshMetrics() { backend::refresh(); }

    Size screen() {
        std::scoped_lock lock(g_mutex);
        return g_screen;
    }

    float guiScale() {
        std::scoped_lock lock(g_mutex);
        return g_scale;
    }

    float uiScale() {
        std::scoped_lock lock(g_mutex);
        return scaleLocked();
    }

    Size virtualScreen() {
        std::scoped_lock lock(g_mutex);
        const float s = scaleLocked();
        return Size{g_screen.w / s, g_screen.h / s};
    }

    void setMetrics(float width, float height, float scale) {
        std::scoped_lock lock(g_mutex);
        g_screen = Size{width, height};
        g_scale = (scale > 0.01f) ? scale : 1.0f;
    }

} // namespace mc::draw
