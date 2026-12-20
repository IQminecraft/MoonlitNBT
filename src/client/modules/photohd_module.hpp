#pragma once
//
// Moonlit Client - PhotoHD module (World)
// ----------------------------------------
// The photo item texture is registered at a fixed 128x128, so a large
// photo is downscaled into a 128x128 atlas slot and looks blurry when
// held up close. The size is loaded as immediates at two registration
// sites (draw path + generation path):
//
//   mov r8d, 128 / mov r9d, 128 / call <texture register>
//
// and the generation path also builds a (128,128) pair with
// `movabs rax, 0x8000000080`. The register function stores r8 as the
// first field of the texture description and r9 as the second
// (width, then height -- the usual order, and the movabs pair stores
// the low dword first, matching r8), so width and height can be
// patched independently. PhotoHD rewrites only those imm32 fields
// (same instruction length) to the selected width/height
// (128/256/512/1024/2048 each).
//
// The display mesh stays a 128-unit square with full UVs, so a
// non-square texture does NOT change the on-screen shape or fix the
// aspect ratio -- the photo is still stretched to a square. Separate
// width/height only changes how the texel budget is distributed
// (e.g. 1024x512 for a wide photo).
//
// Every patch is verified first: the full instruction shape must match
// and both calls must really target the profile's register function;
// on any mismatch (or a build with no pinned sites) nothing is patched
// and the module stays inert. Default OFF with 128x128, so enabling
// it alone changes nothing until a size is picked. Turning it OFF
// (or picking 128x128, or ejecting) restores the original 128x128.
//
// The patch only affects textures registered AFTER it is applied.
// Photo textures are cached by name for the process lifetime
// (TextureGroup name map + the photo object's retained handle) and
// registration happens only on a cache miss, so an already-displayed
// photo keeps its old resolution until a full game restart, and the
// size must be set (PhotoHD ON + Width/Height) before that photo is
// first displayed after the restart. World re-entry does NOT clear
// the cache and does not re-register. The ON state and size ARE
// persisted (MoonlitConfig.txt) and restored at inject, before
// any world is entered, so the patch precedes the first photo.
//
#include "module.hpp"

namespace mc::modules {

    class PhotoHD : public IModule {
    public:
        PhotoHD();
        ~PhotoHD() override;

        void onEnable() override;
        void onDisable() override;
        void onTick() override;

    private:
        // Indices into {128, 256, 512, 1024, 2048}; 0 = vanilla 128.
        int widthIndex_{0};
        int heightIndex_{0};
        // Size currently written into the game code (128x128 = vanilla
        // or nothing patched). Tracked so onTick only patches on change
        // and the destructor can restore vanilla on eject.
        int appliedWidth_{128};
        int appliedHeight_{128};
        // Last size whose patch failed verification; onTick does not
        // retry it every frame on an unsupported/mismatched build.
        // 0x0 = no failure recorded.
        int failedWidth_{0};
        int failedHeight_{0};
    };

} // namespace mc::modules
