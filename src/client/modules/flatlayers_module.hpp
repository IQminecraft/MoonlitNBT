#pragma once
//
// Moonlit Client - FlatLayers module (World)
// -------------------------------------------
// Custom flat-world layers (the Java-Edition style editor Bedrock's UI
// does not expose). The engine itself already supports arbitrary layers:
// they live in level.dat `FlatWorldLayers` JSON and only the create-world
// UI restricts the choice to 9 hard-coded presets (findings
// findings-flat-world-layers.md / findings-flat-world-presets-abi.md,
// analysis site docs 141/142, 1.26.71.01).
//
// Hook: RVA 0x8082930 `void f(Options const* rcx, Json::Value* rdx)`
// (options struct -> JSON), whose only caller is preset application
// 0x20d3e2d. The detour calls the original first, then -- only while
// this module is ON and the layer list validates -- replaces *rdx with
// our own JSON parsed through the game's Json::Reader (ctor 0xcd60 /
// parse 0xd2d0 / dtor 0xcf60, tmp Value 0x10 bytes, move-assign 0x19b0,
// tmp dtor 0x10e0). Save / hash / stringify then run the normal path,
// so flatWorldOptionsHash stays consistent, and once saved the world
// keeps generating custom chunks without the DLL.
//
// preset_id MUST be "" in our JSON: a known preset_id makes the
// level.dat load path overwrite the JSON with that preset again
// (0x20c7167...). encoding_version 6 / world_version
// "version.post_1_18" match the preset output.
//
// Only 1.26.71.01 addresses are pinned; on other builds the profile
// fields are 0, the module stays inert and the editor shows 無効.
//
// The editor lives in the main-menu settings window expansion (world
// creation happens on the menu, before any world exists): layer rows
// (block id text + count) with add / delete / reorder, biome_id, and
// the 9 vanilla presets as starting values. Layers persist in
// MoonlitConfig.txt ([FlatLayers] Layers=... plus the Biome setting).
// Minimum 2 layers (fewer generates void).
//
#include "module.hpp"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mc::modules {

    class FlatLayers : public IModule {
    public:
        FlatLayers();
        ~FlatLayers() override;

        void onEnable() override;
        void onDisable() override;

        static FlatLayers* instance();

        // ---- editor (settings-window expansion)
        [[nodiscard]] float customSettingsHeight() const override;
        void renderCustomSettings(float x, float y, float width,
                                  bool handleInput, float alpha) override;
        [[nodiscard]] bool textEditing() const override {
            return focusIndex_ >= 0;
        }
        bool handleChar(std::uint32_t codepoint) override;
        bool handleKey(int vk) override;
        void commitTextEdit() override;

        // ---- config persistence (Layers= line; Biome is a setting)
        void configExtraSave(std::string& out) const override;
        void configExtraLoad(
            const std::map<std::string, std::string>& kv) override;

        struct Layer {
            std::string block;  // "minecraft:bedrock"
            int         count{1};
        };

    private:
        void loadPreset(int index);
        void commitEdit();       // normalise + validate + save + publish
        void publishJson();      // snapshot for the detour (mutex-guarded)
        [[nodiscard]] std::string validationError() const;
        [[nodiscard]] std::string buildJson() const;
        [[nodiscard]] bool supported() const;

        std::vector<Layer> layers_;
        int biomeId_{1};
        int presetIndex_{0};     // editor preset picker (not persisted)
        int focusIndex_{-1};     // layer row being typed into, -1 = none
        bool focusCount_{false}; // focused field: false=block, true=count
        bool countFresh_{false}; // first typed digit replaces countText_
        std::string countText_;  // count field while typing
        void flushCountText();   // countText_ -> layer (no save)
    };

} // namespace mc::modules
