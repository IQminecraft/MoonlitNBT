#pragma once
//
// Moonlit Client - BlockNbtKeys UI (block version of NbtKeys)
// ------------------------------------------------------------------------
// Shows the block the player was looking at when the window opened
// (coordinates / face / HitResult type, read safely from
// Actor+actorLevel Level -> Level+0x1e8 HitResult pair, findings
// block-raycast 1.26.71.01), its block id (BlockLegacy-embedded
// HashedString, FNV-1 64 verified), the block entity at that position
// (BlockSource slot3) and -- except on Education, whose save slot is
// unconfirmed -- its current values via BlockActor::save (slot2,
// mode=0), together with a dictionary of block-entity NBT keys
// narrowed by block id / BE type when known. Clicking a row copies
// an SNBT template (current-value rows copy {key:value}).
//
// The Dimension/BlockSource/BE calls run only on open and on R, on
// the render thread, each vtable slot validated to live in the main
// module first (same gate as the commands.cpp spawn path). Evidence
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
        std::vector<Row> currentRows_;  // BE current values / notes
        std::string      blockId_;      // "" = id lookup failed
        int              beTypeId_{-1};  // BE+0x14, -1 = none/unknown
        bool             hasBe_{false};
        bool             beKnown_{false};  // BE lookup itself succeeded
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
