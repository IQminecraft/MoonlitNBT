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
#include <unordered_map>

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
        std::vector<Command>  g_snapshot;
        bool                  g_snapshotValid{false};
        LiquidSink            g_liquidSink;
        std::unordered_map<std::string, float> g_measureCache;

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
                // Drop a chunk, not one element: erase(begin) is O(n)
                // and doing it per command made a full queue quadratic.
                g_commands.erase(g_commands.begin(),
                                 g_commands.begin() + 512);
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
        LiquidSink sink;
        float sinkScale = 1.0f;
        {
            std::scoped_lock lock(g_mutex);
            sink = g_liquidSink;
            sinkScale = scaleLocked();
        }
        if (sink) {
            // Liquid overlay: Fill/Text go to the sink, Item icons
            // stay on the game backend. FillOnly keeps text/item/
            // overlay queued for the text pass, as before.
            std::vector<Command> batch;
            std::vector<Command> items;
            std::vector<Command> keep;
            bool hasItems = false;
            for (auto& cmd : copy) {
                if (cmd.kind == Command::Kind::Item) {
                    hasItems = true;
                    if (phase == backend::Phase::FillOnly)
                        keep.push_back(std::move(cmd));
                    else
                        items.push_back(std::move(cmd));
                } else if (phase == backend::Phase::FillOnly &&
                           (cmd.kind == Command::Kind::Text || cmd.overlay)) {
                    keep.push_back(std::move(cmd));
                } else {
                    batch.push_back(std::move(cmd));
                }
            }
            if (!batch.empty() || hasItems) sink(batch, sinkScale, hasItems);
            const bool ok = backend::flush(uiContext, items, phase);
            std::scoped_lock lock(g_mutex);
            if (ok) {
                g_ready = true;
                for (auto& cmd : keep) g_commands.push_back(std::move(cmd));
                if (phase != backend::Phase::FillOnly)
                    g_lastFlushed = batch.size() + items.size();
            } else {
                for (auto& cmd : items) g_commands.push_back(std::move(cmd));
                for (auto& cmd : keep) g_commands.push_back(std::move(cmd));
            }
            return ok;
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

    void snapshotQueue() {
        std::scoped_lock lock(g_mutex);
        g_snapshot = g_commands;
        g_snapshotValid = true;
    }

    bool replaySnapshot() {
        std::scoped_lock lock(g_mutex);
        if (!g_snapshotValid) return false;
        g_commands = g_snapshot;
        return true;
    }

    void clearSnapshot() {
        std::scoped_lock lock(g_mutex);
        g_snapshot.clear();
        g_snapshotValid = false;
    }

    std::size_t queuedCount() {
        std::scoped_lock lock(g_mutex);
        return g_commands.size();
    }

    std::size_t snapshotCount() {
        std::scoped_lock lock(g_mutex);
        return g_snapshotValid ? g_snapshot.size() : 0;
    }

    void setLiquidSink(LiquidSink sink) {
        std::scoped_lock lock(g_mutex);
        g_liquidSink = std::move(sink);
    }

    void shutdown() {
        // The process is unloading the client: drop the cached ItemStacks WITHOUT
        // calling game code (the items may already be gone).
        backend::releaseItems(false);
        std::scoped_lock lock(g_mutex);
        g_liquidSink = nullptr;
        g_commands.clear();
        g_snapshot.clear();
        g_snapshotValid = false;
        g_measureCache.clear();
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

    namespace {
        // One rounded-rect implementation for the normal and overlay
        // (above-icons) phases. Horizontal strips: full width through
        // the middle, inset by the circle equation inside the corner
        // bands.
        //
        // Smoothness vs command count (2026-12-21, "UIがドット構成 /
        // Flarialみたいに滑らかな曲線に"): the game tessellator has
        // no MSAA and fillRectangle is the only primitive we call, so
        // a curve is always a stack of axis-aligned strips -- the
        // question is only how the strips are spaced. The old scheme
        // spaced bands uniformly in Y (4 bands for a radius-10 panel)
        // plus a soft alpha fringe outside the curve. Uniform-Y is
        // the worst spacing near a corner tip, where the inset
        // changes fastest: the top band of a radius-10 corner jumped
        // 6.6 design units sideways in one 2.5-unit step, which is
        // exactly the visible stair-step / dotted look.
        //
        // Bands are now spaced uniformly in ANGLE around the corner
        // circle. Sideways jump and vertical step per band are then
        // both <= radius*sin(90deg/bands): radius 10 with 6 bands
        // jumps at most 2.6 units (was 6.6), radius 6 with 3 bands
        // at most 3.0 (was 4.5). The alpha fringe is gone -- it
        // blurred the silhouette without fixing the step, and its
        // merged strips cost as much as the finer bands do. Command
        // counts per rounded rect, old -> new:
        //   panel roundedBox r10+r9 : 26 -> 22
        //   pill roundedBox r11+r10 : 24 -> 24
        //   badge roundedBox r7+r6  : 22 -> 16
        //   row / control r6 / r5   :  7 ->  7 (same count, rounder)
        //   title strip r9 top-only :  9 ->  7
        // so the settings panel does not get heavier (the menu pass
        // replays these at every flushText; 781 commands measured
        // 33-134 ms per self flush before the 2026-12-21 cut).
        //
        // What this cannot do: true anti-aliased curves. That needs
        // per-vertex alpha triangles (calling the game's tessellator
        // directly, unanalysed) or an own D3D11/ImGui overlay like
        // Flarial's -- native-resolution MSAA/SDF rendering that
        // this client deliberately does not hook (see draw.hpp).
        // `fringe` now only selects the finer band count for outer
        // silhouettes; inner fills of a bordered box pass false.
        void fillRoundedImpl(const Rect& r, Color color, float radius,
                             Corners corners, bool overlay, bool fringe) {
            if (r.w <= 0.0f || r.h <= 0.0f) return;
            {
                std::scoped_lock lock(g_mutex);
                if (g_liquidSink) {
                    // Liquid SDF draws the rounded rect natively:
                    // one command, no strip decomposition. Corner
                    // selection (Top/Bottom) is approximated as All.
                    const float s = scaleLocked();
                    Command c;
                    c.kind = Command::Kind::Fill;
                    c.rect = toGame(r, s);
                    c.color = color;
                    c.overlay = overlay;
                    c.radius = std::clamp(radius, 0.0f,
                                          std::min(r.w, r.h) * 0.5f) * s;
                    push(std::move(c));
                    return;
                }
            }
            const auto emit = [overlay](const Rect& strip, Color c) {
                if (overlay) fillRectOverlay(strip, c);
                else fillRect(strip, c);
            };
            const float rad =
                std::clamp(radius, 0.0f, std::min(r.w, r.h) * 0.5f);
            if (rad < 0.75f) {
                emit(r, color);
                return;
            }
            const bool roundTop = corners != Corners::Bottom;
            const bool roundBottom = corners != Corners::Top;
            const int bands = fringe ? (rad >= 9.0f  ? (rad >= 10.5f ? 7 : 6)
                                        : rad >= 7.0f ? 5
                                                      : 3)
                                     : (rad >= 8.0f ? 4 : 3);
            constexpr float kPi = 3.14159265358979323846f;
            const float step = (kPi * 0.5f) / static_cast<float>(bands);

            // Top corner bands, tip first: phi from 0 (top edge,
            // inset = rad) to 90deg (side edge, inset = 0); the
            // strip inset is taken at the band's mid-angle.
            if (roundTop) {
                for (int i = 0; i < bands; ++i) {
                    const float phi0 = step * static_cast<float>(i);
                    const float phi1 = phi0 + step;
                    const float y0 = r.y + rad * (1.0f - std::cos(phi0));
                    const float y1 = r.y + rad * (1.0f - std::cos(phi1));
                    const float inset =
                        rad * (1.0f - std::sin((phi0 + phi1) * 0.5f));
                    emit(Rect{r.x + inset, y0, r.w - inset * 2.0f, y1 - y0},
                         color);
                }
            }
            const float midTop = roundTop ? r.y + rad : r.y;
            const float midBottom =
                roundBottom ? r.bottom() - rad : r.bottom();
            if (midBottom > midTop)
                emit(Rect{r.x, midTop, r.w, midBottom - midTop}, color);
            // Bottom corner bands, side first (mirror of the top):
            // phi from 0 (side edge, inset = 0) to 90deg (bottom
            // edge, inset = rad).
            if (roundBottom) {
                for (int i = 0; i < bands; ++i) {
                    const float phi0 = step * static_cast<float>(i);
                    const float phi1 = phi0 + step;
                    const float y0 =
                        r.bottom() - rad + rad * std::sin(phi0);
                    const float y1 =
                        r.bottom() - rad + rad * std::sin(phi1);
                    const float inset =
                        rad * (1.0f - std::cos((phi0 + phi1) * 0.5f));
                    emit(Rect{r.x + inset, y0, r.w - inset * 2.0f, y1 - y0},
                         color);
                }
            }
        }
    } // namespace

    void fillRoundedRect(const Rect& r, Color color, float radius,
                         Corners corners, bool fringe) {
        fillRoundedImpl(r, color, radius, corners, false, fringe);
    }

    void fillRoundedRectOverlay(const Rect& r, Color color, float radius,
                                Corners corners, bool fringe) {
        fillRoundedImpl(r, color, radius, corners, true, fringe);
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
        // Cache first (see draw.hpp): the same names/badges/descriptions
        // are measured every frame and a game measure is ~1 ms. The
        // result is in DESIGN units, so a uiScale change does not
        // invalidate it. Key includes the size (HUD editor resize).
        std::string key(str);
        key += '@';
        key += std::to_string(static_cast<int>(size * 10.0f));
        {
            std::scoped_lock lock(g_mutex);
            if (const auto it = g_measureCache.find(key);
                it != g_measureCache.end()) {
                return it->second;
            }
        }
        const float s = uiScale();
        // The game's measure runs on the GAME font size; the answer is then
        // returned in DESIGN units so it can be compared with a Rect from the
        // same module.
        const float measured = backend::measure(str, size * s);
        if (measured < 0.0f) {
            // No font captured yet: estimate, and do NOT cache it --
            // the first real measurement must replace it.
            return static_cast<float>(str.size()) * size * 0.55f;
        }
        const float width = measured / s;
        {
            std::scoped_lock lock(g_mutex);
            if (g_measureCache.size() >= 1024) g_measureCache.clear();
            g_measureCache.emplace(std::move(key), width);
        }
        return width;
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
