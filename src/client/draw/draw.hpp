#pragma once
//
// Moonlit Client - DrawUtils: the only drawing surface the UI uses
// ----------------------------------------------------------------
// Everything is expressed as game-renderer work:
//   * filled / outlined rectangles      -> the game's ScreenRenderer::fill
//   * text + text measurement           -> the game's Font / UI render context
//   * colours                           -> RGBA floats
//
// No ImGui, no D3D11/DXGI Present hook, no self-owned font or texture. The
// window/GUI scale comes from the game's own UI state (GuiData / ScreenContext),
// never from a resolution calculation of our own.
//
// Immediate-mode with a one-frame command queue
// ---------------------------------------------
// The scene render hook (InGamePlayScreen::render) is the place where modules
// run onRenderPost. The UI render context those commands need is a stack object
// that only lives inside UIScene::render, so modules RECORD into a command list
// and the render bridge FLUSHES it while the context is alive.
//
// UNITS: two spaces, converted in exactly ONE place each.
//
//   * MODULES work in VIRTUAL design units on an 854x480 canvas
//     (`virtualScreen()` = game UI size / `uiScale()`).
//   * The GAME draws in the game's own GUI-scaled units (`screen()`).
//
// `fillRect` / `strokeRect` / `text` / `item` multiply the coordinates and the
// font size by `uiScale()` as they RECORD, so the backend only ever sees game
// units, and the input bridge divides the mouse by `uiScale()` before the
// modules see it. `measureText()` likewise divides its result, so a module can
// compare a measured width with the cell it drew. A module must never multiply
// by `uiScale()` itself: that would make drawing and hit-testing disagree.
//
#include <cstddef>
#include <functional>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace mc::draw {

    struct Color {
        float r{1.0f};
        float g{1.0f};
        float b{1.0f};
        float a{1.0f};

        [[nodiscard]] static constexpr Color rgb(float r, float g, float b,
                                                 float a = 1.0f) noexcept {
            return Color{r, g, b, a};
        }
        [[nodiscard]] static constexpr Color rgba(std::uint32_t hex) noexcept {
            return Color{static_cast<float>((hex >> 24) & 0xFF) / 255.0f,
                         static_cast<float>((hex >> 16) & 0xFF) / 255.0f,
                         static_cast<float>((hex >> 8) & 0xFF) / 255.0f,
                         static_cast<float>(hex & 0xFF) / 255.0f};
        }
        [[nodiscard]] Color withAlpha(float alpha) const noexcept {
            return Color{r, g, b, alpha};
        }
    };

    struct Rect {
        float x{0.0f};
        float y{0.0f};
        float w{0.0f};
        float h{0.0f};

        [[nodiscard]] float right() const noexcept { return x + w; }
        [[nodiscard]] float bottom() const noexcept { return y + h; }
        [[nodiscard]] bool contains(float px, float py) const noexcept {
            return px >= x && px < x + w && py >= y && py < y + h;
        }
    };

    struct Size {
        float w{0.0f};
        float h{0.0f};
    };

    enum class Align { Left, Center, Right };

    // One recorded primitive. Public so the game backend (draw_game.cpp) can
    // execute the queue without a second type.
    struct Command {
        enum class Kind { Fill, Text, Item } kind{Kind::Fill};
        Rect        rect;
        Color       color;
        float       thickness{1.0f};
        float       size{10.0f};
        Align       align{Align::Left};
        bool        shadow{true};
        // Fill only: draw this rectangle in the TEXT phase, i.e. ABOVE the item
        // icons. The tooltip plate needs it -- the backend paints every normal
        // fill (panels) first, then icons, then text, so a tooltip background
        // recorded as a normal fill would sit under the icons it covers.
        bool        overlay{false};
        // Fill only: corner radius in GAME units (Liquid overlay
        // SDF rendering; the game backend ignores it because rounded
        // rects reach it pre-decomposed into strips).
        float       radius{0.0f};
        std::string text;
        // Kind::Item only: the game's own Item* (`Entry::item` from the item
        // registry), the Damage/aux value, where the icon's TOP-LEFT goes, and
        // the size multiplier handed to the game's HUD item renderer.
        void*        item{};
        std::uint16_t aux{0};
        float        scale{1.0f};
    };

    namespace backend {
        // Which half of the queue to execute. Fill and Text are split because they
        // run at different points of the game's UI pass: `fillRectangle` paints
        // immediately into the tessellator, text items are queued for the game's
        // own flushText.
        enum class Phase { Both, FillOnly, TextOnly };

        // Implemented in draw_game.cpp. `flush` uses a live
        // MinecraftUIRenderContext*; measure/lineHeight use the game font that
        // the last successful flush captured.
        bool  flush(void* uiContext, const std::vector<Command>& commands,
                    Phase phase = Phase::Both);
        // Reads a usable Font* out of a live context (called for every UI context
        // construction, including menu screens, so the font does not depend on the
        // game queueing text in the same frame).
        void  observeContext(void* uiContext);
        // Game-font width in GAME units, or -1 when no font has been
        // captured yet (caller falls back to an estimate and must not
        // cache it). The resolved font function is cached per font:
        // re-validating it per call was a VirtualQuery pair each time.
        float measure(std::string_view text, float size);
        float lineHeight(float size);
        void  refresh();
        // Frees the cached item stacks (see draw::itemCacheClear).
        void  releaseItems(bool destroyGameObjects);
    } // namespace backend

    // ------------------------------------------------------------ lifecycle
    // Clears the command list. Called at the start of the scene render detour.
    void beginFrame();

    // Executes the queued TEXT commands with a live UI render context. Called by
    // the render bridge from the flushText detour, where both the context and its
    // ScreenContext are valid. `uiContext` is a MinecraftUIRenderContext*.
    // Returns false when the backend cannot draw; the queue is then restored so
    // no command is lost (bounded by the queue cap).
    bool flush(void* uiContext);

    // Executes only the queued FILL commands and keeps the text commands queued.
    // Used when `fillmode=2` (fills at the start of the UI pass, from the context
    // constructor) and by the diagnostics behind MoonlitFlags.txt.
    bool flushFills(void* uiContext);

    // Drops everything (eject).
    void shutdown();

    // Liquid overlay sink (2026-12-30, old UI retired): when set,
    // flush() hands Fill/Text commands to the sink (drawn by the
    // Liquid Present path: blur + SDF + DWrite) instead of the game
    // renderer, and only Item commands (icons, which need the
    // game's item renderer) still go through the backend. Rounded
    // rects are then recorded as ONE command with `radius` instead
    // of horizontal strips. `uiScale` converts command (game) units
    // back to design units; `hasItems` tells the overlay icons sit
    // under it. Clearing the sink restores the old game path (the
    // code stays, it is just never selected any more).
    using LiquidSink =
        std::function<void(const std::vector<Command>&, float, bool)>;
    void setLiquidSink(LiquidSink sink);

    // Drops queued commands without drawing them. The menu UI uses this
    // before re-queueing itself at flushText time (see render_bridge).
    void clearQueue();

    // Command snapshot / replay (menu UI, 2026-12-21): the settings
    // panel is BUILT once per menu frame (input pass) and its recorded
    // commands are replayed at every flushText of the pass so it paints
    // above each game screen. Rebuilding it at every flushText (the old
    // menuDrawOnly) multiplied the build cost -- including ~1 ms game
    // text-measure calls -- by the number of flushText calls per frame.
    void snapshotQueue();
    // Replaces the queue with the snapshot; false when none is stored.
    bool replaySnapshot();
    void clearSnapshot();
    [[nodiscard]] std::size_t queuedCount();
    [[nodiscard]] std::size_t snapshotCount();

    // True once at least one flush succeeded, i.e. the game renderer is known to
    // be usable.
    [[nodiscard]] bool ready();

    // How many commands were drawn by the last successful flush (diagnostics).
    [[nodiscard]] std::size_t lastCommandCount();

    // ----------------------------------------------------------- primitives
    void fillRect(const Rect& r, Color color);
    // Which corners a rounded rect rounds (Top/Bottom = only that
    // pair, for title/footer strips inside a rounded panel).
    enum class Corners { All, Top, Bottom };
    // Rounded-corner fill, composed of horizontal fillRect strips
    // (the game renderer has no rounded primitive). Radius is in
    // design units and clamped to half the smaller side, so
    // radius = h/2 gives a pill.
    // Bands are spaced uniformly in angle around the corner (see
    // draw.cpp), not uniformly in Y. `fringe` selects the finer
    // band count for outer silhouettes; inner fills of a bordered
    // box pass false -- the outer fill already defines the
    // silhouette, and fewer inner bands keep the flush cheap.
    void fillRoundedRect(const Rect& r, Color color, float radius,
                         Corners corners = Corners::All, bool fringe = true);
    // Same, but painted in the TEXT phase: above the item icons, immediately
    // before the strings. Only for things that must cover an icon (tooltips).
    void fillRectOverlay(const Rect& r, Color color);
    // Rounded variant of fillRectOverlay (tooltips above item icons).
    void fillRoundedRectOverlay(const Rect& r, Color color, float radius,
                                Corners corners = Corners::All,
                                bool fringe = true);
    void strokeRect(const Rect& r, Color color, float thickness = 1.0f);
    // Overlay variant of strokeRect (tooltips).
    void strokeRectOverlay(const Rect& r, Color color, float thickness = 1.0f);
    // Draws text inside `r`. The baseline is the rect's vertical centre.
    void text(const Rect& r, std::string_view text, Color color, float size = 10.0f,
              Align align = Align::Left, bool shadow = true);
    // Convenience for a top-left anchored line.
    void textAt(float x, float y, std::string_view text, Color color,
                float size = 10.0f, bool shadow = true);

    // Records a game-side item icon whose TOP-LEFT is (x, y) in VIRTUAL units.
    // The backend builds an ItemStack ONCE per Item (cached), calls the game's
    // HUD item wrapper and keeps the stack until `itemCacheClear()`. `scale` is
    // passed straight to the renderer (1.0 = the renderer's natural size).
    // Blocks become isometric and flat items stay flat inside the game's own
    // renderer, so the caller never branches on the item type.
    void item(float x, float y, void* item, std::uint16_t aux = 0,
              float scale = 1.0f);

    // Destroys the cached ItemStacks. `destroyGameObjects` must be true only
    // while the Item objects are still alive (a normal close); on a world change
    // or eject the cache is dropped WITHOUT calling game code.
    void itemCacheClear(bool destroyGameObjects);

    // Measured with the game's font (not a guessed table). Returns VIRTUAL
    // units. Results are CACHED by (text, size): a game measure call
    // measured ~1 ms on this build, and the UIs measure the same module
    // names / badges / descriptions every frame -- that was the main
    // cost of opening the settings window. The cache only stores real
    // game measurements (never the pre-font estimate) and is bounded.
    [[nodiscard]] float measureText(std::string_view text, float size = 10.0f);
    [[nodiscard]] float lineHeight(float size = 10.0f);

    // --------------------------------------------------------- UI metrics
    // The GUI-scaled screen size, exactly as the game's UI sees it (GAME units).
    [[nodiscard]] Size screen();
    // The game's GUI scale factor.
    [[nodiscard]] float guiScale();
    // The virtual design canvas the modules lay out on: `screen() / uiScale()`.
    // 854x480 or larger, so a layout designed for 854x480 always fits.
    [[nodiscard]] Size virtualScreen();
    // The factor between the two spaces: clamp(min(w/854, h/480), 0.45, 1.0).
    // 1.0 on a normally scaled screen (854x480 and above); about 0.57 on the
    // 512x274 UI this client was measured on.
    [[nodiscard]] float uiScale();

    // The backend may update the cached metrics on every flush. Modules only
    // ever read the cached values, never the raw window resolution.
    void setMetrics(float width, float height, float scale);

    // Refreshes the cached metrics from the game's GuiData without drawing.
    // Called at the start of the scene render so the very first frame already
    // has the right size.
    void refreshMetrics();

} // namespace mc::draw
