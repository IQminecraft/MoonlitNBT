//
// Moonlit Client - PhotoHD module (World)
//
#include "photohd_module.hpp"

#include <array>
#include <cstdint>
#include <cstring>

#include "../../core/hooks.hpp"
#include "../../core/log.hpp"
#include "../game_profile.hpp"

namespace mc::modules {
    namespace {

        constexpr std::array<int, 5> kSizes{128, 256, 512, 1024, 2048};

        bool isKnownSize(std::uint32_t value) {
            for (const int s : kSizes)
                if (static_cast<std::uint32_t>(s) == value) return true;
            return false;
        }

        int sizeAt(int index) {
            const int clamped = index < 0 ? 0 : (index > 4 ? 4 : index);
            return kSizes[static_cast<std::size_t>(clamped)];
        }

        std::uint32_t readU32(const std::uint8_t* p) {
            std::uint32_t v = 0;
            std::memcpy(&v, p, sizeof(v));
            return v;
        }

        // One registration site:
        //   41 B8 <imm32>   mov r8d, width
        //   41 B9 <imm32>   mov r9d, height
        //   E8 <rel32>      call photoTexRegister
        // Both immediates must currently hold a known size (128
        // originally, or values this module wrote -- width and height
        // may differ) and the call must land exactly on the profile's
        // register function. Anything else means this is not the
        // verified site: do not patch.
        bool verifySite(const std::uint8_t* site, const void* registerFn) {
            if (!site || !registerFn) return false;
            if (site[0] != 0x41 || site[1] != 0xB8 || site[6] != 0x41 ||
                site[7] != 0xB9 || site[12] != 0xE8)
                return false;
            const std::uint32_t w = readU32(site + 2);
            const std::uint32_t h = readU32(site + 8);
            if (!isKnownSize(w) || !isKnownSize(h)) return false;
            std::int32_t rel = 0;
            std::memcpy(&rel, site + 13, sizeof(rel));
            const auto* target = site + 17 + rel;
            return target == static_cast<const std::uint8_t*>(registerFn);
        }

        // The (width,height) pair on the generation path:
        //   48 B8 <imm32 lo> <imm32 hi>   movabs rax, width | height<<32
        // The low dword lands in the description's first field, the
        // same field the register function fills from r8 (width).
        bool verifyPair(const std::uint8_t* pair) {
            if (!pair) return false;
            if (pair[0] != 0x48 || pair[1] != 0xB8) return false;
            const std::uint32_t lo = readU32(pair + 2);
            const std::uint32_t hi = readU32(pair + 6);
            return isKnownSize(lo) && isKnownSize(hi);
        }

        bool writeImm32(std::uint8_t* at, std::uint32_t value) {
            // hook::patchBytes: VirtualProtect + memcpy + instruction
            // cache flush + protection restore (the house patch path).
            return hook::patchBytes(at, &value, sizeof(value));
        }

        // Writes width/height into all three sites. All-or-nothing in
        // intent: every site is verified before the first write, and a
        // failed write rolls the earlier ones back to the previous size.
        bool applySize(int width, int height, int prevWidth, int prevHeight) {
            const auto& profile = game::profile();
            if (!profile.photoTexDraw || !profile.photoTexGen ||
                !profile.photoTexPair || !profile.photoTexRegister) {
                log::warn("PhotoHD: このビルド ({}) では photo テクスチャ登録箇所が"
                          "未特定のため無効です",
                          profile.id);
                return false;
            }
            auto* draw = static_cast<std::uint8_t*>(game::va(profile.photoTexDraw));
            auto* gen  = static_cast<std::uint8_t*>(game::va(profile.photoTexGen));
            auto* pair = static_cast<std::uint8_t*>(game::va(profile.photoTexPair));
            void* reg  = game::va(profile.photoTexRegister);
            if (!verifySite(draw, reg) || !verifySite(gen, reg) ||
                !verifyPair(pair)) {
                log::warn("PhotoHD: パッチ箇所のバイト列が想定と一致しないため"
                          "パッチしません (build={})",
                          profile.id);
                return false;
            }
            // Width fields first in each pair, then height fields:
            // r8 / movabs-lo = width, r9 / movabs-hi = height.
            struct Field {
                std::uint8_t* at;
                std::uint32_t value;
                std::uint32_t previous;
            };
            const auto w = static_cast<std::uint32_t>(width);
            const auto h = static_cast<std::uint32_t>(height);
            const auto pw = static_cast<std::uint32_t>(prevWidth);
            const auto ph = static_cast<std::uint32_t>(prevHeight);
            const Field fields[] = {{draw + 2, w, pw}, {draw + 8, h, ph},
                                    {gen + 2, w, pw},  {gen + 8, h, ph},
                                    {pair + 2, w, pw}, {pair + 6, h, ph}};
            std::size_t done = 0;
            for (const Field& field : fields) {
                if (!writeImm32(field.at, field.value)) break;
                ++done;
            }
            if (done != std::size(fields)) {
                for (std::size_t i = 0; i < done; ++i)
                    writeImm32(fields[i].at, fields[i].previous);
                log::warn("PhotoHD: パッチ書き込みに失敗したため {}x{} に戻しました",
                          prevWidth, prevHeight);
                return false;
            }
            return true;
        }

    } // namespace

    PhotoHD::PhotoHD()
        : IModule("PhotoHD", Category::World,
                  "photoアイテムのテクスチャ登録解像度を128x128から引き上げます。"
                  "横と縦は別々に選べます (表示は正方形のまま)。"
                  "既に表示した写真は、ゲーム完全再起動後・表示前にON+"
                  "Width/Height設定した場合のみ反映されます"
                  "(ワールド再入場では反映しません)。"
                  "設定は保存されるため、次回inject時も自動で復元されます。") {
        addEnum("Width", &widthIndex_,
                {"128", "256", "512", "1024", "2048"},
                "photoテクスチャの登録幅。大きいほど鮮明だが"
                "テクスチャメモリも増える。");
        addEnum("Height", &heightIndex_,
                {"128", "256", "512", "1024", "2048"},
                "photoテクスチャの登録高さ。表示クアッドは正方形固定のため、"
                "横縦比を変えても表示形状やアスペクト比は変わらない。");
    }

    PhotoHD::~PhotoHD() {
        // Eject must not leave patched immediates behind.
        if ((appliedWidth_ != 128 || appliedHeight_ != 128) &&
            applySize(128, 128, appliedWidth_, appliedHeight_))
            log::info("PhotoHD: 終了時に128x128へ復元しました");
    }

    void PhotoHD::onEnable() {
        const int width = sizeAt(widthIndex_);
        const int height = sizeAt(heightIndex_);
        if (width == appliedWidth_ && height == appliedHeight_) {
            log::info("PhotoHD: ON ({}x{}、変更なし)", width, height);
            return;
        }
        if (applySize(width, height, appliedWidth_, appliedHeight_)) {
            appliedWidth_ = width;
            appliedHeight_ = height;
            log::info("PhotoHD: ON、登録解像度を{}x{}にしました。"
                      "既に表示した写真には反映されません"
                      "(ゲーム完全再起動後・表示前に設定した場合のみ反映、"
                      "ワールド再入場では不可)",
                      width, height);
        }
    }

    void PhotoHD::onDisable() {
        if ((appliedWidth_ != 128 || appliedHeight_ != 128) &&
            applySize(128, 128, appliedWidth_, appliedHeight_)) {
            appliedWidth_ = 128;
            appliedHeight_ = 128;
            log::info("PhotoHD: OFF、登録解像度を128x128に戻しました。"
                      "既に表示した写真はゲーム完全再起動まで"
                      "高解像度のままです (ワールド再入場では戻りません)");
        } else {
            log::info("PhotoHD: OFF");
        }
    }

    void PhotoHD::onTick() {
        // No setting-change callback in the framework: poll while enabled
        // so picking a size in the ClickGui applies immediately,
        // before the next texture registration.
        const int width = sizeAt(widthIndex_);
        const int height = sizeAt(heightIndex_);
        if ((width == appliedWidth_ && height == appliedHeight_) ||
            (width == failedWidth_ && height == failedHeight_))
            return;
        if (applySize(width, height, appliedWidth_, appliedHeight_)) {
            failedWidth_ = 0;
            failedHeight_ = 0;
            appliedWidth_ = width;
            appliedHeight_ = height;
            log::info("PhotoHD: 登録解像度を{}x{}に変更しました。"
                      "既に表示した写真には反映されません"
                      "(ゲーム完全再起動後・表示前に設定した場合のみ反映、"
                      "ワールド再入場では不可)",
                      width, height);
        } else {
            failedWidth_ = width;
            failedHeight_ = height;
        }
    }

} // namespace mc::modules
