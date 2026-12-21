//
// Moonlit Client - FlatLayers module (World)
//
#include "flatlayers_module.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "../../core/funchook.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../draw/draw.hpp"
#include "../draw/input.hpp"
#include "../game_profile.hpp"
#include "config.hpp"

namespace mc::modules {
    namespace {

        // ------------------------------------------------------ presets
        // The 9 vanilla presets (1.26.71.01, findings-flat-world-
        // presets-abi.md), layers bottom -> top as in the JSON.
        struct Preset {
            const char* name;
            int         biomeId;
            std::vector<FlatLayers::Layer> layers;
        };
        const std::vector<Preset>& presets() {
            static const std::vector<Preset> kPresets = {
                {"ClassicFlat", 1,
                 {{"minecraft:bedrock", 1}, {"minecraft:dirt", 2},
                  {"minecraft:grass_block", 1}}},
                {"TunnelersDream", 3,
                 {{"minecraft:bedrock", 1}, {"minecraft:stone", 230},
                  {"minecraft:dirt", 5}, {"minecraft:grass_block", 1}}},
                {"WaterWorld", 24,
                 {{"minecraft:bedrock", 1}, {"minecraft:deepslate", 64},
                  {"minecraft:stone", 5}, {"minecraft:dirt", 5},
                  {"minecraft:gravel", 5}, {"minecraft:water", 90}}},
                {"Overworld", 1,
                 {{"minecraft:bedrock", 1}, {"minecraft:stone", 59},
                  {"minecraft:dirt", 3}, {"minecraft:grass_block", 1}}},
                {"SnowyKingdom", 12,
                 {{"minecraft:bedrock", 1}, {"minecraft:stone", 59},
                  {"minecraft:dirt", 3}, {"minecraft:grass_block", 1},
                  {"minecraft:snow_layer", 1}}},
                {"BottomlessPit", 1,
                 {{"minecraft:cobblestone", 2}, {"minecraft:dirt", 3},
                  {"minecraft:grass_block", 1}}},
                {"Desert", 2,
                 {{"minecraft:bedrock", 1}, {"minecraft:stone", 3},
                  {"minecraft:sandstone", 52}, {"minecraft:sand", 8}}},
                {"RedstoneReady", 2,
                 {{"minecraft:bedrock", 1}, {"minecraft:stone", 3},
                  {"minecraft:sandstone", 116}}},
                {"TheVoid", 1, {}},
            };
            return kPresets;
        }

        constexpr std::size_t kMaxLayers = 24;
        constexpr int kMaxCount = 512;
        constexpr int kMaxTotal = 1024;

        // ---------------------------------------------------------- hook
        // void f(Options const* rcx, Json::Value* rdx)
        using PresetToJsonFn = void (*)(const void* options, void* outJson);
        using ReaderCtorFn   = void* (*)(void* reader);
        // bool parse(reader, const char* begin, size_t length,
        //            Json::Value* out, bool collectComments)
        using ReaderParseFn  = bool (*)(void* reader, const char* begin,
                                        std::size_t length, void* out,
                                        bool collectComments);
        using ReaderDtorFn   = void (*)(void* reader);
        using ValueMoveAssignFn = void* (*)(void* dst, void* src);
        using ValueDtorFn       = void (*)(void* value);

        hook::FuncHook g_hook;
        std::atomic<bool> g_active{false};
        ReaderCtorFn      g_readerCtor = nullptr;
        ReaderParseFn     g_readerParse = nullptr;
        ReaderDtorFn      g_readerDtor = nullptr;
        ValueMoveAssignFn g_valueMoveAssign = nullptr;
        ValueDtorFn       g_valueDtor = nullptr;

        // JSON snapshot the detour substitutes. Written by the UI /
        // config thread, read by whichever thread applies a preset.
        std::mutex  g_jsonMutex;
        std::string g_json;  // empty = invalid list, never substitute

        FlatLayers* g_instance = nullptr;

        // Replaces *outJson (a live Json::Value the original just
        // built) with our parsed JSON. Parse into a tmp Value first
        // (0x10 bytes, zeroed = null type), then move-assign over the
        // destination and destroy the tmp, so the old value is freed
        // by the game's own assignment instead of leaking.
        bool substituteJson(void* outJson, const std::string& json) {
            alignas(16) unsigned char reader[0x200]{};
            alignas(16) unsigned char tmp[0x10]{};
            g_readerCtor(reader);
            const bool ok =
                g_readerParse(reader, json.data(), json.size(), tmp, false);
            g_readerDtor(reader);
            if (!ok) {
                g_valueDtor(tmp);
                return false;
            }
            g_valueMoveAssign(outJson, tmp);
            g_valueDtor(tmp);  // moved-from (null) after the assignment
            return true;
        }

        void detourPresetToJson(const void* options, void* outJson) {
            g_hook.callOriginal<void>(options, outJson);
            if (!g_active.load(std::memory_order_relaxed) || !outJson ||
                !g_readerParse) {
                return;
            }
            std::string json;
            {
                std::lock_guard lock(g_jsonMutex);
                json = g_json;
            }
            if (json.empty()) return;  // invalid list: keep the preset
            // Options struct: +0x00 dword preset_index, +0x04 word
            // biome_id. Logged on every substitution so an unexpected
            // rewrite (e.g. opening an existing world's settings
            // while ON) is visible in MoonlitNBT.log.
            std::int32_t presetIndex = -1;
            if (options) {
                (void)mem::safeRead(options, &presetIndex,
                                    sizeof(presetIndex));
            }
            if (substituteJson(outJson, json)) {
                log::info("FlatLayers: プリセット適用 (index={}) を"
                          "カスタムレイヤーに差し替えました: {}",
                          presetIndex, json);
            } else {
                log::warn("FlatLayers: 自前JSONのパースに失敗したため"
                          "プリセットのままにしました");
            }
        }

        bool ensureHook() {
            if (g_hook.installed()) return true;
            const auto& profile = game::profile();
            if (!profile.flatPresetToJson || !profile.jsonReaderCtor ||
                !profile.jsonReaderParse || !profile.jsonReaderDtor ||
                !profile.jsonValueMoveAssign || !profile.jsonValueDtor) {
                log::warn("FlatLayers: このビルド ({}) ではフラット"
                          "プリセット変換が未特定のため無効です "
                          "(1.26.71.01 のみ対応)",
                          profile.id);
                return false;
            }
            void* target = game::va(profile.flatPresetToJson);
            // Prologue guard (71 RVA 0x8082930): refuse to hook
            // anything that is not the verified function shape.
            static constexpr unsigned char kPrologue[] = {
                0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41,
                0x54, 0x56, 0x57, 0x53, 0x48, 0x81, 0xEC, 0x88,
            };
            if (!target ||
                std::memcmp(target, kPrologue, sizeof(kPrologue)) != 0) {
                log::warn("FlatLayers: flatPresetToJson のプロローグが"
                          "一致しないためフックしません");
                return false;
            }
            g_readerCtor = reinterpret_cast<ReaderCtorFn>(
                game::va(profile.jsonReaderCtor));
            g_readerParse = reinterpret_cast<ReaderParseFn>(
                game::va(profile.jsonReaderParse));
            g_readerDtor = reinterpret_cast<ReaderDtorFn>(
                game::va(profile.jsonReaderDtor));
            g_valueMoveAssign = reinterpret_cast<ValueMoveAssignFn>(
                game::va(profile.jsonValueMoveAssign));
            g_valueDtor = reinterpret_cast<ValueDtorFn>(
                game::va(profile.jsonValueDtor));
            if (!hook::initialize() ||
                !g_hook.install("flatPresetToJson", target,
                                reinterpret_cast<void*>(&detourPresetToJson)) ||
                !g_hook.enable()) {
                log::warn("FlatLayers: フック設置に失敗しました ({})",
                          g_hook.lastError());
                g_readerParse = nullptr;
                return false;
            }
            log::info("FlatLayers: flatPresetToJson フックを設置しました");
            return true;
        }

        // ----------------------------------------------------- validation
        [[nodiscard]] bool validBlockId(const std::string& id) {
            if (id.empty() || id.size() > 128) return false;
            const std::size_t colon = id.find(':');
            if (colon != std::string::npos &&
                (colon == 0 || colon + 1 >= id.size() ||
                 id.find(':', colon + 1) != std::string::npos)) {
                return false;
            }
            for (const char c : id) {
                const bool ok = (c >= 'a' && c <= 'z') ||
                                (c >= '0' && c <= '9') || c == '_' ||
                                c == '-' || c == '.' || c == '/' ||
                                c == ':';
                if (!ok) return false;
            }
            return true;
        }

        [[nodiscard]] std::string normalisedId(std::string id) {
            for (auto& c : id)
                c = static_cast<char>(
                    std::tolower(static_cast<unsigned char>(c)));
            if (id.find(':') == std::string::npos && !id.empty())
                id = "minecraft:" + id;
            return id;
        }

        // ------------------------------------------------------- editor UI
        constexpr float kRowH    = 16.0f;
        constexpr float kBtnW    = 16.0f;
        constexpr float kCountW  = 34.0f;
        constexpr float kTextSz  = 9.0f;
        constexpr draw::Color kRow     = draw::Color::rgba(0x1A2028CC);
        constexpr draw::Color kRowHov  = draw::Color::rgba(0x26313EF0);
        constexpr draw::Color kField   = draw::Color::rgba(0x0D1117FF);
        constexpr draw::Color kFocus   = draw::Color::rgba(0x2B4A3AFF);
        constexpr draw::Color kText    = draw::Color::rgba(0xE8ECF4FF);
        constexpr draw::Color kDim     = draw::Color::rgba(0x98A2B4FF);
        constexpr draw::Color kAccent  = draw::Color::rgba(0x6FCF97FF);
        constexpr draw::Color kWarn    = draw::Color::rgba(0xFFB74DFF);
        constexpr draw::Color kBorder  = draw::Color::rgba(0x3E5C48FF);

        draw::Color fade(draw::Color c, float a) {
            return c.withAlpha(c.a * a);
        }

        // One small button; returns true on a consumed left click.
        bool button(const draw::Rect& r, const char* label, float alpha,
                    bool handleInput, bool enabledBtn = true) {
            const auto& in = gameinput::state();
            const bool hover = enabledBtn && r.contains(in.mouseX, in.mouseY);
            draw::fillRoundedRect(r, fade(kBorder, alpha), 5.0f);
            draw::fillRoundedRect(
                draw::Rect{r.x + 1.0f, r.y + 1.0f, r.w - 2.0f, r.h - 2.0f},
                fade(hover ? kRowHov : kRow, alpha), 4.0f);
            draw::text(r, label,
                       fade(enabledBtn ? kText : kDim, alpha), kTextSz,
                       draw::Align::Center, false);
            if (handleInput && hover && gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                return true;
            }
            return false;
        }

    } // namespace

    FlatLayers* FlatLayers::instance() { return g_instance; }

    FlatLayers::FlatLayers()
        : IModule("FlatLayers", Category::World,
                  "フラットワールドのレイヤーを自由に編集します "
                  "(JE式)。ONにしてワールド作成でフラットを選び、"
                  "プリセットをどれか選ぶと差し替わります。"
                  "生成後にONにしても既存ワールドには効きません。"
                  "1.26.71.01のみ対応。") {
        g_instance = this;
        setPreWorldBadge("※ワールド生成前にON必須");
        // Default: ClassicFlat, so enabling alone is a sane start.
        loadPreset(0);
        addInt("Biome", &biomeId_, 0, 255,
               "biome_id (1=平原, 2=砂漠, 3=山岳, 12=雪原, 24=海)");
        publishJson();
    }

    FlatLayers::~FlatLayers() {
        g_active.store(false, std::memory_order_relaxed);
        g_hook.remove();
        if (g_instance == this) g_instance = nullptr;
    }

    bool FlatLayers::supported() const {
        return game::profile().flatPresetToJson != 0;
    }

    void FlatLayers::onEnable() {
        publishJson();
        if (ensureHook()) {
            g_active.store(true, std::memory_order_relaxed);
            const std::string err = validationError();
            if (!err.empty())
                log::warn("FlatLayers: ON ですがレイヤーが不正です: {}",
                          err);
            else
                log::info("FlatLayers: ON ({} レイヤー, biome {})",
                          layers_.size(), biomeId_);
        }
    }

    void FlatLayers::onDisable() {
        g_active.store(false, std::memory_order_relaxed);
        commitTextEdit();
        log::info("FlatLayers: OFF");
    }

    void FlatLayers::loadPreset(int index) {
        const auto& all = presets();
        index = std::clamp(index, 0, static_cast<int>(all.size()) - 1);
        presetIndex_ = index;
        layers_ = all[static_cast<std::size_t>(index)].layers;
        biomeId_ = all[static_cast<std::size_t>(index)].biomeId;
        focusIndex_ = -1;
    }

    std::string FlatLayers::validationError() const {
        if (layers_.size() < 2)
            return "レイヤーが2つ未満です (void生成になります)";
        int total = 0;
        for (const auto& layer : layers_) {
            if (!validBlockId(layer.block))
                return "ブロックidが不正です: '" + layer.block + "'";
            if (layer.count < 1 || layer.count > kMaxCount)
                return "count が範囲外です (1-512)";
            total += layer.count;
        }
        if (total > kMaxTotal) return "count 合計が大きすぎます (最大1024)";
        return {};
    }

    std::string FlatLayers::buildJson() const {
        // preset_id is "" on purpose (see header): a known id would
        // be overwritten back to that preset on level.dat load.
        std::string json = "{\"biome_id\":" + std::to_string(biomeId_) +
                           ",\"block_layers\":[";
        bool first = true;
        for (const auto& layer : layers_) {
            if (!first) json += ',';
            first = false;
            json += "{\"block_name\":\"" + layer.block +
                    "\",\"count\":" + std::to_string(layer.count) + "}";
        }
        json += "],\"encoding_version\":6,\"preset_id\":\"\","
                "\"structure_options\":null,"
                "\"world_version\":\"version.post_1_18\"}";
        return json;
    }

    void FlatLayers::publishJson() {
        std::lock_guard lock(g_jsonMutex);
        g_json = validationError().empty() ? buildJson() : std::string{};
    }

    void FlatLayers::flushCountText() {
        if (focusIndex_ >= 0 && focusCount_ && !countText_.empty() &&
            focusIndex_ < static_cast<int>(layers_.size())) {
            layers_[static_cast<std::size_t>(focusIndex_)].count =
                std::clamp(std::atoi(countText_.c_str()), 1, kMaxCount);
        }
        countFresh_ = false;
    }

    void FlatLayers::commitTextEdit() {
        if (focusIndex_ < 0) return;
        flushCountText();
        focusIndex_ = -1;
        commitEdit();
    }

    void FlatLayers::commitEdit() {
        // A typed-but-uncommitted count must land before anything
        // else reads/saves the layers (button clicks, focus switch,
        // preset load, add/delete/reorder all come through here).
        flushCountText();
        for (auto& layer : layers_) {
            layer.block = normalisedId(layer.block);
            layer.count = std::clamp(layer.count, 1, kMaxCount);
        }
        publishJson();
        config::save();
    }

    // ------------------------------------------------------------ config
    void FlatLayers::configExtraSave(std::string& out) const {
        // Layers=minecraft:bedrock*1;minecraft:dirt*2;...
        out += "Layers=";
        bool first = true;
        for (const auto& layer : layers_) {
            if (!first) out += ';';
            first = false;
            out += layer.block + "*" + std::to_string(layer.count);
        }
        out += "\n";
    }

    void FlatLayers::configExtraLoad(
        const std::map<std::string, std::string>& kv) {
        const auto it = kv.find("Layers");
        if (it == kv.end()) return;
        std::vector<Layer> parsed;
        std::size_t pos = 0;
        while (pos <= it->second.size() && parsed.size() < kMaxLayers) {
            const std::size_t semi = it->second.find(';', pos);
            const std::string item = it->second.substr(
                pos, semi == std::string::npos ? std::string::npos
                                               : semi - pos);
            const std::size_t star = item.rfind('*');
            if (star != std::string::npos && star > 0) {
                Layer layer;
                layer.block = normalisedId(item.substr(0, star));
                layer.count = std::clamp(
                    std::atoi(item.c_str() + star + 1), 1, kMaxCount);
                if (validBlockId(layer.block)) parsed.push_back(layer);
            }
            if (semi == std::string::npos) break;
            pos = semi + 1;
        }
        if (!parsed.empty()) layers_ = std::move(parsed);
        focusIndex_ = -1;
        publishJson();
    }

    // ------------------------------------------------------------- input
    bool FlatLayers::handleChar(std::uint32_t codepoint) {
        if (focusIndex_ < 0 ||
            focusIndex_ >= static_cast<int>(layers_.size()) ||
            codepoint < 0x20 || codepoint > 0x7E) {
            return focusIndex_ >= 0;
        }
        const char c = static_cast<char>(codepoint);
        if (focusCount_) {
            if (c >= '0' && c <= '9') {
                // Select-all on focus: the first digit replaces the
                // old count instead of appending to it (3 -> type 30
                // used to give 330).
                if (countFresh_) {
                    countText_.clear();
                    countFresh_ = false;
                }
                if (countText_.size() < 4) countText_ += c;
            }
        } else {
            std::string& block =
                layers_[static_cast<std::size_t>(focusIndex_)].block;
            if (block.size() < 128) block += c;
        }
        return true;
    }

    bool FlatLayers::handleKey(int vk) {
        if (focusIndex_ < 0) return false;
        if (vk == VK_ESCAPE || vk == VK_RETURN) {
            commitTextEdit();
            return true;
        }
        if (vk == VK_BACK) {
            if (focusCount_) {
                countFresh_ = false;
                if (!countText_.empty()) countText_.pop_back();
            } else {
                std::string& block =
                    layers_[static_cast<std::size_t>(focusIndex_)].block;
                if (!block.empty()) block.pop_back();
            }
            return true;
        }
        if (vk == VK_DELETE) {
            if (focusCount_) {
                countFresh_ = false;
                countText_.clear();
            }
            else
                layers_[static_cast<std::size_t>(focusIndex_)].block.clear();
            return true;
        }
        // Swallow the rest while typing so keybinds cannot fire.
        return true;
    }

    // ------------------------------------------------------------ editor
    float FlatLayers::customSettingsHeight() const {
        // status + preset + header + rows + add + 3 notes
        return kRowH * (3.0f + static_cast<float>(layers_.size()) + 1.0f) +
               13.0f * 4.0f + 4.0f;
    }

    void FlatLayers::renderCustomSettings(float x, float y, float width,
                                          bool handleInput, float alpha) {
        const auto& in = gameinput::state();
        float cy = y;

        // ---- status line
        const std::string err = validationError();
        std::string status;
        draw::Color statusColor = kAccent;
        if (!supported()) {
            status = "無効: このビルドは未対応 (1.26.71.01のみ)";
            statusColor = kWarn;
        } else if (!err.empty()) {
            status = "不正: " + err;
            statusColor = kWarn;
        } else {
            int total = 0;
            for (const auto& l : layers_) total += l.count;
            status = std::to_string(layers_.size()) + " レイヤー / 合計 " +
                     std::to_string(total) + " 段 / biome " +
                     std::to_string(biomeId_) +
                     (enabled() ? " / ON" : " / OFF");
        }
        draw::text(draw::Rect{x, cy, width, kRowH}, status,
                   fade(statusColor, alpha), kTextSz, draw::Align::Left,
                   false);
        cy += kRowH;

        // ---- preset picker
        const auto& all = presets();
        if (button(draw::Rect{x, cy, kBtnW, kRowH - 2}, "<", alpha,
                   handleInput)) {
            commitTextEdit();
            presetIndex_ = (presetIndex_ + static_cast<int>(all.size()) - 1) %
                           static_cast<int>(all.size());
        }
        draw::text(draw::Rect{x + kBtnW + 2, cy, 110.0f, kRowH},
                   all[static_cast<std::size_t>(presetIndex_)].name,
                   fade(kText, alpha), kTextSz, draw::Align::Left, false);
        if (button(draw::Rect{x + kBtnW + 114, cy, kBtnW, kRowH - 2}, ">",
                   alpha, handleInput)) {
            commitTextEdit();
            presetIndex_ =
                (presetIndex_ + 1) % static_cast<int>(all.size());
        }
        if (button(draw::Rect{x + kBtnW + 114 + kBtnW + 4, cy, 64.0f,
                              kRowH - 2},
                   "初期値読込", alpha, handleInput)) {
            loadPreset(presetIndex_);
            commitEdit();
            log::info("FlatLayers: プリセット {} を初期値として読み込み",
                      all[static_cast<std::size_t>(presetIndex_)].name);
        }
        cy += kRowH;

        // ---- header
        draw::text(draw::Rect{x, cy, width, kRowH},
                   "レイヤー (下→上)   ブロックid        count",
                   fade(kDim, alpha), kTextSz, draw::Align::Left, false);
        cy += kRowH;

        // ---- layer rows
        // Right-side controls: [-][count][+] [^][v][x]
        const float controlsW = kBtnW * 5 + kCountW + 8.0f;
        const float fieldW = std::max(60.0f, width - 22.0f - controlsW);
        for (int i = 0; i < static_cast<int>(layers_.size()); ++i) {
            Layer& layer = layers_[static_cast<std::size_t>(i)];
            const draw::Rect row{x, cy, width, kRowH - 2};
            draw::text(draw::Rect{x, cy, 20.0f, kRowH},
                       std::to_string(i + 1), fade(kDim, alpha), kTextSz,
                       draw::Align::Right, false);

            // block id field
            const draw::Rect field{x + 22.0f, cy, fieldW, kRowH - 2};
            const bool blockFocus = focusIndex_ == i && !focusCount_;
            draw::fillRoundedRect(field, fade(kBorder, alpha), 5.0f);
            draw::fillRoundedRect(
                draw::Rect{field.x + 1.0f, field.y + 1.0f, field.w - 2.0f,
                           field.h - 2.0f},
                fade(blockFocus ? kFocus : kField, alpha), 4.0f);
            draw::text(draw::Rect{field.x + 3, cy, field.w - 6, kRowH},
                       layer.block + (blockFocus ? "_" : ""),
                       fade(validBlockId(layer.block) ? kText : kWarn,
                            alpha),
                       kTextSz, draw::Align::Left, false);
            if (handleInput && field.contains(in.mouseX, in.mouseY) &&
                gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                commitTextEdit();
                focusIndex_ = i;
                focusCount_ = false;
            }

            float bx = field.right() + 4.0f;
            if (button(draw::Rect{bx, cy, kBtnW, kRowH - 2}, "-", alpha,
                       handleInput)) {
                commitTextEdit();
                layer.count = std::clamp(layer.count - 1, 1, kMaxCount);
                commitEdit();
            }
            bx += kBtnW + 2.0f;
            const draw::Rect countField{bx, cy, kCountW, kRowH - 2};
            const bool countFocus = focusIndex_ == i && focusCount_;
            draw::fillRoundedRect(countField, fade(kBorder, alpha), 5.0f);
            draw::fillRoundedRect(
                draw::Rect{countField.x + 1.0f, countField.y + 1.0f,
                           countField.w - 2.0f, countField.h - 2.0f},
                fade(countFocus ? kFocus : kField, alpha), 4.0f);
            draw::text(countField,
                       countFocus ? countText_ + "_"
                                  : std::to_string(layer.count),
                       fade(kText, alpha), kTextSz, draw::Align::Center,
                       false);
            if (handleInput && countField.contains(in.mouseX, in.mouseY) &&
                gameinput::leftClickAvailable()) {
                gameinput::consumeLeftClick();
                commitTextEdit();
                focusIndex_ = i;
                focusCount_ = true;
                countFresh_ = true;
                countText_ = std::to_string(layer.count);
            }
            bx += kCountW + 2.0f;
            if (button(draw::Rect{bx, cy, kBtnW, kRowH - 2}, "+", alpha,
                       handleInput)) {
                commitTextEdit();
                layer.count = std::clamp(layer.count + 1, 1, kMaxCount);
                commitEdit();
            }
            bx += kBtnW + 4.0f;
            // ^ = towards the top (later in the list), v = towards bottom
            if (button(draw::Rect{bx, cy, kBtnW, kRowH - 2}, "^", alpha,
                       handleInput,
                       i + 1 < static_cast<int>(layers_.size()))) {
                commitTextEdit();
                std::swap(layers_[static_cast<std::size_t>(i)],
                          layers_[static_cast<std::size_t>(i + 1)]);
                focusIndex_ = -1;
                commitEdit();
            }
            bx += kBtnW + 2.0f;
            if (button(draw::Rect{bx, cy, kBtnW, kRowH - 2}, "v", alpha,
                       handleInput, i > 0)) {
                commitTextEdit();
                std::swap(layers_[static_cast<std::size_t>(i)],
                          layers_[static_cast<std::size_t>(i - 1)]);
                focusIndex_ = -1;
                commitEdit();
            }
            bx += kBtnW + 2.0f;
            if (button(draw::Rect{bx, cy, kBtnW, kRowH - 2}, "x", alpha,
                       handleInput)) {
                commitTextEdit();
                layers_.erase(layers_.begin() + i);
                focusIndex_ = -1;
                commitEdit();
                return;  // row indices changed; redraw next frame
            }
            (void)row;
            cy += kRowH;
        }

        // ---- add layer
        if (button(draw::Rect{x, cy, 110.0f, kRowH - 2}, "+ レイヤー追加",
                   alpha, handleInput, layers_.size() < kMaxLayers)) {
            commitTextEdit();
            layers_.push_back({"minecraft:stone", 1});
            commitEdit();
        }
        cy += kRowH;

        // ---- notes
        const char* notes[] = {
            "使い方: ON→ワールド作成でフラット選択→プリセットを",
            "どれか選ぶとこの構成に差し替わります (最低2レイヤー)。",
            "注意: ONのまま既存ワールド設定でプリセットを選び直すと",
        };
        for (const char* note : notes) {
            draw::text(draw::Rect{x, cy, width, 13.0f}, note,
                       fade(kDim, alpha), 8.5f, draw::Align::Left, false);
            cy += 13.0f;
        }
        draw::text(draw::Rect{x, cy, width, 13.0f},
                   "そのワールドも書き換わります。未知idは代替ブロック化。",
                   fade(kDim, alpha), 8.5f, draw::Align::Left, false);
    }

} // namespace mc::modules
