#pragma once
//
// Moonlit Client - Liquid GUI host integration
// --------------------------------------------
// Connects the generated Liquid parts (liquid_glue & friends, Present
// hook + D3D11 blur/SDF/DWrite) to the module system.
//
// Liquid is the ONLY UI (2026-12-30, user decision: old UI retired).
// The old settings panel / classic ClickGui code stays in the tree
// but is never called: there is no Insert UI style choice any more
// and no fallback when Liquid fails to draw (Esc / Insert still
// close the window so a broken Liquid path cannot trap the player).
// The same panel serves the in-world ClickGui (Insert) and the
// main-menu settings window, including search, the close button,
// and the per-module detail view with setting-value editing
// (Bool / Int / Float sliders / Enum / Action / Keybind capture).
// FlatLayers' custom editor and the other mc::draw windows (Items,
// Entities, NBT keys, HUD editor, menu button, Education Play) are
// recorded through the draw queue and replayed by the Liquid
// overlay (blur + SDF + DWrite); only item icons stay on the game
// renderer, under the overlay glass.
//
// Threading: the Present callback runs on the game's present thread
// and only touches mirror values in the item table. Module state is
// applied on the game thread in frame() / menuSettingsFrame();
// Action/setting/close clicks are queued through atomics and
// consumed there too. Nothing in the Present path calls into the
// module system.
//
namespace mc::modules {
    class IModule;
}

namespace mc::liquidhost {

    // Startup hook (client::initialize, after modules + config load).
    // Installs the Present hook and the draw-queue overlay sink.
    // Safe to call once.
    void initialize();

    // One world frame, game thread, after ModuleMgr::renderPost().
    void frame();

    // Pause frame: hide the Liquid panel/HUD over the ESC screen.
    void menuFrame();

    // One main-menu frame, game thread. `showPanel` is the settings
    // window being open. Returns true when Liquid owns the settings
    // panel (the bridge must not draw the old panel); false only
    // when the window is closed.
    bool menuSettingsFrame(bool showPanel);

    // True when the glue is installed and drawing.
    [[nodiscard]] bool active();

    // Key handling while the Liquid panel is open (search typing,
    // keybind capture, FlatLayers text edit, Esc detail->list,
    // Esc/Insert close). `menuContext` selects the settings window
    // instead of the ClickGui for the close action. Returns true
    // when consumed. Called by ClickGui::handleKey /
    // SettingsWindow::handleKey.
    bool handleKey(int vk, bool menuContext);

    // Typed character for the Liquid search box. Returns true when
    // consumed (search focused).
    bool handleChar(unsigned int codepoint);

    // True while typed text / keybind capture owns the keyboard
    // (module keybinds must stay silent).
    [[nodiscard]] bool textInputActive();

    // Menu-mode close request (close button clicked on the menu
    // panel). Consumed on read; game thread only. The bridge closes
    // the settings window when this fires.
    [[nodiscard]] bool takeMenuCloseRequest();

    // Eject / shutdown: removes the Present hook (waiting for
    // in-flight Present calls) before modules are destroyed.
    // Idempotent.
    void shutdown();

} // namespace mc::liquidhost
