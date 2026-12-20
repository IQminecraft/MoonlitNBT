#pragma once
//
// Moonlit Client - BlockNbtKeys UI (block version of NbtKeys)
// ------------------------------------------------------------------------
// Shows the block the player was looking at when the window opened
// (coordinates / face / HitResult type, read safely from
// LocalPlayer+0x200 Level -> Level+0x1e8 HitResult pair, findings
// block-raycast 1.26.71.01) together with a dictionary of block-entity
// NBT keys. Clicking a row copies an SNBT template.
//
// LIMITS (by design, no guessed calls): the coordinate -> block-entity
// slot and the BlockType identifier-string layout are not identified
// yet, so the block id and the BE's current values cannot be shown.
// The dictionary therefore lists representative BE keys grouped by
// block kind instead of narrowing to the targeted block. Evidence
// badges: F = confirmed by this project's findings, W = known Bedrock
// block-entity NBT specification, ? = inference to verify in game.
// Press R inside the window to re-read the current view target.
//
#include "module.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace mc::modules {

    class BlockNbtKeys : public IModule {
    public:
        BlockNbtKeys();
        ~BlockNbtKeys() override = default;

        void onRenderPost() override;
        void onEnable() override;
        void onDisable() override;
        void onKeybindPressed() override { requestToggle(); }

        static BlockNbtKeys* instance();

        void requestOpen();
        void requestClose();
        void requestToggle();

        [[nodiscard]] bool isOpen() const noexcept { return open_; }
        void closeWindow() { closeNow(); }
        bool handleChar(std::uint32_t codepoint);
        bool handleKey(int vk);

        enum class Source { Findings, Wiki, Guess };

        struct Row {
            bool        header{false};
            std::string key;
            std::string type;
            std::string note;
            std::string snbt;  // "" = note row, not clickable
            Source      source{Source::Wiki};
        };

    private:
        struct Request {
            enum class Kind { None, Open, Close, Toggle } kind{Kind::None};
        };

        void applyRequest();
        void openNow();
        void closeNow();
        // Safe-reads the HitResult pair and rebuilds header + rows.
        // Render thread only; called on open and on R.
        void refreshTarget();
        void rebuildRows(bool hasBlock);
        void drawPanel();
        void copyRow(const Row& row);

        [[nodiscard]] int visibleRows() const;
        [[nodiscard]] int maxScroll() const;
        [[nodiscard]] int indexAt(float mx, float my) const;

        std::vector<Row> rows_;
        std::string      head_;    // target summary line
        std::string      status_;  // shown instead of rows when set
        std::string      flash_;
        std::uint64_t    flashUntil_{};
        bool             open_{false};
        bool             draggingScrollbar_{false};
        int              scroll_{0};

        std::mutex requestMutex_;
        Request    pending_{};
    };

} // namespace mc::modules
