//
// Moonlit Client - TpNoLimit / EffectNoLimit modules (World)
//
#include "limitbreak_module.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>

#include "../../core/hooks.hpp"
#include "../../core/log.hpp"
#include "../../core/memory.hpp"
#include "../game_profile.hpp"

namespace mc::modules {
    namespace {

        // One verified byte-patch site. The original bytes are
        // captured from the live image at apply time (after the
        // masked pattern + semantic checks below pass), because
        // RIP-relative displacements / branch offsets differ per
        // build; restore writes the captured bytes back exactly.
        // Anything that does not match the expected pattern
        // (wrong build, another patcher, corruption) refuses the
        // whole operation before a single byte is written.
        struct PatchSite {
            std::uint8_t*                 addr{nullptr};
            std::size_t                   len{0};
            std::array<std::uint8_t, 41>  orig{};
            std::array<std::uint8_t, 41>  patched{};
            const char*                   label{""};
        };

        // Masked byte comparison: mask byte 0xFF = must match,
        // 0x00 = displacement byte, any value accepted here (the
        // displacement target is verified separately where it
        // matters, e.g. the +/-30M clamp constants).
        bool matchMasked(const std::uint8_t* addr,
                         const std::uint8_t* pattern,
                         const std::uint8_t* mask, std::size_t len) {
            if (!addr || !mem::inMainModule(addr) ||
                !mem::isReadable(addr, len))
                return false;
            for (std::size_t i = 0; i < len; ++i) {
                if (mask[i] && addr[i] != pattern[i]) return false;
            }
            return true;
        }

        // Writes every site to the patched (apply=true) or
        // captured-original (apply=false) bytes. All sites are
        // verified to be in the expected starting state first,
        // so a mismatch anywhere patches nothing. If a write
        // fails part-way through an apply, the sites already
        // written are rolled back to the original bytes (best
        // effort) so the game is never left with a half-lifted
        // clamp.
        bool applySites(const char* moduleName,
                        const PatchSite* sites, std::size_t count,
                        bool apply) {
            for (std::size_t i = 0; i < count; ++i) {
                const PatchSite& s = sites[i];
                const std::uint8_t* from =
                    apply ? s.orig.data() : s.patched.data();
                if (!s.addr || !mem::inMainModule(s.addr) ||
                    !mem::isReadable(s.addr, s.len) ||
                    std::memcmp(s.addr, from, s.len) != 0) {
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
                const std::uint8_t* want =
                    apply ? s.patched.data() : s.orig.data();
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
                            hook::patchBytes(r.addr, r.orig.data(),
                                             r.len);
                        }
                    }
                    return false;
                }
                ++done;
            }
            return true;
        }

        // A clamp site definition: pattern/mask for the original
        // sequence (mask 0 over RIP-relative disp32s), the
        // replacement movaps head (rest is NOP padding), and the
        // disp32 slots whose targets must hold the +/-30M
        // constants (dispOffset/endOffset within the sequence;
        // pair = two identical floats, the x,y vector form).
        struct ClampSiteDef {
            std::ptrdiff_t      offset;
            const std::uint8_t* pattern;
            const std::uint8_t* mask;
            std::size_t         len;
            std::uint8_t        head[4];
            std::size_t         headLen;
            const char*         label;
            struct ConstRef {
                std::size_t dispOffset;
                std::size_t endOffset;
                float       value;
                bool        pair;
            } constRefs[2];
            std::size_t constRefCount;
        };

        // Verifies the RIP-relative constant(s) a clamp sequence
        // reads really are +/-30,000,000, so a masked disp32 can
        // never silently point at some other clamp.
        bool verifyConstRefs(std::uint8_t* siteAddr,
                             const ClampSiteDef& def) {
            for (std::size_t i = 0; i < def.constRefCount; ++i) {
                const auto& ref = def.constRefs[i];
                std::int32_t disp = 0;
                std::memcpy(&disp, siteAddr + ref.dispOffset, 4);
                auto* target = siteAddr + ref.endOffset + disp;
                const std::size_t need = ref.pair ? 8 : 4;
                if (!mem::inMainModule(target) ||
                    !mem::isReadable(target, need))
                    return false;
                float v0 = 0.0f, v1 = 0.0f;
                std::memcpy(&v0, target, 4);
                if (v0 != ref.value) return false;
                if (ref.pair) {
                    std::memcpy(&v1, target + 4, 4);
                    if (v1 != ref.value) return false;
                }
            }
            return true;
        }

        // ------------------------------------------------ TpNoLimit
        // CommandPosition::getPosition equivalent. Entry
        // signature (verification only; the sub rsp imm8 differs
        // on Education: 0xe8 vs 0xf8, hence the mask).
        //   70 RVA 0x2741970 / 71 RVA 0x2766990 /
        //   Preview RVA 0x80ba0c0 / Education RVA 0x60662c0
        constexpr std::uint8_t kGetPositionSig[] = {
            0x41, 0x57, 0x41, 0x56, 0x41, 0x55, 0x41, 0x54,
            0x56, 0x57, 0x55, 0x53, 0x48, 0x81, 0xEC, 0xF8,
            0x00, 0x00, 0x00};
        constexpr std::uint8_t kGetPositionSigMask[] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
            0xFF, 0xFF, 0xFF};

        // Packed clamp form (70 / 71 / Preview, profile
        // tpClampKind 1): identical code and offsets on all
        // three, only the disp32s to the .rdata constants move.
        // Each sequence computes min(max(v, -30M), +30M) into
        // its output register; the replacement is one movaps of
        // the unclamped input into that register + NOP padding.
        // Only the output register is read afterwards (verified
        // in the findings), so the dead temporaries the clamp
        // used are safe to skip.
        //
        // #1 local (^) z (+0x2c2), out xmm3:
        //   movaps xmm10,xmm12 / maxss xmm1,[.rdata -30M] /
        //   movss xmm2,[+30M] / movaps xmm3,xmm11 /
        //   cmpltss xmm3,xmm10 / movaps xmm4,xmm3 /
        //   andps xmm4,xmm1 / andnps xmm3,xmm10 / orps xmm3,xmm4
        //   -> movaps xmm3,xmm10 (41 0F 28 DA) + NOPs
        constexpr std::uint8_t kTpPacked1[] = {
            0x41, 0x0F, 0x28, 0xCA, 0xF3, 0x0F, 0x5F, 0x0D,
            0x00, 0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x15,
            0x00, 0x00, 0x00, 0x00, 0x0F, 0x28, 0xDA, 0xF3,
            0x41, 0x0F, 0xC2, 0xDA, 0x01, 0x0F, 0x28, 0xE3,
            0x0F, 0x55, 0xE1, 0x0F, 0x54, 0xDA, 0x0F, 0x56,
            0xDC};
        constexpr std::uint8_t kTpPacked1Mask[] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
            0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF};
        // #2 local (^) x,y pair (+0x2eb), out xmm2:
        //   movaps xmm1,[.rdata (+30M,+30M)] / movaps xmm2,xmm1 /
        //   cmpltps xmm2,xmm0 / maxps xmm0,[(-30M,-30M)] /
        //   andps xmm1,xmm2 / andnps xmm2,xmm0 / orps xmm2,xmm1
        //   -> movaps xmm2,xmm0 (0F 28 D0) + NOPs
        constexpr std::uint8_t kTpPacked2[] = {
            0x0F, 0x28, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x0F,
            0x28, 0xD1, 0x0F, 0xC2, 0xD0, 0x01, 0x0F, 0x5F,
            0x05, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x54, 0xCA,
            0x0F, 0x55, 0xD0, 0x0F, 0x56, 0xD1};
        constexpr std::uint8_t kTpPacked2Mask[] = {
            0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        // #3 normal z (+0x347), out xmm0:
        //   movaps xmm2,xmm1 / maxss xmm2,[-30M] /
        //   movss xmm3,[+30M] / movaps xmm0,xmm3 /
        //   cmpltss xmm0,xmm1 / movaps xmm1,xmm0 /
        //   andps xmm1,xmm2 / andnps xmm0,xmm3 / orps xmm0,xmm1
        //   -> movaps xmm0,xmm1 (0F 28 C1) + NOPs
        constexpr std::uint8_t kTpPacked3[] = {
            0x0F, 0x28, 0xD1, 0xF3, 0x0F, 0x5F, 0x15, 0x00,
            0x00, 0x00, 0x00, 0xF3, 0x0F, 0x10, 0x1D, 0x00,
            0x00, 0x00, 0x00, 0x0F, 0x28, 0xC3, 0xF3, 0x0F,
            0xC2, 0xC1, 0x01, 0x0F, 0x28, 0xC8, 0x0F, 0x55,
            0xCA, 0x0F, 0x54, 0xC3, 0x0F, 0x56, 0xC1};
        constexpr std::uint8_t kTpPacked3Mask[] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
            0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0x00,
            0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        // #4 normal x,y pair (+0x3b2), out xmm3:
        //   movaps xmm1,[(+30M,+30M)] / movaps xmm3,xmm1 /
        //   cmpltps xmm3,xmm2 / maxps xmm2,[(-30M,-30M)] /
        //   andps xmm1,xmm3 / andnps xmm3,xmm2 / orps xmm3,xmm1
        //   -> movaps xmm3,xmm2 (0F 28 DA) + NOPs
        constexpr std::uint8_t kTpPacked4[] = {
            0x0F, 0x28, 0x0D, 0x00, 0x00, 0x00, 0x00, 0x0F,
            0x28, 0xD9, 0x0F, 0xC2, 0xDA, 0x01, 0x0F, 0x5F,
            0x15, 0x00, 0x00, 0x00, 0x00, 0x0F, 0x54, 0xCB,
            0x0F, 0x55, 0xDA, 0x0F, 0x56, 0xD9};
        constexpr std::uint8_t kTpPacked4Mask[] = {
            0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
        constexpr ClampSiteDef kTpPackedSites[] = {
            {0x2c2, kTpPacked1, kTpPacked1Mask, sizeof(kTpPacked1),
             {0x41, 0x0F, 0x28, 0xDA}, 4, "clamp local z",
             {{8, 12, -30000000.0f, false},
              {16, 20, 30000000.0f, false}}, 2},
            {0x2eb, kTpPacked2, kTpPacked2Mask, sizeof(kTpPacked2),
             {0x0F, 0x28, 0xD0, 0x00}, 3, "clamp local x,y",
             {{3, 7, 30000000.0f, true},
              {17, 21, -30000000.0f, true}}, 2},
            {0x347, kTpPacked3, kTpPacked3Mask, sizeof(kTpPacked3),
             {0x0F, 0x28, 0xC1, 0x00}, 3, "clamp normal z",
             {{7, 11, -30000000.0f, false},
              {15, 19, 30000000.0f, false}}, 2},
            {0x3b2, kTpPacked4, kTpPacked4Mask, sizeof(kTpPacked4),
             {0x0F, 0x28, 0xDA, 0x00}, 3, "clamp normal x,y",
             {{3, 7, 30000000.0f, true},
              {17, 21, -30000000.0f, true}}, 2},
        };
        static_assert(sizeof(kTpPacked1) == 41 &&
                      sizeof(kTpPacked2) == 30 &&
                      sizeof(kTpPacked3) == 39 &&
                      sizeof(kTpPacked4) == 30);

        // Scalar clamp form (Education, profile tpClampKind 2):
        // the older codegen clamps each axis separately, six
        // sequences (local z/y/x, then normal z/y/x), with the
        // -30M/+30M constants preloaded into xmm1/xmm2 (local,
        // movss at +0x2af/+0x2b7) and xmm4/xmm5 (normal, at
        // +0x384/+0x38c) -- verified separately below. Each
        // sequence is movaps out,+30M / cmpltss out,val /
        // maxss val,-30M / movaps tmp,out / andnps tmp,val /
        // andps out,+30M / orps out,tmp, replaced by
        // movaps out,val + NOPs. The value/constant/tmp
        // registers are dead after the stores that follow.
        constexpr std::uint8_t kTpScalar1[] = {  // local z, xmm7 -> xmm0
            0x0F, 0x28, 0xC2, 0xF3, 0x0F, 0xC2, 0xC7, 0x01,
            0xF3, 0x0F, 0x5F, 0xF9, 0x0F, 0x28, 0xD8, 0x0F,
            0x55, 0xDF, 0x0F, 0x54, 0xC2, 0x0F, 0x56, 0xC3};
        constexpr std::uint8_t kTpScalar2[] = {  // local y, xmm6 -> xmm3
            0x0F, 0x28, 0xDA, 0xF3, 0x0F, 0xC2, 0xDE, 0x01,
            0xF3, 0x0F, 0x5F, 0xF1, 0x0F, 0x28, 0xE3, 0x0F,
            0x55, 0xE6, 0x0F, 0x54, 0xDA, 0x0F, 0x56, 0xDC};
        constexpr std::uint8_t kTpScalar3[] = {  // local x, xmm9 -> xmm4
            0x0F, 0x28, 0xE2, 0xF3, 0x41, 0x0F, 0xC2, 0xE1,
            0x01, 0xF3, 0x44, 0x0F, 0x5F, 0xC9, 0x0F, 0x28,
            0xCC, 0x41, 0x0F, 0x55, 0xC9, 0x0F, 0x54, 0xE2,
            0x0F, 0x56, 0xE1};
        constexpr std::uint8_t kTpScalar4[] = {  // normal z, xmm3 -> xmm2
            0x0F, 0x28, 0xD5, 0xF3, 0x0F, 0xC2, 0xD3, 0x01,
            0xF3, 0x0F, 0x5F, 0xDC, 0x0F, 0x28, 0xF2, 0x0F,
            0x55, 0xF3, 0x0F, 0x54, 0xD5, 0x0F, 0x56, 0xD6};
        constexpr std::uint8_t kTpScalar5[] = {  // normal y, xmm1 -> xmm3
            0x0F, 0x28, 0xDD, 0xF3, 0x0F, 0xC2, 0xD9, 0x01,
            0xF3, 0x0F, 0x5F, 0xCC, 0x0F, 0x28, 0xF3, 0x0F,
            0x55, 0xF1, 0x0F, 0x54, 0xDD, 0x0F, 0x56, 0xDE};
        constexpr std::uint8_t kTpScalar6[] = {  // normal x, xmm0 -> xmm1
            0x0F, 0x28, 0xCD, 0xF3, 0x0F, 0xC2, 0xC8, 0x01,
            0xF3, 0x0F, 0x5F, 0xC4, 0x0F, 0x28, 0xE1, 0x0F,
            0x55, 0xE0, 0x0F, 0x54, 0xCD, 0x0F, 0x56, 0xCC};
        // Exact-match mask (no displacements in the sequences).
        constexpr std::uint8_t kExactMask[] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0xFF};
        constexpr ClampSiteDef kTpScalarSites[] = {
            {0x2bf, kTpScalar1, kExactMask, sizeof(kTpScalar1),
             {0x0F, 0x28, 0xC7, 0x00}, 3, "clamp local z",
             {{0, 0, 0.0f, false}, {0, 0, 0.0f, false}}, 0},
            {0x2d7, kTpScalar2, kExactMask, sizeof(kTpScalar2),
             {0x0F, 0x28, 0xDE, 0x00}, 3, "clamp local y",
             {{0, 0, 0.0f, false}, {0, 0, 0.0f, false}}, 0},
            {0x2ef, kTpScalar3, kExactMask, sizeof(kTpScalar3),
             {0x41, 0x0F, 0x28, 0xE1}, 4, "clamp local x",
             {{0, 0, 0.0f, false}, {0, 0, 0.0f, false}}, 0},
            {0x394, kTpScalar4, kExactMask, sizeof(kTpScalar4),
             {0x0F, 0x28, 0xD3, 0x00}, 3, "clamp normal z",
             {{0, 0, 0.0f, false}, {0, 0, 0.0f, false}}, 0},
            {0x3ac, kTpScalar5, kExactMask, sizeof(kTpScalar5),
             {0x0F, 0x28, 0xD9, 0x00}, 3, "clamp normal y",
             {{0, 0, 0.0f, false}, {0, 0, 0.0f, false}}, 0},
            {0x3c4, kTpScalar6, kExactMask, sizeof(kTpScalar6),
             {0x0F, 0x28, 0xC8, 0x00}, 3, "clamp normal x",
             {{0, 0, 0.0f, false}, {0, 0, 0.0f, false}}, 0},
        };
        static_assert(sizeof(kTpScalar1) == 24 &&
                      sizeof(kTpScalar3) == 27);

        // Education constant preloads (movss xmmN,[rip+disp32]):
        // opcode bytes verified with the disp32 masked, target
        // float verified to be -/+30M.
        bool verifyEduClampConstants(std::uint8_t* base) {
            struct Load {
                std::ptrdiff_t offset;
                std::uint8_t   modrm;
                float          value;
            };
            constexpr Load kLoads[] = {
                {0x2af, 0x0D, -30000000.0f},  // movss xmm1,[-30M]
                {0x2b7, 0x15, 30000000.0f},   // movss xmm2,[+30M]
                {0x384, 0x25, -30000000.0f},  // movss xmm4,[-30M]
                {0x38c, 0x2D, 30000000.0f},   // movss xmm5,[+30M]
            };
            for (const Load& load : kLoads) {
                std::uint8_t* at = base + load.offset;
                const std::uint8_t pattern[] = {0xF3, 0x0F, 0x10,
                                                load.modrm};
                const std::uint8_t mask[] = {0xFF, 0xFF, 0xFF, 0xFF};
                if (!matchMasked(at, pattern, mask, sizeof(pattern)) ||
                    !mem::isReadable(at, 8))
                    return false;
                std::int32_t disp = 0;
                std::memcpy(&disp, at + 4, 4);
                auto* target = at + 8 + disp;
                if (!mem::inMainModule(target) ||
                    !mem::isReadable(target, 4))
                    return false;
                float v = 0.0f;
                std::memcpy(&v, target, 4);
                if (v != load.value) return false;
            }
            return true;
        }

        // /tp execute gates. Lifting the coordinate clamp alone
        // was not enough: past +/-30M the destination ChunkArea
        // fails the outOfWorld validity check ([Dimension+0x1d8]
        // vtable call, test al,al; je), and the safe-teleport
        // helper then reports the destination chunks as unloaded
        // (return 2 -> commands.tp.far, cmp eax,2; je). Both je
        // instructions are NOPed; the preceding test/cmp bytes
        // are part of the verified sequence and the je disp32 is
        // masked (it moves per build). Return 1 (collision ->
        // safeTeleportFail) is left alone. Gate offsets are in
        // the profile (tpGateOutOffset / tpGateFarOffset):
        //   70/71 exec+0x1667/+0x16c1, Preview +0x1657/+0x16ac,
        //   Education +0x1493/+0x14ea.
        constexpr std::uint8_t kTpGateOutPattern[] = {
            0x84, 0xC0, 0x0F, 0x84, 0x00, 0x00, 0x00, 0x00};
        constexpr std::uint8_t kTpGateOutMask[] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
        constexpr std::uint8_t kTpGateOutPatched[] = {
            0x84, 0xC0, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90};
        constexpr std::uint8_t kTpGateFarPattern[] = {
            0x83, 0xF8, 0x02, 0x0F, 0x84, 0x00, 0x00, 0x00,
            0x00};
        constexpr std::uint8_t kTpGateFarMask[] = {
            0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00,
            0x00};
        constexpr std::uint8_t kTpGateFarPatched[] = {
            0x83, 0xF8, 0x02, 0x90, 0x90, 0x90, 0x90, 0x90,
            0x90};

        bool g_tpPatched = false;
        std::array<PatchSite, 8> g_tpSites{};
        std::size_t g_tpSiteCount = 0;

        bool setTpPatch(bool apply) {
            if (!apply) {
                if (!g_tpPatched) return true;
                if (!applySites("TpNoLimit", g_tpSites.data(),
                                g_tpSiteCount, false))
                    return false;
                g_tpPatched = false;
                g_tpSiteCount = 0;
                return true;
            }
            const auto& profile = game::profile();
            const ClampSiteDef* defs = nullptr;
            std::size_t defCount = 0;
            if (profile.tpClampKind == 1) {
                defs = kTpPackedSites;
                defCount = std::size(kTpPackedSites);
            } else if (profile.tpClampKind == 2) {
                defs = kTpScalarSites;
                defCount = std::size(kTpScalarSites);
            }
            if (!profile.commandPositionGetPosition ||
                !profile.teleportCommandExec || !defs ||
                !profile.tpGateOutOffset || !profile.tpGateFarOffset) {
                log::warn("TpNoLimit: このビルド ({}) では座標"
                          "クランプが未特定のため無効です",
                          profile.id);
                return false;
            }
            auto* base = static_cast<std::uint8_t*>(
                game::va(profile.commandPositionGetPosition));
            if (!matchMasked(base, kGetPositionSig,
                             kGetPositionSigMask,
                             sizeof(kGetPositionSig)) ||
                (profile.tpClampKind == 2 &&
                 !verifyEduClampConstants(base))) {
                log::error("TpNoLimit: getPosition ({:p}) の入口"
                           "バイト列が一致しないためパッチしません",
                           static_cast<void*>(base));
                return false;
            }
            auto* exec = static_cast<std::uint8_t*>(
                game::va(profile.teleportCommandExec));
            std::array<PatchSite, 8> sites{};
            std::size_t count = 0;
            for (std::size_t i = 0; i < defCount; ++i) {
                const ClampSiteDef& def = defs[i];
                std::uint8_t* addr = base + def.offset;
                if (!matchMasked(addr, def.pattern, def.mask,
                                 def.len) ||
                    !verifyConstRefs(addr, def)) {
                    log::error("TpNoLimit: {} のバイト列が想定と"
                               "一致しないためパッチしません ({:p})",
                               def.label,
                               static_cast<void*>(addr));
                    return false;
                }
                PatchSite& site = sites[count++];
                site.addr = addr;
                site.len = def.len;
                site.label = def.label;
                std::memcpy(site.orig.data(), addr, def.len);
                std::memset(site.patched.data(), 0x90, def.len);
                std::memcpy(site.patched.data(), def.head,
                            def.headLen);
            }
            struct GateDef {
                std::ptrdiff_t      offset;
                const std::uint8_t* pattern;
                const std::uint8_t* mask;
                const std::uint8_t* patched;
                std::size_t         len;
                const char*         label;
            };
            const GateDef gates[] = {
                {profile.tpGateOutOffset, kTpGateOutPattern,
                 kTpGateOutMask, kTpGateOutPatched,
                 sizeof(kTpGateOutPattern), "tp outOfWorld gate"},
                {profile.tpGateFarOffset, kTpGateFarPattern,
                 kTpGateFarMask, kTpGateFarPatched,
                 sizeof(kTpGateFarPattern), "tp far gate"},
            };
            for (const GateDef& gate : gates) {
                std::uint8_t* addr = exec + gate.offset;
                if (!matchMasked(addr, gate.pattern, gate.mask,
                                 gate.len)) {
                    log::error("TpNoLimit: {} のバイト列が想定と"
                               "一致しないためパッチしません ({:p})",
                               gate.label,
                               static_cast<void*>(addr));
                    return false;
                }
                PatchSite& site = sites[count++];
                site.addr = addr;
                site.len = gate.len;
                site.label = gate.label;
                std::memcpy(site.orig.data(), addr, gate.len);
                std::memcpy(site.patched.data(), gate.patched,
                            gate.len);
            }
            if (!applySites("TpNoLimit", sites.data(), count, true))
                return false;
            g_tpSites = sites;
            g_tpSiteCount = count;
            g_tpPatched = true;
            return true;
        }

        // ------------------------------------------------ EffectNoLimit
        // /effect wrapper check (all four builds, same shape;
        // amplifier field offset and branch displacements move:
        // +0x114 on 70/71/Preview, +0xfc on Education):
        //   mov edx, [rdi+amplifier]
        //   test edx, edx
        //   js tooSmall
        //   cmp edx, 0x100         ; imm32 = profile pin
        //   jb ok                  ; < 256 passes
        // Only the imm32 is rewritten (0x100 -> 0x10000, so
        // 0..65535 passes); the surrounding 16 + 6 context
        // bytes are verified (disp bytes masked) before every
        // write. The tooBig message still says max 255 --
        // cosmetic only.
        //   imm RVA: 70 0xa6f2b89 / 71 0xa718d09 /
        //            Preview 0xa6117a9 / Education 0x757e50d
        constexpr std::uint8_t kEffectPrefix[] = {
            0x8B, 0x97, 0x00, 0x00, 0x00, 0x00, 0x85, 0xD2,
            0x0F, 0x88, 0x00, 0x00, 0x00, 0x00, 0x81, 0xFA};
        constexpr std::uint8_t kEffectPrefixMask[] = {
            0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
            0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF};
        constexpr std::uint8_t kEffectSuffix[] = {
            0x0F, 0x82, 0x00, 0x00, 0x00, 0x00};
        constexpr std::uint8_t kEffectSuffixMask[] = {
            0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00};
        constexpr std::uint8_t kEffectOrigImm[] = {0x00, 0x01, 0x00, 0x00};
        constexpr std::uint8_t kEffectPatchedImm[] = {0x00, 0x00, 0x01, 0x00};

        bool g_effectPatched = false;
        PatchSite g_effectSite{};

        bool setEffectPatch(bool apply) {
            if (!apply) {
                if (!g_effectPatched) return true;
                if (!applySites("EffectNoLimit", &g_effectSite, 1,
                                false))
                    return false;
                g_effectPatched = false;
                return true;
            }
            const auto& profile = game::profile();
            if (!profile.effectAmplifierLimitImm) {
                log::warn("EffectNoLimit: このビルド ({}) では"
                          "amplifier上限チェックが未特定のため"
                          "無効です",
                          profile.id);
                return false;
            }
            auto* imm = static_cast<std::uint8_t*>(
                game::va(profile.effectAmplifierLimitImm));
            if (!imm || !mem::inMainModule(imm) ||
                !matchMasked(imm - sizeof(kEffectPrefix),
                             kEffectPrefix, kEffectPrefixMask,
                             sizeof(kEffectPrefix)) ||
                !matchMasked(imm + 4, kEffectSuffix,
                             kEffectSuffixMask,
                             sizeof(kEffectSuffix))) {
                log::error("EffectNoLimit: amplifier上限チェック "
                           "({:p}) の文脈バイト列が一致しないため"
                           "パッチしません",
                           static_cast<void*>(imm));
                return false;
            }
            PatchSite site{};
            site.addr = imm;
            site.len = 4;
            site.label = "amplifier imm32";
            std::memcpy(site.orig.data(), kEffectOrigImm, 4);
            std::memcpy(site.patched.data(), kEffectPatchedImm, 4);
            if (!applySites("EffectNoLimit", &site, 1, true))
                return false;
            g_effectSite = site;
            g_effectPatched = true;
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
                  "サーバー側に効きません。対応: 1.26.70.3/"
                  "1.26.71.01/Preview 1.27.0.22/Education "
                  "1.26.34.0(他版では自動OFF)。") {}

    TpNoLimit::~TpNoLimit() {
        if (g_tpPatched) setTpPatch(false);
    }

    void TpNoLimit::onEnable() {
        if (!setTpPatch(true)) {
            log::warn("TpNoLimit: 使えないため自動でOFFにします");
            setEnabled(false);
            return;
        }
        log::info("TpNoLimit: ON (座標クランプ{}箇所+outOfWorld/farゲートを解除しました)",
                  g_tpSiteCount - 2);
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
                  "対応: 1.26.70.3/1.26.71.01/Preview "
                  "1.27.0.22/Education 1.26.34.0(他版では自動OFF)。") {}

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
