//
// x64len_tests.cpp - instruction length decoder, immediate operands (P1 bug).
//
// The decoder decides how many prologue bytes an inline hook may relocate. If it
// under-counts an immediate it copies HALF an instruction and the game crashes
// on the first call; the regression this file locks down is `48 B8+rd` = mov
// r64, imm64 (10 bytes, not 5), plus the other immediates that used to be
// missing (imul 69/6B, F6/F7 reg-dependent, ret/enter, moffs).
//
#include "core/x64len.hpp"

#include <cstdint>
#include <cstdio>
#include <initializer_list>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    using Bytes = std::initializer_list<std::uint8_t>;

    std::size_t len(const char* name, Bytes bytes, std::size_t expected) {
        std::uint8_t code[16]{};
        std::size_t n = 0;
        for (const auto b : bytes) {
            if (n < sizeof(code)) code[n++] = b;
        }
        const auto d = mc::x64::decode(code, n);
        char msg[160]{};
        std::snprintf(msg, sizeof(msg), "%s -> %u bytes (expected %zu)", name,
                      static_cast<unsigned>(d.length), expected);
        check(d.valid && d.length == expected, msg);
        return d.length;
    }

    void testMovImmediates() {
        std::printf("\n-- mov immediates --\n");
        // REX.W + B8+rd + imm64: the 10-byte instruction that was measured as 5.
        len("mov rax, imm64", {0x48, 0xB8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33,
                               0x22, 0x11}, 10);
        len("mov eax, imm32", {0xB8, 0x34, 0x12, 0x00, 0x00}, 5);
        len("mov ax, imm16 (66)", {0x66, 0xB8, 0x34, 0x12}, 4);
        len("mov rax, imm32 (C7)", {0x48, 0xC7, 0xC0, 0x01, 0x00, 0x00, 0x00}, 7);
        len("mov rax, moffs64 (A1)", {0x48, 0xA1, 0x00, 0x00, 0x00, 0x00,
                                      0x00, 0x00, 0x00, 0x00}, 10);
        len("mov eax, moffs32 (67 A1)", {0x67, 0xA1, 0x00, 0x00, 0x00, 0x00}, 6);
    }

    void testAluImmediates() {
        std::printf("\n-- ALU / push / imul immediates --\n");
        len("add eax, imm32 (05)", {0x05, 0x34, 0x12, 0x00, 0x00}, 5);
        len("add rax, imm32 (48 05)", {0x48, 0x05, 0x34, 0x12, 0x00, 0x00}, 6);
        len("add ax, imm16 (66 05)", {0x66, 0x05, 0x34, 0x12}, 4);
        len("push imm8 (6A)", {0x6A, 0x7F}, 2);
        len("push imm32 (68)", {0x68, 0x34, 0x12, 0x00, 0x00}, 5);
        len("push imm16 (66 68)", {0x66, 0x68, 0x34, 0x12}, 4);
        len("imul rax, rax, imm32 (69)", {0x48, 0x69, 0xC0, 0x34, 0x12, 0x00,
                                          0x00}, 7);
        len("imul eax, eax, imm8 (6B)", {0x6B, 0xC0, 0x7F}, 3);
        len("test AL, imm8 (A8)", {0xA8, 0x7F}, 2);
        len("test eAX, imm32 (A9)", {0xA9, 0x34, 0x12, 0x00, 0x00}, 5);
    }

    void testGroup3() {
        std::printf("\n-- group 3 (F6/F7) reg field --\n");
        len("test rax, imm32 (48 F7 /0)", {0x48, 0xF7, 0xC0, 0x34, 0x12, 0x00,
                                           0x00}, 7);
        len("test eax, imm32 (F7 /0)", {0xF7, 0xC0, 0x34, 0x12, 0x00, 0x00}, 6);
        len("not rax (48 F7 /2)", {0x48, 0xF7, 0xD0}, 3);
        len("neg eax (F7 /3)", {0xF7, 0xD8}, 2);
        len("test al, imm8 (F6 /0)", {0xF6, 0xC0, 0x7F}, 3);
        len("not al (F6 /2)", {0xF6, 0xD0}, 2);
    }

    void testRetAndMisc() {
        std::printf("\n-- ret / enter / shifts --\n");
        const auto ret = mc::x64::decode(
            reinterpret_cast<const std::uint8_t*>("\xC2\x10\x00"), 3);
        check(ret.valid && ret.length == 3 && ret.isRet, "ret imm16 -> 3 bytes, isRet");
        len("enter imm16, imm8", {0xC8, 0x10, 0x00, 0x20}, 4);
        len("shl eax, imm8 (C1 /4)", {0xC1, 0xE0, 0x05}, 3);
        len("bt eax, imm8 (0F BA)", {0x0F, 0xBA, 0xE0, 0x05}, 4);
        len("shld eax, eax, imm8 (0F A4)", {0x0F, 0xA4, 0xC0, 0x05}, 4);
    }

    void testRipRelative() {
        std::printf("\n-- rip-relative --\n");
        std::uint8_t code[]{0x48, 0x8B, 0x05, 0x78, 0x56, 0x34, 0x12};
        const auto d = mc::x64::decode(code, sizeof(code));
        check(d.valid && d.length == 7, "mov rax, [rip+disp32] -> 7 bytes");
        check(d.ripRelative && d.dispOffset == 3,
              "the displacement is reported at offset 3");
    }

    void testTruncated() {
        std::printf("\n-- truncation --\n");
        std::uint8_t code[]{0x48, 0xB8, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
        const auto d = mc::x64::decode(code, sizeof(code));
        check(!d.valid, "an imm64 cut short by maxLen is rejected, not half-decoded");
    }

    // The relocation path: an imm64 prologue must be relocated as ONE 10-byte
    // instruction, never split into 5 bytes + garbage.
    void testMeasurePrologue() {
        std::printf("\n-- measurePrologue --\n");
        std::uint8_t code[]{0x48, 0xB8, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33,
                            0x22, 0x11, 0xC3};
        std::uint8_t lengths[8]{};
        const std::size_t total =
            mc::x64::measurePrologue(code, sizeof(code), 5, lengths, 8);
        check(total == 10, "a movabs prologue measures 10 bytes (was 5)");
        check(lengths[0] == 10, "the first instruction is not split");
    }

} // namespace

int main() {
    std::printf("x64len_tests\n");
    testMovImmediates();
    testAluImmediates();
    testGroup3();
    testRetAndMisc();
    testRipRelative();
    testTruncated();
    testMeasurePrologue();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
