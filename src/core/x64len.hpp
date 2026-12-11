#pragma once
//
// Moonlit NBT Client - minimal x86-64 instruction length decoder
//
// Just enough to (a) find instruction boundaries in a function prologue and
// (b) know whether an instruction carries a RIP-relative operand or a relative
// branch, both of which must be rewritten when the code is copied into a
// trampoline.
//
// This is not a disassembler: it decodes encoding structure (prefixes, opcode
// map, ModRM/SIB/disp) and nothing else.
//
#include <cstddef>
#include <cstdint>

namespace mc::x64 {

    enum class Branch : std::uint8_t {
        None,
        JmpRel8,     // EB cb
        JmpRel32,    // E9 cd
        JccRel8,     // 70..7F cb
        JccRel32,    // 0F 80..8F cd
        CallRel32,   // E8 cd
        LoopRel8,    // E0..E3 cb
    };

    struct Decoded {
        std::uint8_t  length{0};        // total instruction length in bytes
        bool          valid{false};
        bool          ripRelative{false};   // has a ModRM mod=00 rm=101 disp32
        std::uint8_t  dispOffset{0};        // offset of the disp32 inside the insn
        Branch        branch{Branch::None};
        std::uint8_t  relOffset{0};         // offset of the rel8/rel32
        std::uint8_t  relSize{0};           // 1 or 4
        std::uint8_t  opcodeOffset{0};      // offset of the primary opcode byte
        bool          isRet{false};
        bool          isPrefixOnly{false};  // e.g. a lone REX prefix (invalid insn)
    };

    // Decodes one instruction at `code`. `maxLen` bounds the read.
    // Returns a Decoded with valid==false when the encoding is not understood.
    [[nodiscard]] Decoded decode(const std::uint8_t* code, std::size_t maxLen) noexcept;

    // Total length of the instructions covering at least `minLen` bytes,
    // starting at `code`. Returns 0 when decoding fails.
    // `starts` collects the per-instruction lengths when non-null.
    [[nodiscard]] std::size_t measurePrologue(const std::uint8_t* code,
                                              std::size_t maxLen,
                                              std::size_t minLen,
                                              std::uint8_t* lengths,
                                              std::size_t maxInsns) noexcept;

} // namespace mc::x64
