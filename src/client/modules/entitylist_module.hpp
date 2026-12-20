#pragma once
//
// Moonlit Client - Entities UI (independent window, like the Items window)
// ------------------------------------------------------------------------
// Lists EVERY entity TYPE in the Level's definition map -- including types
// that cannot spawn (no factory function). Spawnable rows are white,
// non-spawnable rows are dimmed and marked, aliases are accent-coloured.
// Clicking a spawnable row queues a DIRECT call of the game's /summon
// spawn entry point (commands::enqueueSummon, worker thread) next to the
// player -- no chat line, so no ChatScreen capture is needed. Aliases
// whose target has a factory function count as spawnable (the spawn core
// re-looks-up the target); a node with no factory function at all cannot
// spawn through any route and clicking it only reports that.
//
// DATA (findings-entity-types.md, measured on 1.26.71.01):
//   LocalPlayer/ServerPlayer + 0x200   Level*
//   Level + 0x5b8                      entity factory / definition group
//   factory + 0x40                     unordered_map sentinel (_Myhead)
//   factory + 0x48                     element count (unverified, sanity only)
//   node + 0x00                        _Next
//   node + 0x10                        identifier (MSVC std::string)
//   node + 0x170                       alias target string (when alias flag set)
//   node + 0x1a8                       factory function ptr (null = not summonable)
//   node + 0x1b8                       numeric id (legacy ActorType, unverified)
//   node + 0x1c0                       alias flag byte
//
// The offsets are pinned only for 1.26.71.01, so enumeration VALIDATES the
// result (identifier shape, plausible count) and refuses to show a list that
// does not look like entity identifiers. Everything is read through
// mem::safeRead; no game code is called to build the list.
//
// ICONS: there is no known entity-model renderer route usable from a UI
// panel (the item icon wrapper only renders ItemStacks), so rows show the
// spawn-egg item icon (aux = numeric id) when the egg item resolves, and
// the identifier text is the primary display.
//
// THREADING: same contract as ItemList -- render-thread state, worker only
// touches the mutex-guarded request slot.
//
#include "module.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace mc::modules {

    class EntityList : public IModule {
    public:
        EntityList();
        ~EntityList() override = default;

        void onRenderPost() override;
        void onEnable() override;
        void onDisable() override;
        // Keybind = open/close the window, never toggle the feature gate.
        void onKeybindPressed() override { requestToggle({}); }

        static EntityList* instance();

        void requestOpen(std::string filter);
        void requestClose();
        void requestToggle(std::string filter);

        [[nodiscard]] bool isOpen() const noexcept { return open_; }
        [[nodiscard]] bool searchFocused() const noexcept {
            return open_ && searchFocused_;
        }

        // Immediate close, render thread only. Used when the player lands
        // back on the main menu with the window still open (kick / disconnect):
        // the queued requestClose() would not be applied until the next world
        // frame, and this window must not exist on the menu.
        void closeWindow() { closeNow(); }
        bool handleChar(std::uint32_t codepoint);
        bool handleKey(int vk);

    private:
        struct Entry {
            std::string id;            // "minecraft:pig"
            std::string aliasTarget;   // when alias, the real identifier
            bool        summonable{};  // factory fn present (or via alias)
            bool        alias{};
            std::int32_t numericId{};
        };

        struct Request {
            enum class Kind { None, Open, Close, Toggle } kind{Kind::None};
            std::string filter;
        };

        void applyRequest();
        void openNow(std::string filter);
        void closeNow();
        void refresh();
        bool enumerate(void* factory);
        void applyFilter();
        void drawPanel();
        void summonSelected();

        [[nodiscard]] int visibleRows() const;
        [[nodiscard]] int maxScroll() const;
        [[nodiscard]] int indexAt(float mx, float my) const;
        [[nodiscard]] const Entry* selectedEntry() const;

        // ---- state (render thread only)
        std::vector<Entry>       all_;
        std::vector<std::size_t> filtered_;
        std::string              filter_;
        std::string              selected_;
        std::string              flash_;
        std::uint64_t            flashUntil_{};
        bool                     loaded_{false};
        bool                     open_{false};
        bool                     searchFocused_{false};
        bool                     draggingScrollbar_{false};
        int                      scroll_{0};
        int                      selectedIndex_{-1};
        int                      selectedAll_{-1};
        float                    reloadTimer_{0.0f};
        void*                    cachedFactory_{};
        void*                    spawnEggItem_{};
        bool                     spawnEggLookedUp_{false};

        std::mutex  requestMutex_;
        Request     pending_{};
    };

} // namespace mc::modules
