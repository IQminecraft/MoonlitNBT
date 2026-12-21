#pragma once
//
// Moonlit Client - EntityNbtKeys UI (entity version of NbtKeys)
// ------------------------------------------------------------------------
// Shows the current NBT values of the entity the player was looking
// at when the window opened (HitResult type=1, matched against the
// authoritative registry by hit position), or of the nearest entity
// when not looking at one. Enumeration walks the ActorOwnerComponent
// storage (hash 0x85b93800) of the authoritative (integrated-server)
// registry, falling back to the client registry when no server
// player exists (remote multiplayer: display only). Values come
// from the Actor save common function; edits write back through
// the Actor load common function on 1.26.71.01 only (the default
// DataLoadHelper vtable is pinned there only), other builds are
// display-only and say so. The player themself is never a target:
// writing player NBT through Actor load is untested and could
// corrupt inventory/abilities, so self is excluded explicitly.
//
// Press R inside the window to re-select / re-read.
//
#include "module.hpp"
#include "nbt_tree.hpp"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace mc::modules {

    class EntityNbtKeys : public IModule {
    public:
        EntityNbtKeys();
        ~EntityNbtKeys() override = default;

        void onRenderPost() override;
        void onEnable() override;
        void onDisable() override;
        void onKeybindPressed() override { requestToggle(); }

        static EntityNbtKeys* instance();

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
        // Selects the target entity and rebuilds header + rows.
        // Render thread only; called on open and on R.
        void refreshTarget();
        void rebuildRows(bool hasTarget);
        void handleRowClick(int idx, float mx);
        void drawPanel();
        void startEdit(const Row& row, bool add);
        void commitEdit();
        bool applyTree(std::string* err);
        [[nodiscard]] bool writable() const;

        [[nodiscard]] int visibleRows() const;
        [[nodiscard]] int maxScroll() const;
        [[nodiscard]] int indexAt(float mx, float my) const;

        std::vector<Row> rows_;
        nbt::TagPtr      tree_;  // entity current values (save result)
        std::unordered_set<std::string> expanded_;
        bool             hasTarget_{false};
        bool             authoritative_{false};  // server-side entity
        void*            target_{nullptr};       // snapshot Actor*
        void*            targetPools_{nullptr};  // its registry pools
        std::uint32_t    targetId_{0xffffffffu};
        std::string      head_;
        std::string      status_;
        std::string      flash_;
        std::uint64_t    flashUntil_{};
        bool             open_{false};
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
