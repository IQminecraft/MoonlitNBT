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
        int save   = 0x75;   // F6 - remember the NBT of the item seen most recently
        int load   = 0x76;   // F7 - apply the remembered NBT to the held item
        int toggle = 0x77;   // F8 - toggle automatic remembering
        int dump   = 0x78;   // F9 - write the remembered SNBT to the output file
        // F10 ejects (unloads) the client, so a rebuilt DLL can be injected
        // without restarting the game. A DLL cannot be re-injected: LoadLibraryW
        // on a loaded module does not re-run DllMain, so iterating on a build
        // otherwise costs a full game restart every time.
        int eject  = 0x79;   // F10
        // F5 applies the CLIPBOARD's SNBT to the held item (the Horion `.nbt`
        // file format). This is the path that can change the item id, because it
        // goes through `ItemStack::fromTag`.
        int loadSnbt = 0x74; // F5
        // NOTE: there is no F4 item-list key. The item browser is opened with
        // `.items [filter]` or the ClickGui's ItemList row, and closed with Esc,
        // `.items` again or its close button. Insert is the ClickGui's own
        // keybind (see the ClickGui module), not a hotkey here.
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
