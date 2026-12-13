//
// Moonlit NBT Client - minimal x86-64 instruction length decoder
//
#include "x64len.hpp"

namespace mc::x64 {
    namespace {

        constexpr bool isLegacyPrefix(std::uint8_t b) noexcept {
            switch (b) {
            case 0xF0: case 0xF2: case 0xF3:            // lock, repne, rep
            case 0x2E: case 0x36: case 0x3E: case 0x26: // segment overrides
            case 0x64: case 0x65:
            case 0x66:                                   // operand-size
            case 0x67:                                   // address-size
                return true;
            default:
                return false;
            }
        }

        constexpr bool isRex(std::uint8_t b) noexcept {
            return b >= 0x40 && b <= 0x4F;
        }

        // ModRM present for these primary opcodes (the common ones).
        bool hasModRm1(std::uint8_t op) noexcept {
            // 0x00..0x3F: most have ModRM except a few ALU-imm forms.
            if (op <= 0x3F) {
                switch (op) {
                case 0x04: case 0x05: case 0x0C: case 0x0D:
                case 0x14: case 0x15: case 0x1C: case 0x1D:
                case 0x24: case 0x25: case 0x2C: case 0x2D:
                case 0x34: case 0x35: case 0x3C: case 0x3D:
                    return false;
                default:
                    return true;
                }
            }
            // 0x62..0x63 EVEX/BOUND-ish, 0x69/0x6B imul
            if (op >= 0x62 && op <= 0x63) return true;
            if (op == 0x69 || op == 0x6B) return true;
            // 0x80..0x8F (except 0x8D is lea which has ModRM too; 0x90..0x97 xchg)
            if (op >= 0x80 && op <= 0x8F) return true;
            // 0xC0..0xC1 shifts, 0xC6/0xC7 mov-imm, 0xD0..0xD3 shifts, 0xD8..0xDF x87
            if (op == 0xC0 || op == 0xC1) return true;
            if (op == 0xC6 || op == 0xC7) return true;
            if (op >= 0xD0 && op <= 0xD3) return true;
            if (op >= 0xD8 && op <= 0xDF) return true;
            // 0xF6/0xF7 group3, 0xFE/0xFF group5
            if (op == 0xF6 || op == 0xF7) return true;
            if (op == 0xFE || op == 0xFF) return true;
            return false;
        }

        // Immediate size for primary opcodes that carry one WITHOUT a ModRM.
        // Returns -1 when the opcode needs the ModRM form (or has no immediate).
        //
        // The operand-size and REX.W flags matter here:
        //   * `48 B8+rd` is `mov r64, imm64` (8 bytes, not 4) -- measuring it as
        //     4 cut a 10-byte instruction in half, which is the crash this
        //     decoder exists to avoid;
        //   * `66 B8+rd` / `66 68` / `66 05` use imm16;
        //   * `A0..A3` (moffs) carry an ADDRESS-sized displacement (8, or 4 with
        //     the 0x67 prefix).
        int immSize1(std::uint8_t op, bool operandSize16, bool rexW,
                     bool addressSize32) noexcept {
            switch (op) {
            case 0x04: case 0x0C: case 0x14: case 0x1C:
            case 0x24: case 0x2C: case 0x34: case 0x3C:   // AL, imm8
            case 0x6A:                                     // push imm8
            case 0xA8:                                     // test AL, imm8
            case 0xB0: case 0xB1: case 0xB2: case 0xB3:    // mov r8, imm8
            case 0xB4: case 0xB5: case 0xB6: case 0xB7:
            case 0xCD: case 0xE4: case 0xE5: case 0xE6: case 0xE7:
                return 1;
            case 0x05: case 0x0D: case 0x15: case 0x1D:
            case 0x25: case 0x2D: case 0x35: case 0x3D:   // eAX, imm32
            case 0xA9:                                     // test eAX, imm32
            case 0x68:                                     // push imm32
                return operandSize16 ? 2 : 4;
            case 0xB8: case 0xB9: case 0xBA: case 0xBB:    // mov r32/64, imm
            case 0xBC: case 0xBD: case 0xBE: case 0xBF:
                return rexW ? 8 : (operandSize16 ? 2 : 4);
            case 0xA0: case 0xA1: case 0xA2: case 0xA3:    // mov moffs
                return addressSize32 ? 4 : 8;
            case 0xC2: case 0xCA:                          // ret imm16
                return 2;
            case 0xC8:                                     // enter imm16, imm8
                return 3;
            default:
                return -1;
            }
        }

    } // namespace

    Decoded decode(const std::uint8_t* code, std::size_t maxLen) noexcept {
        Decoded d{};
        if (!code || maxLen == 0) return d;

        std::size_t i = 0;
        bool rexW = false;
        bool operandSize16 = false;
        bool addressSize32 = false;
        int prefixes = 0;

        // ---- legacy prefixes (at most 15 total instruction bytes)
        while (i < maxLen && prefixes < 14 && isLegacyPrefix(code[i])) {
            if (code[i] == 0x66) operandSize16 = true;
            if (code[i] == 0x67) addressSize32 = true;
            ++i;
            ++prefixes;
        }
        if (i >= maxLen) return d;

        // ---- REX
        if (isRex(code[i])) {
            rexW = (code[i] & 0x08) != 0;
            ++i;
            // Additional legacy prefixes may follow a REX in practice (invalid
            // encoding, but seen in the wild); consume them defensively.
            while (i < maxLen && isLegacyPrefix(code[i])) {
                if (code[i] == 0x66) operandSize16 = true;
                if (code[i] == 0x67) addressSize32 = true;
                ++i;
            }
            if (i >= maxLen) return d;
        }

        d.opcodeOffset = static_cast<std::uint8_t>(i);
        const std::uint8_t op = code[i++];
        d.isPrefixOnly = false;

        // ---- VEX / EVEX (present in modern game code)
        if (op == 0xC4 || op == 0xC5 || op == 0x62) {
            // VEX2 (C5): 1 more byte. VEX3 (C4): 2 more. EVEX (62): 3 more.
            std::size_t extra = (op == 0xC5) ? 1 : (op == 0xC4) ? 2 : 3;
            // EVEX/XOP (62) only when the next byte's top bits are 11.
            if (op == 0x62 && (i >= maxLen || (code[i] & 0xC0) != 0xC0)) {
                // Plain BOUND-like encoding; not a real x64 instruction. Bail.
                return d;
            }
            if (i + extra > maxLen) return d;
            i += extra;
            if (i >= maxLen) return d;

            const std::uint8_t vop = code[i++];
            // Most VEX opcodes have ModRM; a few have an immediate.
            bool hasModRm = true;
            int imm = 0;
            if (vop == 0x77) hasModRm = false;                     // vzeroupper/zeroall
            else if (vop >= 0x70 && vop <= 0x73) { hasModRm = true; imm = 1; }
            else if (vop == 0xC2 || vop == 0xC4 || vop == 0xC5 ||
                     vop == 0xC6 || vop == 0x0F) imm = 1;
            else if (vop == 0x70) imm = 1;

            if (hasModRm) {
                if (i >= maxLen) return d;
                const std::uint8_t modrm = code[i++];
                const std::uint8_t mod = modrm >> 6;
                const std::uint8_t rm  = modrm & 7;
                if (mod != 3) {
                    if (rm == 4) {
                        if (i >= maxLen) return d;
                        const std::uint8_t sib = code[i++];
                        if (mod == 0 && (sib & 7) == 5) i += 4;
                    } else if (mod == 0 && rm == 5) {
                        d.ripRelative = true;
                        d.dispOffset = static_cast<std::uint8_t>(i);
                        i += 4;
                    }
                    if (mod == 1) i += 1;
                    else if (mod == 2) i += 4;
                }
            }
            i += static_cast<std::size_t>(imm);
            if (i > maxLen) return d;
            d.length = static_cast<std::uint8_t>(i);
            d.valid = true;
            return d;
        }

        // ---- two-byte opcode map (0F ..)
        bool twoByte = false;
        std::uint8_t op2 = 0;
        if (op == 0x0F) {
            if (i >= maxLen) return d;
            twoByte = true;
            op2 = code[i++];
            // 0F 38 / 0F 3A are three-byte maps.
            if (op2 == 0x38 || op2 == 0x3A) {
                if (i >= maxLen) return d;
                const std::uint8_t op3 = code[i++];
                // All three-byte-map instructions have ModRM.
                if (i >= maxLen) return d;
                const std::uint8_t modrm = code[i++];
                const std::uint8_t mod = modrm >> 6;
                const std::uint8_t rm  = modrm & 7;
                if (mod != 3) {
                    if (rm == 4) {
                        if (i >= maxLen) return d;
                        const std::uint8_t sib = code[i++];
                        if (mod == 0 && (sib & 7) == 5) i += 4;
                    } else if (mod == 0 && rm == 5) {
                        d.ripRelative = true;
                        d.dispOffset = static_cast<std::uint8_t>(i);
                        i += 4;
                    }
                    if (mod == 1) i += 1;
                    else if (mod == 2) i += 4;
                }
                // 0F 3A xx always has an imm8.
                if (op2 == 0x3A) i += 1;
                (void)op3;
                if (i > maxLen) return d;
                d.length = static_cast<std::uint8_t>(i);
                d.valid = true;
                return d;
            }
        }

        // ---- relative branches
        if (!twoByte) {
            if (op == 0xEB) { d.branch = Branch::JmpRel8;  d.relOffset = static_cast<std::uint8_t>(i); d.relSize = 1; i += 1; }
            else if (op == 0xE9) { d.branch = Branch::JmpRel32; d.relOffset = static_cast<std::uint8_t>(i); d.relSize = 4; i += 4; }
            else if (op == 0xE8) { d.branch = Branch::CallRel32; d.relOffset = static_cast<std::uint8_t>(i); d.relSize = 4; i += 4; }
            else if (op >= 0x70 && op <= 0x7F) { d.branch = Branch::JccRel8; d.relOffset = static_cast<std::uint8_t>(i); d.relSize = 1; i += 1; }
            else if (op >= 0xE0 && op <= 0xE3) { d.branch = Branch::LoopRel8; d.relOffset = static_cast<std::uint8_t>(i); d.relSize = 1; i += 1; }

            if (d.branch != Branch::None) {
                if (i > maxLen) return d;
                d.length = static_cast<std::uint8_t>(i);
                d.valid = true;
                return d;
            }
        } else {
            if (op2 == 0x05 || op2 == 0x07) { d.isRet = false; }   // syscall/sysret
            if (op2 >= 0x80 && op2 <= 0x8F) {
                d.branch = Branch::JccRel32;
                d.relOffset = static_cast<std::uint8_t>(i);
                d.relSize = 4;
                i += 4;
                d.length = static_cast<std::uint8_t>(i);
                d.valid = true;
                return d;
            }
        }

        // ---- ModRM
        bool modrm = false;
        bool haveModrm = false;
        std::uint8_t modrmReg = 0;
        if (twoByte) {
            // Almost all 0F opcodes have ModRM except these.
            switch (op2) {
            case 0x05: case 0x06: case 0x07: case 0x08: case 0x09:
            case 0x0B: case 0x0E:
            case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35:
            case 0x37: case 0x77: case 0xA0: case 0xA1: case 0xA2:
            case 0xA8: case 0xA9: case 0xAA: case 0xAB:
            case 0xC8: case 0xC9: case 0xCA: case 0xCB: case 0xCC:
            case 0xCD: case 0xCE: case 0xCF:
                modrm = false;
                break;
            default:
                modrm = true;
                break;
            }
        } else {
            modrm = hasModRm1(op);
            // 0x8F (pop r/m) has ModRM; 0x90..0x97 have none; 0x98/0x99 none.
        }

        if (modrm) {
            if (i >= maxLen) return d;
            const std::uint8_t modrmByte = code[i++];
            const std::uint8_t mod = modrmByte >> 6;
            const std::uint8_t rm  = modrmByte & 7;
            haveModrm = true;
            modrmReg = (modrmByte >> 3) & 7;

            if (mod != 3) {
                if (rm == 4) {
                    // SIB
                    if (i >= maxLen) return d;
                    const std::uint8_t sib = code[i++];
                    const std::uint8_t base = sib & 7;
                    if (mod == 0 && base == 5) {
                        i += 4;   // disp32 (no base)
                    }
                    if (mod == 1) i += 1;
                    else if (mod == 2) i += 4;
                } else if (mod == 0 && rm == 5) {
                    // RIP-relative disp32
                    d.ripRelative = true;
                    d.dispOffset = static_cast<std::uint8_t>(i);
                    i += 4;
                } else {
                    if (mod == 1) i += 1;
                    else if (mod == 2) i += 4;
                }
            }
        }

        // ---- immediate
        //
        // The ModRM form and the no-ModRM form are decided separately: `69` and
        // `6B` (imul with immediate) were missing entirely, `F6/F7` added the
        // immediate for every reg field (over-long for not/neg/mul/div), and
        // `48 B8+rd` is an imm64, not an imm32.
        if (!twoByte) {
            const int imm = immSize1(op, operandSize16, rexW, addressSize32);
            if (imm > 0) {
                i += static_cast<std::size_t>(imm);
            } else if (haveModrm) {
                switch (op) {
                case 0x80: case 0x83: case 0xC0: case 0xC1: case 0xC6:
                    i += 1;
                    break;
                case 0x81: case 0xC7:
                    // Operand-size dependent; REX.W does NOT change these.
                    i += operandSize16 ? 2 : 4;
                    break;
                case 0x69:   // imul r, r/m, imm16/32
                    i += operandSize16 ? 2 : 4;
                    break;
                case 0x6B:   // imul r, r/m, imm8
                    i += 1;
                    break;
                case 0xF6:   // group 3: only /0 (test) and /1 (test) carry imm8
                    if (modrmReg == 0 || modrmReg == 1) i += 1;
                    break;
                case 0xF7:   // group 3: only /0 and /1 carry imm16/32
                    if (modrmReg == 0 || modrmReg == 1) i += operandSize16 ? 2 : 4;
                    break;
                default:
                    break;
                }
            }
        } else {
            // A few 0F opcodes carry an immediate.
            switch (op2) {
            case 0x70: case 0x71: case 0x72: case 0x73:
            case 0xA4: case 0xAC: case 0xBA: case 0xC2:
            case 0xC4: case 0xC5: case 0xC6:
                i += 1;
                break;
            default:
                break;
            }
        }

        if (i > maxLen) return d;
        d.length = static_cast<std::uint8_t>(i);
        d.isRet = (!twoByte && (op == 0xC3 || op == 0xC2 || op == 0xCB || op == 0xCA));
        d.valid = d.length > 0;
        return d;
    }

    std::size_t measurePrologue(const std::uint8_t* code, std::size_t maxLen,
                                std::size_t minLen, std::uint8_t* lengths,
                                std::size_t maxInsns) noexcept {
        if (!code || maxLen == 0) return 0;

        std::size_t total = 0;
        std::size_t count = 0;

        while (total < minLen && total < maxLen) {
            if (count >= maxInsns) return 0;

            const Decoded d = decode(code + total, maxLen - total);
            if (!d.valid || d.length == 0) return 0;

            // Instructions we cannot safely relocate.
            if (d.isRet) return 0;
            if (d.branch == Branch::JmpRel8 || d.branch == Branch::JmpRel32 ||
                d.branch == Branch::JccRel8 || d.branch == Branch::JccRel32 ||
                d.branch == Branch::LoopRel8) {
                return 0;
            }

            if (lengths) lengths[count] = d.length;
            total += d.length;
            ++count;
        }
        return total;
    }

} // namespace mc::x64
