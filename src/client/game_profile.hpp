#pragma once
//
// Moonlit NBT Client - per-build game profile
//
// Everything the client needs from Minecraft.Windows.exe that changes when the
// game updates lives in ONE table: function/vtable file VAs plus the byte
// offsets inside the game's structures.  Four builds are supported today:
//
//     1.26.63.01
//     1.26.70.03
//     1.27.0.22   (Minecraft Preview)
//     1.26.34.00  (Minecraft Education)
//
// At startup `game::selectProfile()` reads the module's file version and picks
// the matching table; if the version is unknown (or a patch rewrote the
// resource) each table is validated against the live module and the first one
// that checks out is used.  All addresses are FILE VAs with the preferred
// ImageBase 0x140000000, converted at runtime by `game::va()`.
//
// Offsets are only listed separately per build when they were MEASURED to
// differ; each field carries the evidence in game_profile.cpp.
//
#include <cstddef>
#include <cstdint>
#include <vector>
#include <string_view>
#include <array>

#include "../core/heap.hpp"
#include "../core/memory.hpp"

namespace mc::game {

    // How an alias definition node stores its target (see EntityOffsets).
    enum class AliasTargetKind {
        OptionalString, // node+aliasTarget is an optional<std::string> (71)
        Identifier,     // node+aliasTarget is an ActorDefinitionIdentifier (Preview)
        PlainString,    // node+aliasTarget is a plain std::string (Education)
    };

    // EntityList / direct-spawn layout. The defaults are the measured
    // 1.26.71.01 values; a profile overrides only the fields measured to
    // differ on its build (Preview / Education follow-up analysis,
    // 2026-12-19). Builds with entitySpawn == 0 never touch these.
    struct EntityOffsets {
        // Level -> entity definition factory. levelFactory == 0 means the
        // direct member offset is unpinned (Education) and the factory is
        // fetched through the Level vtable getter at
        // levelFactoryGetterSlot instead -- the same getter the spawn core
        // itself calls (71: +0x910, Education: +0x8f8).
        std::ptrdiff_t levelFactory{0x5b8};
        std::ptrdiff_t levelFactoryGetterSlot{0x910};
        // Factory-embedded definition map (MSVC unordered_map): sentinel
        // node pointer and element count. The count is a walk cap /
        // cross-check only; a bogus count never rejects a walk whose keys
        // validate (the Education +0x58 count is layout inference).
        std::ptrdiff_t factoryMapHead{0x40};
        std::ptrdiff_t factoryMapSize{0x48};
        // Definition node fields.
        std::ptrdiff_t nodeKey{0x10};        // identifier std::string
        std::ptrdiff_t nodeIdentifier{0x30}; // ActorDefinitionIdentifier
        std::ptrdiff_t nodeSpawnFn{0x1a8};   // factory function (null = cannot spawn)
        std::ptrdiff_t nodeNumericId{0x1b8}; // legacy numeric id (inferred)
        std::ptrdiff_t nodeAliasFlag{0x1c0}; // byte == 1: alias definition
        std::ptrdiff_t aliasTarget{0x170};
        AliasTargetKind aliasTargetKind{AliasTargetKind::OptionalString};
        // Actor fields used to derive the spawn arguments.
        std::ptrdiff_t actorLevel{0x200};     // Level*
        std::ptrdiff_t actorDimension{0x1f0}; // shared_ptr holder for Dimension
        std::ptrdiff_t dimensionLockSlot{0x68};    // holder vtable: lock -> Dimension*
        std::ptrdiff_t dimensionGetLevelSlot{0x160}; // Dimension vtable: getLevel
        std::ptrdiff_t actorPosition{0x248};  // Vec3*
        // First 14 bytes of entitySpawn. 70/71/Education pin the /summon
        // entry wrapper; Preview has no wrapper, so its profile pins the
        // spawn core directly and carries the core prologue instead.
        std::array<std::uint8_t, 14> spawnPrologue{
            0x56, 0x57, 0x48, 0x83, 0xEC, 0x48, 0x48,
            0x8B, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00};
    };

    struct Profile {
        std::string_view id;              // e.g. "1.26.70.03"

        // ------------------------------------------------- NBT tag family
        //
        // The vtables that `Tag::create` stores, i.e. the LIVE copy of the NBT
        // library. Verified per build by decoding Tag::create's jump table.
        std::uintptr_t compoundTagVtable;
        std::uintptr_t listTagVtable;
        std::uintptr_t stringTagVtable;
        std::uintptr_t intTagVtable;
        std::uintptr_t byteTagVtable;
        std::uintptr_t shortTagVtable;
        std::uintptr_t floatTagVtable;
        std::uintptr_t doubleTagVtable;
        std::uintptr_t byteArrayTagVtable;
        std::uintptr_t intArrayTagVtable;
        std::uintptr_t longTagVtable;

        // Tag::getId is slot 5 in the live library. The dead duplicate that also
        // exists in the image resolves it at slot 25, so both are probed.
        int tagSlotGetId;
        int tagSlotGetIdAlt;
        int tagSlotWrite;

        // ------------------------------------------------- tag construction
        std::uintptr_t tagCreate;        // Tag* create(void** out, char type)  type in DL
        std::uintptr_t putTag;           // void* putTag(self, std::string* key, Tag* value) MOVE
        std::uintptr_t listAdd;          // void  listAdd(self, std::unique_ptr<Tag>* slot)
        std::uintptr_t compoundCopy;     // void  copy(src, void** out)
        std::uintptr_t allocatorGlobal;  // .data global holding the game allocator object

        // ------------------------------------------------------- ItemStack
        std::uintptr_t itemStackVtable;
        std::uintptr_t itemCtor;
        std::uintptr_t itemSetUserData;
        std::uintptr_t itemCopy;
        std::uintptr_t itemSave;
        std::uintptr_t itemFromTag;
        std::uintptr_t itemIdentifier;

        // ------------------------------------------------------ LocalPlayer
        //
        // Every vtable that carries getSelectedItem at slot 77. The first one is
        // the concrete table seen on a live player in 1.26.63.01; the rest are
        // accepted too and are filtered by the structural chain before a call.
        std::array<std::uintptr_t, 6> localPlayerVtables;
        int slotGetSelectedItem;

        // --------------------------------------------------- struct layouts
        // ItemStack
        std::ptrdiff_t itemWeak;          // +0x08 WeakPtr<Item*> (Item* at +0x00, refs +0x0C)
        std::ptrdiff_t itemUserData;      // +0x10 CompoundTag*
        std::ptrdiff_t itemBlock;         // +0x18
        std::ptrdiff_t itemAux;           // +0x20 short (Damage)
        std::ptrdiff_t itemCount;         // +0x22 uint8
        std::ptrdiff_t itemWasPickedUp;   // +0x25 uint8
        std::size_t    itemStackSize;     // sizeof(ItemStack)

        // LocalPlayer -> inventory proxy -> inventory
        std::ptrdiff_t playerInventoryProxy;
        std::ptrdiff_t proxyHasInventory;
        std::ptrdiff_t proxyInventory;
        std::ptrdiff_t proxySelectedSlot;

        // CompoundTag: vtable + pointer to the std::map header
        std::ptrdiff_t compoundMapHeader;
        std::ptrdiff_t mapHeaderRoot;
        // RB node (stride nodeStride)
        std::ptrdiff_t nodeLeft;
        std::ptrdiff_t nodeParent;
        std::ptrdiff_t nodeRight;
        std::ptrdiff_t nodeColor;
        std::ptrdiff_t nodeKey;           // MSVC std::string at this offset
        std::ptrdiff_t nodeValue;         // child Tag object is INLINE here
        std::ptrdiff_t nodeStride;

        // ListTag (live layout; the dead copy uses 0x28/0x30 and is probed too)
        std::ptrdiff_t listElemType;
        std::ptrdiff_t listFirst;
        std::ptrdiff_t listEnd;

        // scalar payload inside a Tag (right after the vtable)
        std::ptrdiff_t tagPayload;

        // ------------------------------------------------- chat output
        std::uintptr_t addMessage;        // GuiData::_addMessage(gui, GuiMessage*, int flags)
        std::uintptr_t msgCopyCtor;       // GuiMessage::GuiMessage(GuiMessage const&)
        std::uintptr_t msgDtor;           // GuiMessage::~GuiMessage()

        // GuiData
        std::ptrdiff_t guiScreenSize;     // Vec2<float>
        std::ptrdiff_t guiScaledSize;     // Vec2<float>
        std::ptrdiff_t guiScale;          // float
        std::ptrdiff_t guiMultiplier;     // float
        std::ptrdiff_t guiMessages;       // std::vector<GuiMessage>

        std::size_t msgSize;              // sizeof(GuiMessage)
        std::ptrdiff_t msgText;           // std::string msg
        std::ptrdiff_t msgTts;            // std::string ttsMsg
        std::ptrdiff_t msgAuthor;         // std::string author
        std::ptrdiff_t msgFull;           // std::string fullMsg  (what is drawn)
        std::ptrdiff_t msgXuid;           // std::string xuid
        std::ptrdiff_t msgOpt1;           // std::optional<std::string>
        std::ptrdiff_t msgOpt1Has;
        std::ptrdiff_t msgOpt2;
        std::ptrdiff_t msgOpt2Has;

        // ------------------------------------------------- chat input
        std::uintptr_t chatBoxVtable;     // 0 = not pinned for this build
        std::uintptr_t chatSend;          // send-side detour target (sig resolves it)
        std::ptrdiff_t boxString;         // std::string inside the text box object

        // ------------------------------------------------- diagnostics only
        std::uintptr_t strItemStack;
        std::uintptr_t strClientInstance;
        std::uintptr_t strCompoundTag;

        // ------------------------------------------- item registry (item list)
        //
        // Needed by the item browser: the registry holds every registered item
        // identifier, and the client enumerates it to build the list.
        //
        // Resolution (offline analysis notes §5):
        //   * gs:[0x58] -> the thread's TLS slot array; the module's slot index
        //     is the dword at `tlsRegistrySlot`. The registry lives at
        //     `context + tlsContextRegistry` (a SharedPtr pair).
        //   * when that is empty on our thread, `defaultRegistry` is a
        //     SharedPtr<ItemRegistry> in .data that the game itself falls back to.
        // Every field is 0 when the layout was not pinned for the build, and the
        // item list is then reported as unavailable instead of guessing.
        std::uintptr_t tlsRegistrySlot;    // file VA of the u32 TLS slot index
        std::ptrdiff_t tlsContextRegistry; // context + this = ItemRegistry*
        std::uintptr_t defaultRegistry;    // file VA of SharedPtr<ItemRegistry>
        std::ptrdiff_t itemMapHead;        // registry + this = _Myhead sentinel
        std::ptrdiff_t itemMapSize;        // registry + this = _Mysize
        std::ptrdiff_t itemNodeNext;       // node + this = _Next
        std::ptrdiff_t itemNodeName;       // node + this = MSVC std::string name
        std::ptrdiff_t itemNodeItem;       // node + this = shared_ptr<Item>

        // ---------------------------------------- render-context layout
        //
        // The UI vtable slots and TextItem layout moved between the retail
        // branch and Education. Everything the drawing backend needs to know
        // is here; the normal build uses the values measured on 1.26.70.03.
        int ctxSlotGetLineLength;     // 1
        int ctxSlotDrawDebugText;     // 4
        int ctxSlotFillRectangle;     // 16 on retail, 15 on Education
        int ctxSlotDrawText;          // 5 on retail (string_view overload)
        int textApi;                  // preferred API: 5 = drawText, 4 = drawDebugText
        std::size_t    textItemStride;    // 0x68 retail, 0x60 Education
        std::ptrdiff_t textItemColor;     // 0x40 retail, 0x38 Education
        std::ptrdiff_t textItemAlignment; // 0x50 / 0x48
        std::ptrdiff_t textItemMeasure;   // 0x54 / 0x4C
        std::ptrdiff_t textItemCaret;     // 0x5C / 0x54
        std::ptrdiff_t textItemFlags;     // 0x60 / 0x58
        std::ptrdiff_t textItemVariant;   // 0x38 retail, 0 = no variant field

        // ------------------------------------------- ClientInstance slots
        //
        // 0 means "not pinned for this build": the render bridge then skips
        // that operation instead of calling a guessed function.
        //
        // NOTE: the old table called slot 13 "the GuiData getter". It is the
        // LocalPlayer getter; the real GuiData getters are slot 189/190
        // (retail) and 218/219 (Education). `ciSlotGuiData` is kept for the
        // record, but nothing calls it as a plain `GuiData*(*)(void*)` any
        // more: `ciGuiDataOutParam` documents the out-parameter ABI.
        int ciSlotGuiData;   // 190 retail/Preview, 219 Education
        int ciSlotGrab;      // 280 retail/Preview, 311 Education
        int ciSlotRelease;   // 281 retail/Preview, 312 Education
        int ciSlotRefocus;   // 282 retail/Preview, 313 Education (0 = unpinned)

        // ---------------------------------- ClientInstance / GuiData (new)
        //
        // Every value below was measured on the Education 1.26.34.0 image
        // (offline analysis notes). They make the heap walk unnecessary: the UI
        // context constructor already receives the ClientInstance, and the CI
        // owns GuiData in a shared_ptr.
        std::uintptr_t ciVtable;          // file VA of the CI primary vtable
        int ciSlotLocalPlayer;            // 31 Education, 13 retail
        bool ciGuiDataOutParam;           // true only where the out-parameter ABI was confirmed
        std::ptrdiff_t ciGuiData;         // CI + this = shared_ptr<GuiData> raw pointer
        std::ptrdiff_t ciGuiDataControl;  // CI + this = its control block
        std::ptrdiff_t ciLocalPlayerWeak; // CI + this = weak_ptr<LocalPlayer>
        std::ptrdiff_t ciMinecraftGame;   // CI + this = MinecraftGame*

        // LocalPlayer -> the object that owns GuiData (the CI, on Education).
        std::ptrdiff_t playerClientInstance;

        // GuiData identity (primary vtable at +0, secondary tables at +0x8
        // and +0x28) and the second (client-message) vector.
        std::uintptr_t guiVtable;
        std::uintptr_t guiVtableAlt1;
        std::uintptr_t guiVtableAlt2;
        std::ptrdiff_t guiClientMessages; // +0x168 Education, usually empty

        // ------------------------------------------- authoritative side (static)
        //
        // The integrated server's Player. 1.26.63.01..1.27 are client-side only
        // for this purpose: the CI slot returns LocalPlayer (a client copy), so
        // a write there disappears on the next inventory update.
        //
        // Only 1.26.70.03 is pinned (static analysis, 2026-12-13):
        //   ServerPlayer vtable RVA 0x10381900 -- slot 227 body references
        //     "ServerPlayer::sendComplexInventoryTransaction" (RVA 0x10875748);
        //   ServerPlayer ctor RVA 0x2062760 -- 20 integer arguments (RCX/RDX/
        //     R8/R9 + 16 stack qwords up to [rsp+0x98]), returns `this`;
        //   Inventory vtable RVA 0x103eee30 -- Player base ctor builds the same
        //     `player+0x5f8 -> proxy+0xb8 -> Inventory` chain for every class.
        //
        // All three are 0 on builds where they were NOT pinned; the
        // authoritative write is then disabled (display path only).
        std::uintptr_t serverPlayerVtable;
        std::uintptr_t serverPlayerCtor;
        std::uintptr_t inventoryVtable;

        // ------------------------------------------------- photo item
        //
        // photoCheck(manager, const std::string* photoName) -> int
        // (1/2 = present locally, 0 = absent + PhotoTransfer request sent).
        // photoHas(storage, typeInfo, name) -> bool is the local-only
        // existence/manifest check inside it. Pinned on 1.26.70.03
        // (RVA 0x315acf0 / 0x20cb5f0) and 1.26.71.01 (RVA 0x31801b0 /
        // 0x20f0610, signature-matched); 0 elsewhere, where the
        // NoPhotoTransfer module stays inert.
        std::uintptr_t photoCheck;
        std::uintptr_t photoHas;

        // ------------------------------------------------- entity spawn
        //
        // The /summon spawn entry point (static analysis 2026-12-19,
        // findings-entity-types.md):
        //   Actor* entitySpawn(Dimension* dim, const Vec3* pos,
        //                      const ActorDefinitionIdentifier* id,
        //                      ActorUniqueID* outUniqueId, Actor* spawner)
        // It forwards to the spawn core and then runs the same post-spawn
        // notification the /summon command relies on. Pinned on 1.26.71.01
        // (RVA 0x2702810, core 0x2702900) and signature-matched on
        // 1.26.70.03 (RVA 0x26dd7f0, core 0x26dd8e0, identical prologue
        // and body shape). Preview 1.27.0.22 has no entry wrapper (the
        // post-spawn notification is inlined into its callers), so the
        // core itself is pinned there (RVA 0x3249220); Education
        // 1.26.34.0 pins its entry wrapper (RVA 0x16b3210, core
        // 0x16b3300). 0 elsewhere, where EntityList enumeration and
        // spawning are both disabled instead of guessing an address.
        std::uintptr_t entitySpawn;

        // EntityList / spawn offsets (71 defaults; see EntityOffsets).
        EntityOffsets entity;
    };

    // Level -> entity definition factory, or nullptr. Direct member read
    // where pinned; otherwise the Level vtable getter the spawn core
    // calls (Education). The getter target must live in the main module.
    [[nodiscard]] inline void* entityFactory(void* level,
                                             const Profile& profile) {
        if (!level) return nullptr;
        const EntityOffsets& e = profile.entity;
        if (e.levelFactory > 0) {
            void* factory = nullptr;
            const auto* p = static_cast<const std::uint8_t*>(level) +
                            e.levelFactory;
            if (!mem::safeRead(p, &factory, sizeof(factory))) return nullptr;
            return factory;
        }
        void* vtable = nullptr;
        if (!mem::safeRead(level, &vtable, sizeof(vtable)) || !vtable ||
            !mem::inMainModule(vtable)) {
            return nullptr;
        }
        void* fn = nullptr;
        const auto* slot = static_cast<const std::uint8_t*>(vtable) +
                           e.levelFactoryGetterSlot;
        if (!mem::safeRead(slot, &fn, sizeof(fn)) || !fn ||
            !mem::inMainModule(fn)) {
            return nullptr;
        }
        using GetterFn = void*(__fastcall*)(void*);
        return reinterpret_cast<GetterFn>(fn)(level);
    }

    // Converts a file VA to a runtime pointer (defined in game.cpp).
    [[nodiscard]] void* va(std::uintptr_t fileVa) noexcept;

    // The NBT profile chosen for the running module. Never null.
    [[nodiscard]] const Profile& profile();

    // The UI profile. This is deliberately separate from `profile()`: the Play
    // overlay and the renderer must not be enabled by an NBT validation failure.
    // On the Education executable (FileVersion 1.26.34.0) this always returns the
    // Education UI slots even when the NBT table was not usable; on every other
    // build it is exactly `profile()`.
    [[nodiscard]] const Profile& uiProfile();

    // True only for the executable's FileVersion 1.26.34.0 (not the package
    // version 1.26.3400.0). Used by the Education UI gate.
    [[nodiscard]] bool isEducationVersion();

    // Detects the module version and selects a profile. Returns false when no
    // profile validates against the live module (the client then stays inert
    // instead of calling wrong addresses).
    bool selectProfile();

    // The raw version string read from the module's VS_VERSIONINFO, e.g.
    // "1.26.70.3". Empty when it could not be read.
    [[nodiscard]] std::string_view moduleVersion();

    // Runs the pure-read validation for one profile (Tag vtables + getId thunk
    // shape). Used both for the initial choice and for --version fallbacks.
    [[nodiscard]] bool validateProfile(const Profile& p, std::string* why);

} // namespace mc::game
