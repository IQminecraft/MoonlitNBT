#pragma once
//
// Moonlit NBT Client - hotkey control
//
// Driving the client through a command FILE turned out to be unusable: the user
// had to alt-tab out of the game, edit a text file, and save it, for every
// single action. This module replaces that with keys.
//
// The keys are read with `GetAsyncKeyState`, which only OBSERVES the keyboard.
// Nothing is injected into the game's input path, so the game's own input
// handling is untouched.
//
// Keys only act while the GAME window is in the foreground, so a hotkey cannot
// fire while the user is typing in another application.
//
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace mc::hotkeys {

    struct Config {
        // F10 ejects (unloads) the client, so a rebuilt DLL can be injected
        // without restarting the game. A DLL cannot be re-injected: LoadLibraryW
        // on a loaded module does not re-run DllMain, so iterating on a build
        // otherwise costs a full game restart every time.
        int eject  = 0x79;   // F10
        // NOTE: there are no NBT hotkeys. The old F5 (apply clipboard SNBT) /
        // F6 (save) / F7 (load) / F8 (toggle capture) / F9 (dump SNBT)
        // shortcuts were removed on request; those actions stay available as
        // `.nbt save` / `.nbt load` chat commands. There is also no F4
        // item-list key: the item browser is opened with `.items [filter]` or
        // the ClickGui's ItemList row, and closed with Esc, `.items` again or
        // its close button. Insert is the ClickGui's own keybind (see the
        // ClickGui module), not a hotkey here.
    };

    // Records the current key states and announces the bindings.
    void init();

    // Reads the keyboard and performs any triggered action. Called from the
    // client worker loop. Returns how many actions fired.
    int poll();

    // True while the foreground window belongs to this process.
    [[nodiscard]] bool gameFocused();

    [[nodiscard]] const Config& config();
    void setConfig(const Config& c);

    // Human-readable binding list, for the log and the output file.
    [[nodiscard]] const char* helpText();

    // Applies a `.bind` toggle requested by the poll loop. MUST run on the RENDER
    // thread: the poll lives on the worker and module state is read by the
    // renderer. The table itself is in binds.hpp.
    void applyPendingBinds();

    // Installs the module toggle used by `.bind` (see applyPendingBinds).
    void setToggleSink(std::function<void(const std::string&)> sink);

} // namespace mc::hotkeys
