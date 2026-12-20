#pragma once
//
// Moonlit Client - Items UI (an independent window, NOT a ClickGui panel)
// ----------------------------------------------------------------------
// The item browser used to be a panel drawn while the ClickGui was open, and
// "open" was the ClickGui's own `enabled` flag. It is now a window of its own:
//
//   * `enabled` = the FEATURE is on (set once by bootstrap),
//   * `open_`   = the window is on screen.
//
// Opening paths (all of them end in `requestOpen`/`requestToggle`, which only
// queue a request; the RENDER thread applies it):
//   * `.items [filter]` / `.item [filter]` / `.itemlist [filter]`   (toggles)
//   * the "ItemList" row inside the ClickGui                        (opens)
// Closing paths: Esc (focus first, then the window), `.items` again, the
// title bar's close button.
//
// The ClickGui and this window are never open at the same time: opening either
// one closes the other (see ClickGui::onEnable and openNow()).
//
// THREADING: the command layer runs on the worker thread while drawing happens
// on the game thread. Every field below is render-thread state; the worker only
// writes the mutex-guarded `pending_` request, so there are no unlocked
// cross-thread writes.
//
// LAYOUT: design units on an 854x480 canvas (see draw::uiScale). The grid is
// 22x22 cells (the inventory's 18 px slot plus padding); the number of columns
// comes from the panel width, the number of rows from the panel height.
// Scrolling is ROW-based (wheel = 3 rows, arrows = 1, PageUp/Down = 1 screen).
//
// ICONS: drawn by the GAME's own item renderer (`drawItemWrapper`, resolved by
// signature), so blocks are isometric and flat items stay flat without the
// caller branching on the type. When the signature is dead (or `itemicon=0`)
// the cell stays empty and the name tooltip + click-to-give still work. No
// external PNG, no placeholder image, no drawImage/getIcon fallback.
//
// GIVE: clicking a cell selects it and enqueues `commands::enqueue(".give <id>
// 1")`. The give implementation is NEVER called inline from this render
// callback: doing that froze the game once already.
//
// Known limits of give, shown in the footer:
//   * it writes into an EMPTY inventory slot; only a full inventory falls back
//     to the held stack,
//   * Damage/aux is the variant value when the entry carries one, else 0.
//
#include "module.hpp"

#include "../draw/draw.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace mc::modules {

    class ItemList : public IModule {
    public:
        ItemList();
        ~ItemList() override = default;

        void onRenderPost() override;
        void onEnable() override;
        void onDisable() override;
        // Keybind = open/close the window, never toggle the feature gate.
        void onKeybindPressed() override { requestToggle({}); }

        static ItemList* instance();

        // ------------------------------------------------- opening (worker)
        // Safe from ANY thread: only `pending_` is touched. `onRenderPost`
        // applies the request on the render thread in the same frame.
        void requestOpen(std::string filter);
        void requestClose();
        void requestToggle(std::string filter);

        // Render-thread state. The render bridge polls this to decide whether
        // the cursor must be released and the mouse hook installed.
        [[nodiscard]] bool isOpen() const noexcept { return open_; }
        [[nodiscard]] bool searchFocused() const noexcept {
            return open_ && searchFocused_;
        }

        // Immediate close, render thread only. Used when the player lands
        // back on the main menu with the window still open (kick / disconnect):
        // the queued requestClose() would not be applied until the next world
        // frame, and this window must not exist on the menu.
        void closeWindow() { closeNow(); }

        // Typed characters for the search box (from the input bridge's character
        // queue). Returns true when consumed.
        bool handleChar(std::uint32_t codepoint);
        // Keys for scrolling / editing / closing. Called by the render bridge
        // before the module keybinds are dispatched. Returns true when consumed.
        bool handleKey(int vk);

        [[nodiscard]] const std::string& selectedName() const noexcept { return selected_; }
        [[nodiscard]] std::size_t itemCount() const noexcept { return all_.size(); }
        [[nodiscard]] const std::string& filter() const noexcept { return filter_; }

    private:
        // One row of the browser. Everything here is PLAIN DATA: the creative
        // list is rebuilt by a packet and nothing inside it may be kept.
        //
        //   id       "minecraft:enchanted_book"
        //   label    what the grid shows and searches (variant-suffixed)
        //   tagSnbt  "{ench:[{id:9s,lvl:5s}]}" or empty
        //   item     the game's Item* (icon rendering), may be null
        struct Entry {
            std::string   id;
            std::string   label;
            // The tag itself is NOT stored: the extractor only records that one
            // exists (plus the enchantment for the label), and the full SNBT is
            // serialized on demand in `giveSelected` (see creative::tagSnbtAt).
            bool          hasTag{};
            int           enchId{};
            int           enchLvl{};
            std::size_t   index{};   // position in the creative list (for the tag)
            void*         item{};
            std::uint16_t aux{0};
            int           groupIdx{-1};
        };

        struct Request {
            enum class Kind { None, Open, Close, Toggle } kind{Kind::None};
            std::string filter;
        };

        // ---- render thread
        void applyRequest();
        void openNow(std::string filter);
        void closeNow();
        void refresh();
        // Builds `all_` from the creative list; false when it is not usable.
        bool refreshFromCreative(void* registry);
        void applyFilter();
        void drawPanel();
        void drawGrid();
        void drawIcons();
        void drawTooltip(const Entry& entry);
        void giveSelected();
        void syncScrollToSelection();
        void logIconTuning() const;
        void toggleVariants();

        [[nodiscard]] int         columns() const;
        [[nodiscard]] int         visibleRows() const;
        [[nodiscard]] int         totalRows() const;
        [[nodiscard]] int         maxScroll() const;
        // Index into `filtered_` under (mx, my), or -1. Virtual units.
        [[nodiscard]] int         indexAt(float mx, float my) const;
        // The entry behind the current selection, or null.
        [[nodiscard]] const Entry* selectedEntry() const;

        // ---- live tuning (ClickGui -> World -> ItemList -> expand)
        //
        // The game's HUD item renderer draws at its own natural size, which is
        // larger than a 22-unit cell and not anchored where the cell starts, so
        // both are adjustable WITHOUT a rebuild or a re-injection: the ClickGui
        // steps these floats and the grid redraws immediately.
        float iconScale_{1.0f};
        float iconOffsetX_{0.0f};
        float iconOffsetY_{0.0f};

        // ---- source toggle -------------------------------------------------
        // true  = the creative list (every variant: wood kinds, potions, books)
        // false = the plain ItemRegistry list (one row per item, 2109 entries)
        // Toggled by the checkbox in the panel.
        bool showVariants_{true};

        // ---- state (render thread only)
        std::vector<Entry>       all_;
        std::vector<std::size_t> filtered_;
        std::string              filter_;
        std::string              selected_;       // the selected entry's LABEL
        // Give feedback: what was handed to the inventory, shown in the footer for
        // a moment (clicking used to give no visible confirmation at all).
        std::string              giveFlash_;
        std::uint64_t            giveFlashUntil_{};
        bool                     loaded_{false};
        bool                     open_{false};
        bool                     searchFocused_{false};
        bool                     draggingScrollbar_{false};
        bool                     sourceIsCreative_{false};
        bool                     variantsFallback_{false};
        int                      scroll_{0};          // first visible ROW
        int                      selectedIndex_{-1};   // index into filtered_
        int                      selectedAll_{-1};     // index into all_
        float                    reloadTimer_{0.0f};
        bool                     stoneMissingLogged_{false};
        // The registry object the cache was built from; a different pointer means
        // the world changed and the cache must be rebuilt.
        void*                    cachedRegistry_{};
        // Identity of the creative list the cache was built from (packet rebuild
        // detection). All three must match for the cache to stay valid.
        void*                    variantsOwner_{};
        void*                    variantsBegin_{};
        void*                    variantsEnd_{};

        // ---- cross-thread request slot
        std::mutex  requestMutex_;
        Request     pending_{};
    };

} // namespace mc::modules
