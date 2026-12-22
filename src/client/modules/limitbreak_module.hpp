#pragma once
//
// Moonlit Client - TpNoLimit / EffectNoLimit modules (World)
// ----------------------------------------------------------
// Byte-patch modules that lift two vanilla command limits.
// Both are default OFF and pinned on 1.26.70.3 / 1.26.71.01 /
// Preview 1.27.0.22 / Education 1.26.34.0 (on every other
// build the profile fields are 0 and the modules auto-OFF),
// and both restore the original bytes on OFF / eject. Every
// site is verified before any write: opcode bytes must match
// exactly (RIP-relative / branch displacements are masked,
// but the clamp constants they point at are verified to be
// -/+30,000,000), otherwise nothing is patched. The original
// bytes are captured at apply time and restored exactly.
//
// TpNoLimit: CommandPosition::getPosition equivalent
// (70 RVA 0x2741970, 71 RVA 0x2766990, Preview RVA
// 0x80ba0c0, Education RVA 0x60662c0) clamps every resolved
// command position to +/-30,000,000 on all axes (y included)
// after relative / local (^) offsets are applied. The clamp
// sequences -- four packed ones on 70/71/Preview (local path
// +0x2c2 / +0x2eb, normal path +0x347 / +0x3b2, identical
// code and offsets on all three), six scalar per-axis ones
// on Education -- are replaced by a single movaps + NOP
// padding, so the resolved Vec3 passes through unclamped.
// This function is shared by every command that takes a
// position (56 callsites / 27 functions on 71: /tp, /fill,
// /setblock, /summon, /execute positioned, ...), so the
// module lifts the clamp for all of them, not just /tp. The
// /tp outOfWorld chunk check and the far (chunk-not-loaded)
// check in the /tp execute function are NOPed too (gate
// offsets in the profile); whether far coordinates actually
// teleport / generate terrain is untested. Float32
// precision, BlockPos int32 range and save validity all
// degrade far out -- throwaway worlds only.
// Findings: findings-tp-coordinate-limit.md /
// findings-tp-outofworld-far-gates.md /
// findings-tp-effect-preview-education.md.
//
// EffectNoLimit: the /effect execution wrapper rejects
// amplifier >= 256 with `cmp edx, 0x100 / jb` (same shape on
// all four builds; imm32 RVA 70 0xa6f2b89, 71 0xa718d09,
// Preview 0xa6117a9, Education 0x757e50d). The imm32 is
// rewritten 0x100 -> 0x10000, raising the accepted range
// to 0..65535 (the negative check before it stays). This
// covers both the normal and infinite overloads (the check
// runs before the mode branch). MobEffectInstance, merging
// and the network packet all carry amplifier as int32, but
// NBT save/load uses a ByteTag: after a world save/reload
// an amplifier >= 256 wraps mod 256 (300 -> 44, 256 -> 0).
// 65535 is a deliberately safe cap instead of full removal
// (amplifier+1 overflow / inf attribute values beyond it).
// Findings: findings-effect-level-limit.md.
//
// Both commands run server-side: in a local world the
// integrated server is this process, so the patches apply;
// on a remote server they do nothing.
//
#include "module.hpp"

namespace mc::modules {

    class TpNoLimit : public IModule {
    public:
        TpNoLimit();
        ~TpNoLimit() override;

        void onEnable() override;
        void onDisable() override;
    };

    class EffectNoLimit : public IModule {
    public:
        EffectNoLimit();
        ~EffectNoLimit() override;

        void onEnable() override;
        void onDisable() override;
    };

} // namespace mc::modules
