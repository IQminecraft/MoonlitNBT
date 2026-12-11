#pragma once
//
// Moonlit NBT Client - build a GENUINE game CompoundTag from our own tag tree
//
// WHY THIS EXISTS
// ---------------
// `.nbt load` used to apply only the `tag` (user data) that save had cloned from
// the game, which cannot express a DIFFERENT item. The Horion files in
// `Minecrafts\NBT` are plain SNBT such as
//
//     {"Count":1b,"Damage":0s,"Name":"minecraft:moving_block","WasPickedUp":0b,
//      "tag":{...},"Block":{...}}
//
// and applying one means giving `ItemStack::fromTag` a real game CompoundTag
// built from that text. Our own parser already produces the tree; this module
// materialises it with the game's own primitives so the game owns the result.
//
// HOW (all measured -- see docs/compound_put_api.md)
// -------------------------------------------------
//   Tag::create(void** out, uint8 type)      0x14296BEF0  allocates + vtables
//   CompoundTag::putTag(self, std::string*, Tag*)  0x142964440  MOVES the value
//   ListTag::add(self, std::unique_ptr<Tag>*)      0x14296D120  takes ownership
//   game operator new(size)                  0x1409BC760  for strings/keys/vectors
//
// Payloads of the scalar/string/array tags live at tag+0x08 and are written
// directly, mirroring what `gamenbt` reads.
//
#include <string>

#include "../nbt/tag.hpp"

namespace mc::tagbuild {

    // True when every primitive this module needs resolved inside the module.
    [[nodiscard]] bool available();

    // Builds a genuine game CompoundTag from `src`, or nullptr on failure.
    //
    // The result is owned by the caller and never freed by this module by
    // default: leaking one tag per load is strictly safer than guessing the
    // game's deallocator. `release()` exists for callers that know better.
    [[nodiscard]] void* buildCompound(const nbt::Tag& src);

    // Builds the tree, then reads it back with our own reader and compares the
    // SNBT. This is what makes a bad build visible BEFORE it is handed to the
    // game -- the earlier crash came from applying an unverified tree.
    [[nodiscard]] bool buildAndVerify(const nbt::Tag& src, void** outTag,
                                      std::string* note);

    // Allocates through the GAME's allocator (the one `Tag::create` itself uses).
    //
    // Anything the game will free with its own sized delete -- tag keys, but also
    // `std::string` buffers placed into game structures such as GuiMessage --
    // MUST come from here. Mixing in the DLL CRT's heap corrupts the process.
    // Returns nullptr when the allocator cannot be resolved.
    [[nodiscard]] void* gameAllocate(std::size_t size);

} // namespace mc::tagbuild
