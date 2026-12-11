#pragma once
//
// Moonlit NBT Client - clipboard text (save output)
//
// Horion's `.nbt save` copies the item's SNBT to the CLIPBOARD, so that the text
// can be pasted anywhere (and fed back to `.nbt load`). This client keeps the
// same contract: after a successful save the SNBT is on the clipboard. The file
// written by `diagout` remains as a fallback for environments where another
// process owns the clipboard at that moment.
//
// Win32 only -- no game code is touched here, so this cannot destabilise the
// game.
//
#include <string>

namespace mc::clipboard {

    // Replaces the clipboard with `utf8` as CF_UNICODETEXT.
    //
    // Returns false when the clipboard is locked by another process (a normal,
    // transient condition) or the allocation fails. Never throws.
    bool setText(const std::string& utf8);

    // Current clipboard text as UTF-8, or "" when empty/unavailable.
    std::string getText();

} // namespace mc::clipboard
