#pragma once
//
// Moonlit Client - the one link from the command layer to the UI layer
// --------------------------------------------------------------------
// `commands.cpp` must be able to open the item list, but it must not depend on
// the module/UI layer: that layer drags in the render bridge, the game input
// source and every module, which would force every test that links the command
// layer to link the whole client.
//
// So the dependency is INVERTED: the module bootstrap installs a callback here,
// and the command layer only calls it. When nothing is installed (tests, or a
// build where the UI failed to start) the call reports failure instead of
// crashing, and the caller prints a normal error.
//
#include <string>

namespace mc::uilink {

    using OpenItemListFn = void (*)(const std::string& filter);

    // Installed once by `modules::initialize()`.
    void setItemListOpener(OpenItemListFn fn);

    // Toggles the Items window with `filter` in the search box: opens it (and
    // closes the ClickGui) when it is closed, closes it when it is open.
    // Returns false when no UI is installed.
    bool openItemList(const std::string& filter);

} // namespace mc::uilink
