//
// Moonlit Client - FallingTimeKeep module (World)
//
#include "fallingtimekeep_module.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../core/funchook.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../game_profile.hpp"

namespace mc::modules {
    namespace {

        // void tick(FallingBlockActor* this, void* arg2)
        hook::FuncHook g_hook;
        std::atomic<bool> g_active{false};
        // Time dword offset inside the actor (profile-pinned,
        // 0x3f4 on both supported builds). Written once in
        // ensureHook() before the hook is enabled.
        std::ptrdiff_t g_timeOffset{0x3f4};

        // Entry signature, byte-identical on 1.26.70.03
        // (RVA 0x51ce150) and 1.26.71.01 (RVA 0x51f3600) and
        // unique in both images at this length (the first 56
        // bytes still match 15 functions; the tail
        // `49 89 D4 48 89 CE 48 83 B9 10 04 00 00 00`
        // -- mov r12,rdx / mov rsi,rcx / cmp [rcx+0x410],0 --
        // is what makes it this function).
        constexpr const char* kTickSig =
            "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC A8 01 "
            "00 00 48 8D AC 24 80 00 00 00 44 0F 29 85 10 01 00 "
            "00 0F 29 BD 00 01 00 00 0F 29 B5 F0 00 00 00 48 C7 "
            "85 E8 00 00 00 FE FF FF FF 49 89 D4 48 89 CE 48 83 "
            "B9 10 04 00 00 00 0F 84 CD 00 00 00";

        // Secondary sites at the same offsets from the entry
        // on both builds. These tie the pinned Time offset to
        // the actual counter the thresholds compare, so a
        // same-prologue lookalike can never be hooked:
        //   +0x1fd  inc dword [rsi+0x3f4]        (Time++)
        //   +0x7ea  cmp eax, 0x259 / jl          (>= 601 delete)
        //   +0xa5d  cmp eax, 0x65 / jl           (>= 101 + below
        //                                         floor delete)
        struct SiteCheck {
            std::ptrdiff_t offset;
            unsigned char bytes[12];
            std::size_t size;
        };
        constexpr SiteCheck kSites[] = {
            {0x1fd, {0xFF, 0x86, 0xF4, 0x03, 0x00, 0x00}, 6},
            {0x7ea,
             {0x3D, 0x59, 0x02, 0x00, 0x00, 0x0F, 0x8C, 0x68,
              0x02, 0x00, 0x00},
             11},
            {0xa5d,
             {0x83, 0xF8, 0x65, 0x0F, 0x8C, 0xE7, 0xFD, 0xFF,
              0xFF},
             9},
        };

        void detourFallingTick(void* self, void* arg2) {
            if (g_active.load(std::memory_order_relaxed) && self) {
                // Reset Time before the original increments it:
                // after the inc it is 1, far below both the 101
                // and 601 delete thresholds. Direct write is
                // safe here -- self is the live actor the game
                // itself is about to dereference (this+0x410 is
                // the first thing the original touches), and a
                // VirtualQuery per falling block per tick would
                // cost more than the tick work it guards.
                auto* time = reinterpret_cast<std::int32_t*>(
                    static_cast<std::uint8_t*>(self) + g_timeOffset);
                *time = 0;
            }
            g_hook.callOriginal<void>(self, arg2);
        }

        bool ensureHook() {
            if (g_hook.installed()) return true;
            const auto& profile = game::profile();
            if (!profile.fallingBlockTick) {
                log::warn("FallingTimeKeep: このビルド ({}) では"
                          "falling_block tickが未特定のため無効です "
                          "(1.26.70.03 / 1.26.71.01 のみ対応)",
                          profile.id);
                return false;
            }
            void* target = game::va(profile.fallingBlockTick);
            const auto pattern = mem::Pattern::parse(kTickSig);
            bool ok = target && pattern &&
                      mem::isReadable(target, pattern->size()) &&
                      pattern->matchesAt(
                          static_cast<const std::uint8_t*>(target));
            if (ok) {
                const auto* base =
                    static_cast<const std::uint8_t*>(target);
                for (const auto& site : kSites) {
                    if (!mem::isReadable(base + site.offset,
                                         site.size) ||
                        std::memcmp(base + site.offset, site.bytes,
                                    site.size) != 0) {
                        ok = false;
                        break;
                    }
                }
            }
            if (!ok) {
                log::error("FallingTimeKeep: falling_block tick "
                           "({:p}) のバイト列がシグネチャと一致"
                           "しないためフックしません",
                           target);
                return false;
            }
            g_timeOffset = profile.fallingBlockTime;
            if (!hook::initialize() ||
                !g_hook.install(
                    "fallingBlockTick", target,
                    reinterpret_cast<void*>(&detourFallingTick)) ||
                !g_hook.enable()) {
                log::warn("FallingTimeKeep: フック設置に失敗しました "
                          "({})",
                          g_hook.lastError());
                return false;
            }
            log::info("FallingTimeKeep: falling_block tick フックを"
                      "設置しました (Time offset +{:#x})",
                      static_cast<std::size_t>(g_timeOffset));
            return true;
        }

    } // namespace

    FallingTimeKeep::FallingTimeKeep()
        : IModule("FallingTimeKeep", Category::World,
                  "落下ブロック (falling_block) のTimeタイムアウト"
                  "消滅を無効化します (未着地601tick / 下限以下で"
                  "101tick)。落下・着地・設置は通常通りで、ON中は"
                  "毎tick Timeを0に戻すため、着地できない場所では"
                  "消えずに落ち続けます。OFFに戻すとそこから"
                  "数え直します。リモートマルチではサーバー側には"
                  "効きません。1.26.70.03 / 1.26.71.01のみ対応。") {}

    FallingTimeKeep::~FallingTimeKeep() {
        g_active.store(false, std::memory_order_relaxed);
        g_hook.remove();
    }

    void FallingTimeKeep::onEnable() {
        if (!ensureHook()) {
            log::warn("FallingTimeKeep: 使えないため自動でOFFに"
                      "します");
            setEnabled(false);
            return;
        }
        g_active.store(true, std::memory_order_relaxed);
        log::info("FallingTimeKeep: ON (falling_blockのTimeを"
                  "毎tick 0に戻します)");
    }

    void FallingTimeKeep::onDisable() {
        g_active.store(false, std::memory_order_relaxed);
        log::info("FallingTimeKeep: OFF (Timeは通常通り数え"
                  "直します)");
    }

} // namespace mc::modules
