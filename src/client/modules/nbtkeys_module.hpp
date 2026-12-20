#pragma once
//
// Moonlit Client - NbtKeys UI (independent window, like Items / Entities)
// ------------------------------------------------------------------------
// Shows, for the item currently in the player's hand, the NBT keys that
// are meaningful for that item type together with their current values:
//
//   * a generic key set that applies to (almost) every item,
//   * item-specific keys picked from a dictionary by identifier matching
//     (exact / suffix / substring, so e.g. every *_banner and *_bucket
//     is covered),
//   * any other key that is present in the live tag but not in the
//     dictionary ("その他（現在値あり）").
//
// Every dictionary entry carries its evidence grade, shown as a badge:
//   F = confirmed by this project's findings / live measurement,
//   W = known Bedrock item-NBT specification,
//   ? = inference, still to be verified in game.
// Clicking a row copies an SNBT template for that key to the clipboard.
//
// DATA PATH / THREADING: same contract as ItemList / EntityList --
// render-thread state, the worker only touches the mutex-guarded request
// slot. The held stack is re-fetched on the render thread every frame
// (player::selectedItem) and never kept across frames; only the rendered
// strings are cached. Serialising a live tag (gamenbt::tagToSnbt) costs
// ~65 ms per call on this build, so the current values are re-read only
// when the held item's identity (stack/tag pointer, id, count, aux, tag
// entry count) changes, and at most once per throttle interval.
// Empty hand / outside a world shows a message instead of rows.
//
#include "module.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace mc::modules {

    class NbtKeys : public IModule {
    public:
        NbtKeys();
        ~NbtKeys() override = default;

        void onRenderPost() override;
        void onEnable() override;
        void onDisable() override;
        // Keybind = open/close the window, never toggle the feature gate.
        void onKeybindPressed() override { requestToggle(); }

        static NbtKeys* instance();

        void requestOpen();
        void requestClose();
        void requestToggle();

        [[nodiscard]] bool isOpen() const noexcept { return open_; }

        // Immediate close, render thread only (menu transition / focus
        // loss), mirroring ItemList::closeWindow / EntityList::closeWindow.
        void closeWindow() { closeNow(); }
        bool handleChar(std::uint32_t codepoint);
        bool handleKey(int vk);

        // Evidence grade of a dictionary entry (see header comment).
        enum class Source { Findings, Wiki, Guess, Present };

        struct Row {
            bool        header{false};  // section title, not clickable
            std::string key;            // "photo_uuid" (or section title)
            std::string type;           // "Long", "List<Compound>", ...
            std::string note;           // short Japanese explanation
            std::string snbt;           // clipboard template, "" = no copy
            std::string value;          // current value, "" when unset
            bool        hasValue{false};
            Source      source{Source::Wiki};
        };

    private:
        struct Request {
            enum class Kind { None, Open, Close, Toggle } kind{Kind::None};
        };

        void applyRequest();
        void openNow();
        void closeNow();
        // Re-reads the held item (render thread) and rebuilds rows_ when
        // its identity changed; throttled, see header comment.
        void refreshHeld();
        void rebuildRows(const std::string& id, int aux,
                         const std::vector<std::pair<std::string, std::string>>& current);
        void drawPanel();
        void copyRow(const Row& row);

        [[nodiscard]] int visibleRows() const;
        [[nodiscard]] int maxScroll() const;
        [[nodiscard]] int indexAt(float mx, float my) const;

        // ---- state (render thread only)
        std::vector<Row> rows_;
        std::string      heldId_;       // "" = empty hand / no world
        std::string      status_;       // shown instead of rows when set
        std::string      flash_;
        std::uint64_t    flashUntil_{};
        int              heldCount_{0};
        int              heldAux_{0};
        bool             open_{false};
        bool             draggingScrollbar_{false};
        int              scroll_{0};

        // Identity of the stack the cached rows were built from. Pointers
        // are compared for CHANGE DETECTION ONLY and never dereferenced
        // after the frame they were read in.
        const void*      cachedItem_{};
        const void*      cachedTag_{};
        std::size_t      cachedEntries_{0};
        std::uint64_t    lastRefreshMs_{0};
        std::uint64_t    lastIdCheckMs_{0};
        bool             cacheValid_{false};

        std::mutex requestMutex_;
        Request    pending_{};
    };

} // namespace mc::modules
