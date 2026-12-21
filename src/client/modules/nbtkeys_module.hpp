#pragma once
//
// Moonlit Client - NbtKeys UI (independent window, like Items / Entities)
// ------------------------------------------------------------------------
// Shows ONLY the current NBT of the item in the player's hand (no
// dictionary / template rows). Compound/List values expand
// recursively via the ">" toggle at the row's left; clicking
// elsewhere on a row copies its SNBT ({key:value}, or the bare value
// for list elements). An item without a tag shows that fact only.
//
// DATA PATH / THREADING: same contract as ItemList / EntityList --
// render-thread state, the worker only touches the mutex-guarded
// request slot. The held stack is re-fetched on the render thread
// every frame (player::selectedItem) and never kept across frames;
// only our own copy of its tag tree is cached. Reading the live tag
// is expensive, so it is re-read only when the held item's identity
// (stack/tag pointer, id, count, aux, tag entry count) changes, and
// at most once per throttle interval. Expanded paths survive a
// re-read of the same item; scroll is kept (clamped) across
// expand/collapse. Empty hand / outside a world shows a message.
//
#include "module.hpp"
#include "nbt_tree.hpp"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_set>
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

        using Row = nbttree::Row;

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
        void rebuildRows();
        void handleRowClick(int idx, float mx);
        void drawPanel();
        void startEdit(const Row& row, bool add);
        // Enchant editor mode (same window, ENCHANT button).
        void enterEnchantMode();
        void drawEnchantPanel(const draw::Rect& list, float mx, float my);
        bool enchantClick(float mx, float my);
        [[nodiscard]] std::string conflictWarning() const;
        void commitEdit();
        bool applyTree(std::string* err);

        [[nodiscard]] int visibleRows() const;
        [[nodiscard]] int maxScroll() const;
        [[nodiscard]] int indexAt(float mx, float my) const;

        // ---- state (render thread only)
        std::vector<Row> rows_;
        nbt::TagPtr      tree_;  // held item's current NBT (our copy)
        std::string      note_;  // shown instead of the tree when set
        std::unordered_set<std::string> expanded_;
        std::string      heldId_;       // "" = empty hand / no world
        std::string      status_;       // shown instead of rows when set
        std::string      flash_;
        std::uint64_t    flashUntil_{};
        int              heldCount_{0};
        int              heldAux_{0};
        bool             open_{false};
        // In-place value edit / add-tag (Toolbox style).
        bool             editing_{false};
        bool             editAdd_{false};
        bool             editFresh_{false};
        std::string      editPath_;
        std::string      editType_;
        std::string      editText_;
        bool             enchantMode_{false};
        int              enchantLevels_[42]{};  // by enchant id, 0 = none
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

