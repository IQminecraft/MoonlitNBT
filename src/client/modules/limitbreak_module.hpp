#pragma once
//
// Moonlit Client - TpNoLimit / EffectNoLimit modules (World)
// ----------------------------------------------------------
// Byte-patch modules that lift two vanilla command limits.
// Both are default OFF, 1.26.71.01 only (the profile pins the
// addresses only there; on every other build the profile
// fields are 0 and the modules auto-OFF), and both restore
// the original bytes on OFF / eject. Every site is verified
// byte-for-byte before any write: a site must hold either
// the original or the already-patched bytes, otherwise
// nothing is patched.
//
// TpNoLimit: CommandPosition::getPosition equivalent
// (71 RVA 0x2766990) clamps every resolved command position
// to +/-30,000,000 on all axes (y included) after relative /
// local (^) offsets are applied. The four clamp sequences
// (local path +0x2c2 / +0x2eb, normal path +0x347 / +0x3b2)
// are replaced by a single movaps + NOP padding, so the
// resolved Vec3 passes through unclamped. This function is
// shared by every command that takes a position (56
// callsites / 27 functions: /tp, /fill, /setblock, /summon,
// /execute positioned, ...), so the module lifts the clamp
// for all of them, not just /tp. The /tp outOfWorld chunk
// check and the far (chunk-not-loaded) check further
// downstream are NOT touched; whether far coordinates
// actually teleport / generate terrain is untested. Float32
// precision, BlockPos int32 range and save validity all
// degrade far out -- throwaway worlds only.
// Findings: findings-tp-coordinate-limit.md.
//
// EffectNoLimit: the /effect execution wrapper
// (71 RVA 0xa718c50) rejects amplifier >= 256 with
// `cmp edx, 0x100 / jb`. The imm32 at RVA 0xa718d09 is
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
