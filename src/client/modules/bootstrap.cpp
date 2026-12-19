//
// Moonlit Client - module registration
//
#include "bootstrap.hpp"

#include "../../core/log.hpp"
#include "../uilink.hpp"
#include "action_module.hpp"
#include "clickgui.hpp"
#include "entitylist_module.hpp"
#include "hud.hpp"
#include "itemlist_module.hpp"
#include "module.hpp"
#include "photo_module.hpp"

namespace mc::modules {
    namespace {
        bool g_initialized = false;

        // The command layer (.items / .item / .itemlist) reaches the Items window
        // through this one callback, so it does not link against the module/UI
        // layer. The call only QUEUES a toggle: the render thread applies it.
        void openItemListFromCommand(const std::string& filter) {
            if (auto* list = ItemList::instance()) list->requestToggle(filter);
        }
    } // namespace

    bool initialize() {
        if (g_initialized) return true;

        auto& mgr = ModuleMgr::get();
        mgr.clear();

        // ---- the UI itself
        auto* gui = mgr.add<ClickGui>();
        auto* hud = mgr.add<HudModule>();
        auto* items = mgr.add<ItemList>();
        auto* entities = mgr.add<EntityList>();

        // ---- the EXISTING Moonlit operations, as ClickGui rows.
        //      Each row enqueues its command for the worker thread and turns
        //      itself off again (a button, not a state).
        //
        // The four NBT rows ("Save NBT" / "Load NBT" / "Apply SNBT" / "Dump SNBT")
        // were REMOVED on request: those actions stay available as `.nbt`
        // commands, they are just not ClickGui rows any more.
        // World: suppress the PhotoTransfer request (default OFF).
        mgr.add<NoPhotoTransfer>();

        mgr.add<ActionModule>("Eject", Category::Misc,
                              "クライアントをアンロードします (旧 F10)。", ".eject");

        // ClickGui starts CLOSED (Insert opens it). The HUD is on from the start,
        // and so is the Items window's FEATURE -- but the window itself starts
        // closed (`ItemList::open_`), because `enabled` now means "the feature is
        // available", not "the window is on screen".
        hud->setEnabled(true);
        items->setEnabled(true);
        entities->setEnabled(true);
        (void)gui;

        uilink::setItemListOpener(&openItemListFromCommand);

        g_initialized = true;
        log::info("modules: {} 件を登録しました", mgr.size());
        log::info("modules:\n{}", mgr.report());
        return true;
    }

    void shutdown() {
        if (!g_initialized) return;
        uilink::setItemListOpener(nullptr);
        ModuleMgr::get().clear();
        g_initialized = false;
        log::info("modules: 全モジュールを破棄しました");
    }

    std::string report() { return ModuleMgr::get().report(); }

} // namespace mc::modules
