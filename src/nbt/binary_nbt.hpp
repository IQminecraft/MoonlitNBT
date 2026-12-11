#pragma once
//
// Moonlit NBT Client - binary NBT codec
//
// Implements the standard big-endian "NBT" wire/disk format:
//
//   tag   := <type:u8> <nameLen:u16 BE> <name:utf8> <payload>
//   payload(Byte/Short/Int/Long/Float/Double) := scalar BE
//   payload(String) := <len:u16 BE> <utf8>
//   payload(List)   := <elemType:u8> <count:i32 BE> <elem payload...>
//   payload(Compound) := ( tag )* TAG_End
//   payload(ByteArray) := <count:i32 BE> <i8 * count>
//   payload(IntArray)  := <count:i32 BE> <i32 BE * count>
//   payload(LongArray) := <count:i32 BE> <i64 BE * count>
//
// Bedrock uses the "network" variant for some packets (little-endian, varint
// lengths). Both are provided; call `writeNetwork` / `readNetwork` for the
// little-endian varint flavour.
//
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "tag.hpp"

namespace mc::nbt {

    struct BinaryError {
        std::string message;
        std::size_t offset{};
        bool        ok{true};
        explicit operator bool() const noexcept { return ok; }
    };

    struct BinaryReadResult {
        TagPtr      tag;
        BinaryError error;
        std::size_t consumed{};
        [[nodiscard]] bool good() const noexcept { return tag != nullptr; }
    };

    // ------------------------------------------------------ classic (BE)
    // Serializes `tag` with the given root name ("" for an unnamed root).
    void writeClassic(const Tag& tag, std::string& out, std::string_view rootName = {});

    // Parses one tag. `consumed` reports how many bytes were used.
    BinaryReadResult readClassic(std::span<const std::uint8_t> data);

    // ------------------------------------------------------ network (LE)
    // Bedrock's network NBT: little-endian scalars, varint container sizes.
    void writeNetwork(const Tag& tag, std::string& out, std::string_view rootName = {});
    BinaryReadResult readNetwork(std::span<const std::uint8_t> data);

    // ------------------------------------------------------ helpers
    [[nodiscard]] std::string toHex(std::span<const std::uint8_t> data, std::size_t maxBytes = 64);
    [[nodiscard]] std::string describeBinary(std::span<const std::uint8_t> data);

} // namespace mc::nbt
