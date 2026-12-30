//
// Moonlit Client - module registration
//
#include "bootstrap.hpp"

#include "../../core/log.hpp"
#include "../game_profile.hpp"
#include "../uilink.hpp"
#include "action_module.hpp"
#include "clickgui.hpp"
#include "codebuilder_module.hpp"
#include "config.hpp"
#include "entitylist_module.hpp"
#include "hud.hpp"
#include "hud_editor.hpp"
#include "itemlist_module.hpp"
#include "itemlock_module.hpp"
#include "blocknbtkeys_module.hpp"
#include "entitynbtkeys_module.hpp"
#include "nbtkeys_module.hpp"
#include "module.hpp"
#include "photo_module.hpp"
#include "fallingtimekeep_module.hpp"
#include "limitbreak_module.hpp"
#include "flatlayers_module.hpp"
#include "tickfreeze_module.hpp"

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
        mgr.add<HudEditor>();  // Visual: drag HUD elements (starts closed)
        auto* items = mgr.add<ItemList>();
        auto* entities = mgr.add<EntityList>();
        auto* nbtkeys = mgr.add<NbtKeys>();  // Visual: held-item NBT keys
        auto* blocknbtkeys = mgr.add<BlockNbtKeys>();  // Visual: block BE keys
        auto* entitynbtkeys = mgr.add<EntityNbtKeys>();  // Visual: entity NBT

        // ---- the EXISTING Moonlit operations, as ClickGui rows.
        //      Each row enqueues its command for the worker thread and turns
        //      itself off again (a button, not a state).
        //
        // The four NBT rows ("Save NBT" / "Load NBT" / "Apply SNBT" / "Dump SNBT")
        // were REMOVED on request: those actions stay available as `.nbt`
        // commands, they are just not ClickGui rows any more.
        // World: suppress the PhotoTransfer request (default OFF).
        mgr.add<NoPhotoTransfer>();
        // World: custom flat-world layers (default OFF; editor in the
        // settings-window expansion, 1.26.71.01 only).
        mgr.add<FlatLayers>();
        // World: tick freeze / single-step (default OFF; Preview full,
        // Education partial, inert + auto-OFF elsewhere).
        mgr.add<TickFreeze>();
        // World: falling_block Time timeout off (default OFF;
        // 1.26.70.03 / 1.26.71.01 only, auto-OFF elsewhere).
        // Falling/landing/placement stay vanilla.
        mgr.add<FallingTimeKeep>();
        // World: lift the +/-30,000,000 command-position clamp
        // (all position commands, not just /tp) and the
        // /effect amplifier cap 255 -> 65535. Default OFF;
        // 1.26.71.01 only, auto-OFF elsewhere.
        mgr.add<TpNoLimit>();
        mgr.add<EffectNoLimit>();
        // World: ignore minecraft:item_lock (drop + inventory/container
        // move). Hooks the two generic CompoundTag key-lookup primitives
        // so every check (client + integrated server) sees the lock key
        // as absent; putByte / save are untouched. Default OFF;
        // 1.26.71.01 / Preview 1.27.0.22 / Education 1.26.34.0,
        // auto-OFF on builds where the two functions are unpinned.
        mgr.add<ItemLockBypass>();
        // World: pass the Education/Code Builder gates in a normal
        // world (/agent, /codebuilder). Default OFF. On Education
        // itself Code Builder is built in, so the module row is not
        // registered at all (2026-12-20).
        if (!game::isEducationVersion())
            mgr.add<CodeBuilder>();
        else
            log::info("modules: EducationのためCodeBuilder項目は"
                      "表示しません");

        mgr.add<ActionModule>("Eject", Category::Misc,
                              "クライアントをアンロードします (旧 F10)。", ".eject");

        // ClickGui starts CLOSED (Insert opens it). The HUD is on from the start,
        // and so are the list windows' internal feature gates -- but the
        // windows themselves start closed (`open_`). Those three are
        // press-to-open buttons: `enabled` is not a user-facing ON/OFF
        // state and is not saved to / restored from MoonlitConfig.txt, so
        // this setEnabled(true) is the one place the gate is turned on.
        hud->setEnabled(true);
        items->setEnabled(true);
        entities->setEnabled(true);
        nbtkeys->setEnabled(true);
        blocknbtkeys->setEnabled(true);
        entitynbtkeys->setEnabled(true);
        (void)gui;

        // Restore the saved module states/settings (MoonlitConfig.txt
        // next to the DLL). Runs before any world is entered, so e.g.
        // FlatLayers is already armed when a world is created.
        config::load();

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
