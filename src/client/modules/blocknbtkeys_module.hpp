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
// unconfirmed -- ONLY its current values via BlockActor::save
// (slot2, mode=0). No dictionary / template rows: Compound/List
// values expand recursively via the ">" toggle at the row's left;
// clicking elsewhere on a row copies its SNBT ({key:value}, or the
// bare value for list elements).
//
// The Dimension/BlockSource/BE calls run only on open and on R, on
// the render thread, each vtable slot validated to live in the main
// module first (same gate as the commands.cpp spawn path).
// Press R inside the window to re-read the current view target.
//
#include "module.hpp"
#include "nbt_tree.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_set>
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

        using Row = nbttree::Row;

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
        void handleRowClick(int idx, float mx);
        void drawPanel();
        void startEdit(const Row& row, bool add);
        void commitEdit();
        bool applyTree(std::string* err);

        [[nodiscard]] int visibleRows() const;
        [[nodiscard]] int maxScroll() const;
        [[nodiscard]] int indexAt(float mx, float my) const;

        std::vector<Row> rows_;
        nbt::TagPtr      tree_;  // BE current values (save result)
        std::string      note_;  // shown instead of the tree when set
        std::unordered_set<std::string> expanded_;
        bool             hasTarget_{false};
        std::string      blockId_;      // "" = id lookup failed
        int              beTypeId_{-1};  // BE+0x14, -1 = none/unknown
        bool             hasBe_{false};
        bool             beKnown_{false};  // BE lookup itself succeeded
        std::int32_t     pos_[3]{};        // snapshot target position
        bool             authoritative_{false};  // server-side BE read
        std::string      head_;    // target summary line
        std::string      status_;  // shown instead of rows when set
        std::string      flash_;
        std::uint64_t    flashUntil_{};
        bool             open_{false};
        // In-place value edit / add-tag (Toolbox style).
        bool             editing_{false};
        bool             editAdd_{false};
        bool             editFresh_{false};
        std::string      editPath_;
        std::string      editType_;
        std::string      editText_;
        bool             draggingScrollbar_{false};
        int              scroll_{0};

        std::mutex requestMutex_;
        Request    pending_{};
    };

} // namespace mc::modules

