#pragma once
//
// Moonlit Client - ItemLockBypass module (World)
// ---------------------------------------------
// Lifts the minecraft:item_lock (lock_in_slot / lock_in_inventory)
// restrictions so locked items can be dropped and moved.
//
// How item_lock works (findings-item-lock.md, 1.26.71.01):
// the lock is a Byte tag `minecraft:item_lock` inside the
// ItemStack userData compound (1 = slot, 2 = inventory, absent /
// 0 = free). There is no single gate: every check is an inline
// "CompoundTag key lookup -> type byte -> value" expansion, and
// all of them go through the same two generic lookup primitives
// (55 string xrefs / 46 functions on 71; 47/38 on Preview;
// 41/33 on Education):
//
//   Tag* keyExists(CompoundTag* self, const KeyView* key)
//   Tag* getByte  (CompoundTag* self, const KeyView* key)
//
// KeyView = { const char* data; size_t len; } (16 bytes, RDX).
// keyExists returns the child Tag (node+0x40) or nullptr; getByte
// returns it only when the child is a ByteTag (type 1).
//
// This module hooks both primitives with MinHook (FuncHook). The
// detour checks ONLY the key: when len == 0x13 and the bytes are
// "minecraft:item_lock" it returns nullptr ("key absent" ->
// mode 0); every other key is forwarded to the trampoline with
// only one added length compare on the hot path. Because the
// detour sits at the reader primitives:
//   * every in-process check is lifted at once: Q-drop gate
//     (RVA 0x357f860), ContainerScreenValidation::tryTransfer
//     (0x3d47b60), Molang queries, script API, replaceitem,
//     armor stand, popup / hover text, and the integrated
//     server's ItemStackRequest validator (predicate 0x65bdf20)
//     -- so local worlds work end to end;
//   * the writer (putByte 0x3c9e520) and the save / load path are
//     different functions and are NOT touched: locked items keep
//     their real tag on disk and for other players, and nothing
//     is corrupted if the module is turned OFF.
//
// Remote servers: the client-side checks are gone, so servers
// that do not validate item_lock themselves (some third-party
// software) accept drops and moves. BDS / Realms-grade servers
// keep their own copy of the item NBT in a separate process and
// re-check mode in the ItemStackRequest handlers, so they can
// still reject the action; a client-side hook cannot change that.
//
// Supported builds: 1.26.71.01 (0x3c9f310 / 0x3c9f410), Preview
// 1.27.0.22 (0x4a9b280 / 0x4a9b380), Education 1.26.34.0
// (0xb8d3d0 / 0xb8d4d0). 1.26.70.03 / 1.26.63.01 have no pinned
// addresses and the module auto-OFFs there. Before installing,
// both functions are verified: the 26-byte entry (full prologue +
// KeyView / map-root loads) must match exactly and the semantic
// tail (the 0xff / type-1 child check before the epilogue) must
// be present within the first 0x100 bytes, otherwise nothing is
// hooked. Hooks are only enabled while the module is ON (OFF
// restores the original prologue); they are removed on destroy.
//
#include "module.hpp"

namespace mc::modules {

    class ItemLockBypass : public IModule {
    public:
        ItemLockBypass();
        ~ItemLockBypass() override;

        void onEnable() override;
        void onDisable() override;
    };

} // namespace mc::modules
