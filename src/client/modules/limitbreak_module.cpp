//
// Moonlit Client - TpNoLimit / EffectNoLimit modules (World)
//
#include "limitbreak_module.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "../../core/hooks.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../game_profile.hpp"

namespace mc::modules {
    namespace {

        // One verified byte-patch site. `orig` / `patched` are
        // the only two states a site may be in; anything else
        // (wrong build, another patcher, corruption) refuses
        // the whole operation before a single byte is written.
        struct PatchSite {
            std::uint8_t*       addr;
            const std::uint8_t* orig;
            const std::uint8_t* patched;
            std::size_t         len;
            const char*         label;
        };

        // Writes every site to the patched (apply=true) or
        // original (apply=false) bytes. All sites are verified
        // first, so a mismatch anywhere patches nothing. If a
        // write fails part-way through an apply, the sites
        // already written are rolled back to the original
        // bytes (best effort) so the game is never left with
        // a half-lifted clamp.
        bool applySites(const char* moduleName,
                        const PatchSite* sites, std::size_t count,
                        bool apply) {
            for (std::size_t i = 0; i < count; ++i) {
                const PatchSite& s = sites[i];
                if (!s.addr || !mem::inMainModule(s.addr) ||
                    !mem::isReadable(s.addr, s.len) ||
                    (std::memcmp(s.addr, s.orig, s.len) != 0 &&
                     std::memcmp(s.addr, s.patched, s.len) != 0)) {
                    log::error("{}: {} のバイト列が想定と一致しない"
                               "ためパッチしません ({:p})",
                               moduleName, s.label,
                               static_cast<void*>(s.addr));
                    return false;
                }
            }
            std::size_t done = 0;
            for (std::size_t i = 0; i < count; ++i) {
                const PatchSite& s = sites[i];
                const std::uint8_t* want = apply ? s.patched : s.orig;
                if (std::memcmp(s.addr, want, s.len) == 0) {
                    ++done;
                    continue;
                }
                // hook::patchBytes: VirtualProtect + memcpy +
                // instruction cache flush + protection restore.
                if (!hook::patchBytes(s.addr, want, s.len) ||
                    std::memcmp(s.addr, want, s.len) != 0) {
                    log::error("{}: {} への書き込みに失敗しました",
                               moduleName, s.label);
                    if (apply) {
                        for (std::size_t j = 0; j < done; ++j) {
                            const PatchSite& r = sites[j];
                            hook::patchBytes(r.addr, r.orig, r.len);
                        }
                    }
                    return false;
                }
                ++done;
            }
            return true;
        }

        // ------------------------------------------------ TpNoLimit
        // CommandPosition::getPosition equivalent, 71 RVA
        // 0x2766990. Entry signature (verification only; the
        // clamp sites below carry disp32s, so the whole set
        // is 71-specific).
        constexpr std::uint8_t kGetPositionSig[] = {
            0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xF8,
            0x00, 0x00, 0x00};

        // The four clamp sequences. Each computes
        // min(max(v, -30M), +30M) into its output register;
        // the replacement is one movaps of the unclamped
        // input into that register + NOP padding. Only the
        // output register is read afterwards (verified in
        // the findings), so the dead temporaries the clamp
        // used are safe to skip.
        //
        // #1 local (^) z, RVA 0x2766c52 (+0x2c2), out xmm3:
        //   movaps xmm10,xmm12 / maxss xmm1,[.rdata -30M] /
        //   movss xmm2,[+30M] / movaps xmm3,xmm11 /
        //   cmpltss xmm3,xmm10 / movaps xmm4,xmm3 /
        //   andps xmm4,xmm1 / andnps xmm3,xmm10 / orps xmm3,xmm4
        //   -> movaps xmm3,xmm10 (41 0F 28 DA) + NOPs
        constexpr std::uint8_t kTpOrig1[] = {
            0x41, 0x0F, 0x28, 0xCA, 0xF3, 0x0F, 0x5F, 0x0D,
            0x32, 0x54, 0xC6, 0x0D, 0xF3, 0x0F, 0x10, 0x15,
            0x2E, 0x54, 0xC6, 0x0D, 0x0F, 0x28, 0xDA, 0xF3,
            0x41, 0x0F, 0xC2, 0xDA, 0x01, 0x0F, 0x28, 0xE3,
            0x0F, 0x55, 0xE1, 0x0F, 0x54, 0xDA, 0x0F, 0x56,
            0xDC};
        // #2 local (^) x,y pair, RVA 0x2766c7b (+0x2eb), out xmm2:
        //   movaps xmm1,[.rdata (+30M,+30M)] / movaps xmm2,xmm1 /
        //   cmpltps xmm2,xmm0 / maxps xmm0,[(-30M,-30M)] /
        //   andps xmm1,xmm2 / andnps xmm2,xmm0 / orps xmm2,xmm1
        //   -> movaps xmm2,xmm0 (0F 28 D0) + NOPs
        constexpr std::uint8_t kTpOrig2[] = {
            0x0F, 0x28, 0x0D, 0x1E, 0x54, 0xC6, 0x0D, 0x0F,
            0x28, 0xD1, 0x0F, 0xC2, 0xD0, 0x01, 0x0F, 0x5F,
            0x05, 0x20, 0x54, 0xC6, 0x0D, 0x0F, 0x54, 0xCA,
            0x0F, 0x55, 0xD0, 0x0F, 0x56, 0xD1};
        // #3 normal z, RVA 0x2766cd7 (+0x347), out xmm0:
        //   movaps xmm2,xmm1 / maxss xmm2,[-30M] /
        //   movss xmm3,[+30M] / movaps xmm0,xmm3 /
        //   cmpltss xmm0,xmm1 / movaps xmm1,xmm0 /
        //   andps xmm1,xmm2 / andnps xmm0,xmm3 / orps xmm0,xmm1
        //   -> movaps xmm0,xmm1 (0F 28 C1) + NOPs
        constexpr std::uint8_t kTpOrig3[] = {
            0x0F, 0x28, 0xD1, 0xF3, 0x0F, 0x5F, 0x15, 0xAE,
            0x53, 0xC6, 0x0D, 0xF3, 0x0F, 0x10, 0x1D, 0xAA,
            0x53, 0xC6, 0x0D, 0x0F, 0x28, 0xC3, 0xF3, 0x0F,
            0xC2, 0xC1, 0x01, 0x0F, 0x28, 0xC8, 0x0F, 0x55,
            0xCA, 0x0F, 0x54, 0xC3, 0x0F, 0x56, 0xC1};
        // #4 normal x,y pair, RVA 0x2766d42 (+0x3b2), out xmm3:
        //   movaps xmm1,[(+30M,+30M)] / movaps xmm3,xmm1 /
        //   cmpltps xmm3,xmm2 / maxps xmm2,[(-30M,-30M)] /
        //   andps xmm1,xmm3 / andnps xmm3,xmm2 / orps xmm3,xmm1
        //   -> movaps xmm3,xmm2 (0F 28 DA) + NOPs
        constexpr std::uint8_t kTpOrig4[] = {
            0x0F, 0x28, 0x0D, 0x57, 0x53, 0xC6, 0x0D, 0x0F,
            0x28, 0xD9, 0x0F, 0xC2, 0xDA, 0x01, 0x0F, 0x5F,
            0x15, 0x59, 0x53, 0xC6, 0x0D, 0x0F, 0x54, 0xCB,
            0x0F, 0x55, 0xDA, 0x0F, 0x56, 0xD9};

        struct TpSiteDef {
            std::ptrdiff_t      offset;
            const std::uint8_t* orig;
            std::size_t         len;
            std::uint8_t        head[4];  // replacement movaps
            std::size_t         headLen;
            const char*         label;
        };
        constexpr TpSiteDef kTpSites[] = {
            {0x2c2, kTpOrig1, sizeof(kTpOrig1),
             {0x41, 0x0F, 0x28, 0xDA}, 4, "clamp local z"},
            {0x2eb, kTpOrig2, sizeof(kTpOrig2),
             {0x0F, 0x28, 0xD0, 0x00}, 3, "clamp local x,y"},
            {0x347, kTpOrig3, sizeof(kTpOrig3),
             {0x0F, 0x28, 0xC1, 0x00}, 3, "clamp normal z"},
            {0x3b2, kTpOrig4, sizeof(kTpOrig4),
             {0x0F, 0x28, 0xDA, 0x00}, 3, "clamp normal x,y"},
        };
        static_assert(sizeof(kTpOrig1) == 41 && sizeof(kTpOrig2) == 30 &&
                      sizeof(kTpOrig3) == 39 && sizeof(kTpOrig4) == 30);

        // /tp execute gates (71 RVA 0xa694ab0). Lifting the
        // coordinate clamp alone was not enough: past
        // +/-30M the destination ChunkArea fails the
        // outOfWorld validity check (vtable+0xe8 on
        // [Dimension+0x1d8], je at +0x1669), and the
        // safe-teleport helper then reports the destination
        // chunks as unloaded (return 2 -> commands.tp.far,
        // je at +0x16c4). Both je instructions are NOPed;
        // the preceding test/cmp bytes are part of the
        // verified sequence. Return 1 (collision ->
        // safeTeleportFail) is left alone.
        constexpr std::uint8_t kTpGateOutOrig[] = {
            0x84, 0xC0, 0x0F, 0x84, 0x90, 0x01, 0x00, 0x00};
        constexpr std::uint8_t kTpGateOutPatched[] = {
            0x84, 0xC0, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
        constexpr std::uint8_t kTpGateFarOrig[] = {
            0x83, 0xF8, 0x02, 0x0F, 0x84, 0x0E, 0x01, 0x00,
            0x00};
        constexpr std::uint8_t kTpGateFarPatched[] = {
            0x83, 0xF8, 0x02, 0x90, 0x90, 0x90, 0x90, 0x90,
            0x90};

        bool g_tpPatched = false;

        bool setTpPatch(bool apply) {
            const auto& profile = game::profile();
            if (!profile.commandPositionGetPosition ||
                !profile.teleportCommandExec) {
                log::warn("TpNoLimit: このビルド ({}) では座標"
                          "クランプが未特定のため無効です "
                          "(1.26.71.01 のみ対応)",
                          profile.id);
                return false;
            }
            auto* base = static_cast<std::uint8_t*>(
                game::va(profile.commandPositionGetPosition));
            if (!base || !mem::inMainModule(base) ||
                !mem::isReadable(base, sizeof(kGetPositionSig)) ||
                std::memcmp(base, kGetPositionSig,
                            sizeof(kGetPositionSig)) != 0) {
                log::error("TpNoLimit: getPosition ({:p}) の入口"
                           "バイト列が一致しないためパッチしません",
                           static_cast<void*>(base));
                return false;
            }
            // Patched bytes: replacement movaps + NOP padding
            // to the original length.
            std::array<std::array<std::uint8_t, 41>, 4> patched{};
            std::array<PatchSite, 6> sites{};
            for (std::size_t i = 0; i < 4; ++i) {
                const TpSiteDef& def = kTpSites[i];
                std::memset(patched[i].data(), 0x90, def.len);
                std::memcpy(patched[i].data(), def.head, def.headLen);
                sites[i] = PatchSite{base + def.offset, def.orig,
                                     patched[i].data(), def.len,
                                     def.label};
            }
            auto* exec = static_cast<std::uint8_t*>(
                game::va(profile.teleportCommandExec));
            sites[4] = PatchSite{exec + 0x1667, kTpGateOutOrig,
                                 kTpGateOutPatched,
                                 sizeof(kTpGateOutOrig),
                                 "tp outOfWorld gate"};
            sites[5] = PatchSite{exec + 0x16c1, kTpGateFarOrig,
                                 kTpGateFarPatched,
                                 sizeof(kTpGateFarOrig),
                                 "tp far gate"};
            if (!applySites("TpNoLimit", sites.data(), sites.size(),
                            apply))
                return false;
            g_tpPatched = apply;
            return true;
        }

        // ------------------------------------------------ EffectNoLimit
        // /effect wrapper, 71 RVA 0xa718c50. The check:
        //   0xa718cf9  mov edx, [rdi+0x114]   ; amplifier
        //   0xa718cff  test edx, edx
        //   0xa718d01  js tooSmall
        //   0xa718d07  cmp edx, 0x100         ; imm32 @0xa718d09
        //   0xa718d0d  jb ok                  ; < 256 passes
        // Only the imm32 is rewritten (0x100 -> 0x10000, so
        // 0..65535 passes); the surrounding 16 + 6 context
        // bytes are verified before every write. The tooBig
        // message still says max 255 -- cosmetic only.
        constexpr std::uint8_t kEffectPrefix[] = {
            0x8B, 0x97, 0x14, 0x01, 0x00, 0x00, 0x85, 0xD2,
            0x0F, 0x88, 0x2B, 0x01, 0x00, 0x00, 0x81, 0xFA};
        constexpr std::uint8_t kEffectSuffix[] = {
            0x0F, 0x82, 0xEF, 0x01, 0x00, 0x00};
        constexpr std::uint8_t kEffectOrigImm[] = {0x00, 0x01, 0x00, 0x00};
        constexpr std::uint8_t kEffectPatchedImm[] = {0x00, 0x00, 0x01, 0x00};

        bool g_effectPatched = false;

        bool setEffectPatch(bool apply) {
            const auto& profile = game::profile();
            if (!profile.effectAmplifierLimitImm) {
                log::warn("EffectNoLimit: このビルド ({}) では"
                          "amplifier上限チェックが未特定のため"
                          "無効です (1.26.71.01 のみ対応)",
                          profile.id);
                return false;
            }
            auto* imm = static_cast<std::uint8_t*>(
                game::va(profile.effectAmplifierLimitImm));
            if (!imm || !mem::inMainModule(imm) ||
                !mem::isReadable(imm - sizeof(kEffectPrefix),
                                 sizeof(kEffectPrefix) + 4 +
                                     sizeof(kEffectSuffix)) ||
                std::memcmp(imm - sizeof(kEffectPrefix), kEffectPrefix,
                            sizeof(kEffectPrefix)) != 0 ||
                std::memcmp(imm + 4, kEffectSuffix,
                            sizeof(kEffectSuffix)) != 0) {
                log::error("EffectNoLimit: amplifier上限チェック "
                           "({:p}) の文脈バイト列が一致しないため"
                           "パッチしません",
                           static_cast<void*>(imm));
                return false;
            }
            const PatchSite site{imm, kEffectOrigImm, kEffectPatchedImm,
                                 4, "amplifier imm32"};
            if (!applySites("EffectNoLimit", &site, 1, apply))
                return false;
            g_effectPatched = apply;
            return true;
        }

    } // namespace

    TpNoLimit::TpNoLimit()
        : IModule("TpNoLimit", Category::World,
                  "コマンド座標の±30,000,000クランプを解除します。"
                  "共有関数のため/tpだけでなくfill/setblock/"
                  "summon/execute positioned等、座標を使う全"
                  "コマンドに効きます。/tpのoutOfWorld/far判定も"
                  "解除しますが、チャンク生成の限界は残る場合があります。"
                  "遠方座標はfloat精度低下・保存破損の恐れが"
                  "あるため捨てワールド推奨。リモートマルチでは"
                  "サーバー側に効きません。1.26.71.01のみ対応"
                  "(他版では自動OFF)。") {}

    TpNoLimit::~TpNoLimit() {
        if (g_tpPatched) setTpPatch(false);
    }

    void TpNoLimit::onEnable() {
        if (!setTpPatch(true)) {
            log::warn("TpNoLimit: 使えないため自動でOFFにします");
            setEnabled(false);
            return;
        }
        log::info("TpNoLimit: ON (座標クランプ4箇所+outOfWorld/farゲートを解除しました)");
    }

    void TpNoLimit::onDisable() {
        if (g_tpPatched && setTpPatch(false))
            log::info("TpNoLimit: OFF (座標クランプを復元しました)");
    }

    EffectNoLimit::EffectNoLimit()
        : IModule("EffectNoLimit", Category::World,
                  "/effectのamplifier上限255を65535まで緩めます"
                  "(通常/infinite両方)。内部・通信はint32ですが"
                  "NBT保存はByteのため、保存→再読込で256以上は"
                  "mod256に化けます(例: 300→44、256→0)。"
                  "巨大値は効果計算を壊す恐れがあります。"
                  "リモートマルチではサーバー側に効きません。"
                  "1.26.71.01のみ対応(他版では自動OFF)。") {}

    EffectNoLimit::~EffectNoLimit() {
        if (g_effectPatched) setEffectPatch(false);
    }

    void EffectNoLimit::onEnable() {
        if (!setEffectPatch(true)) {
            log::warn("EffectNoLimit: 使えないため自動でOFFにします");
            setEnabled(false);
            return;
        }
        log::info("EffectNoLimit: ON (amplifier上限を65535に"
                  "緩めました)");
    }

    void EffectNoLimit::onDisable() {
        if (g_effectPatched && setEffectPatch(false))
            log::info("EffectNoLimit: OFF (amplifier上限255を"
                      "復元しました)");
    }

} // namespace mc::modules
