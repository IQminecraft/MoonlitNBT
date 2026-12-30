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
        // Dimension vtable slot13 -> BlockSource* (findings
        // block-raycast: useItemOn/startDestroyBlock consume it).
        // Education's Dimension vtable sits one slot earlier
        // (getLevel 0x158), so its BlockSource slot is 0x60.
        std::ptrdiff_t dimensionBlockSourceSlot{0x68};
        // BlockLegacy-embedded HashedString (block identifier):
        // hash+0x00, string/data+0x08, size+0x18, cap+0x20,
        // kind+0x28 (findings block-raycast 2026-12-20).
        std::ptrdiff_t legacyHashedString{0xe8};
        std::ptrdiff_t actorPosition{0x248};  // Vec3*
        // First 14 bytes of entitySpawn. 70/71/Education pin the /summon
        // entry wrapper; Preview has no wrapper, so its profile pins the
        // spawn core directly and carries the core prologue instead.
        std::array<std::uint8_t, 14> spawnPrologue{
            0x56, 0x57, 0x48, 0x83, 0xEC, 0x48, 0x48,
            0x8B, 0x84, 0x24, 0x80, 0x00, 0x00, 0x00};
    };

    // TickFreeze layout. Defaults are the measured 1.26.71.01
    // values; Preview / Education override the fields measured to
    // differ (2026-12-21, findings-tick-freeze-preview-education.md).
    // Signature pointers are null on 71 (the module carries the 71
    // signature strings); other builds pin their own prologue bytes.
    // A null neighbor/named/commandBlock address means that gate
    // was not identified on the build: the module then runs
    // partial (those updates are not gated) and says so in the log.
    struct TickFreezeOffsets {
        std::ptrdiff_t ciMinecraft{0x1e0};    // ClientInstance -> Minecraft*
        std::ptrdiff_t mcSimTimer{0xf8};      // Minecraft -> sim Timer*
        std::ptrdiff_t mcRealTimer{0x100};    // Minecraft -> real Timer*
        std::ptrdiff_t timerStepping{0x28};   // Timer mSteppingTick
        std::ptrdiff_t actorRemoved{0x299};   // Actor removed flag
        std::ptrdiff_t playerGameMode{0xae0}; // Player -> GameMode*
        // ItemUseOnActor dispatch capture layout.
        std::ptrdiff_t captureTransaction{0x00};
        std::ptrdiff_t capturePlayer{0x08};
        std::ptrdiff_t captureTarget{0x18};
        std::ptrdiff_t transactionAction{0x70}; // 1 = attack
        std::ptrdiff_t transactionClick{0xec};  // Vec3 click pos
        // ServerLevel vtable slots checked before Step is trusted.
        std::ptrdiff_t levelTickSlot{0x3c0};
        std::ptrdiff_t serverLevelTickSlot{0xcd0};
        // Preview's emplace helper takes the registry and resolves
        // the ActorTickNeeded storage itself (hash 0x2744aa41);
        // storageGetter is that same resolve function so the
        // detour can record the storage for stripping. On 71 /
        // Education the emplace argument already is the storage.
        bool emplaceArgIsRegistry{false};
        std::uintptr_t actorTickStorageGetter{0};
        // Per-build prologue signatures (null = 71 default).
        const char* sigMinecraftUpdate{nullptr};
        const char* sigLevelSubtick{nullptr};
        const char* sigBlockTickQueue{nullptr};
        const char* sigNeighborQueue{nullptr};
        const char* sigBlockEntityTick{nullptr};
        const char* sigNamedTickQueue{nullptr};
        const char* sigCircuitTick{nullptr};
        const char* sigCommandBlock{nullptr};
        const char* sigFallingBlock{nullptr};
        const char* sigActorTickEmplace{nullptr};
        const char* sigAttackDispatch{nullptr};
        const char* sigCircuitEvaluate{nullptr};
        const char* sigCircuitUpdate{nullptr};
        const char* sigCircuitFlush{nullptr};
        // Partner-block protection (2026-12-22): the
        // BlockSource::setBlock wrapper signature is the
        // same byte pattern on 71 / Preview / Education
        // (only the cookie disp32 and the core call rel32
        // move), so it lives in the module. getBlock
        // differs on Preview, hence the override here.
        const char* sigBlockSourceGetBlock{nullptr};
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

        // ------------------------------------------------- flat layers
        // FlatLayers module (1.26.71.01 only; 0 elsewhere, where the
        // module is inert and shows 無効). flatPresetToJson is the
        // options-struct -> JSON conversion (RVA 0x8082930, sole
        // caller preset application 0x20d3e2d); the detour calls it,
        // then substitutes our JSON parsed with the game's own
        // Json::Reader (ctor 0xcd60 / parse 0xd2d0 / dtor 0xcf60)
        // into a tmp Json::Value (0x10 bytes), move-assigns it over
        // the output (0x19b0) and destroys the tmp (0x10e0).
        // Findings: findings-flat-world-presets-abi.md (doc 142).
        std::uintptr_t flatPresetToJson;
        std::uintptr_t jsonReaderCtor;
        std::uintptr_t jsonReaderParse;
        std::uintptr_t jsonReaderDtor;
        std::uintptr_t jsonValueMoveAssign;
        std::uintptr_t jsonValueDtor;

        // ------------------------------------------------- tick freeze
        // TickFreeze module (71 / Preview full, Education partial;
        // 0 elsewhere, where the module is inert and auto-OFFs). Minecraft::setSimTimePause
        // (RVA 0x1e576f0) / isSimTimePaused (RVA 0x1e57b70), the
        // official pause path: sim Timer mSteppingTick 0.0 freezes,
        // writing 1.0f steps one tick. Byte-verified against the
        // findings signatures before every first call
        // (findings-tick-freeze-write-side.md).
        // minecraftUpdate (RVA 0x1e54bd0) is hooked to capture the
        // INTEGRATED SERVER's Minecraft instance: client and server
        // have separate Minecraft instances and sim Timers, so
        // pausing the client alone left block updates running
        // (findings-tick-freeze-server-instance.md, 2026-12-21).
        std::uintptr_t setSimTimePause{0};
        std::uintptr_t isSimTimePaused{0};
        std::uintptr_t minecraftUpdate{0};
        // Block-update gate (2026-12-21, findings-tick-freeze-
        // block-update.md): TickFreeze no longer pauses the sim
        // (that also stopped authoritative player actions, so
        // placed/broken blocks reverted on resume). Instead it
        // gates the update processors below while the sim keeps
        // running. All byte-verified before hooking.
        // levelSubtick (RVA 0x2b3f910) is hooked for Step;
        // serverLevelVtable (RVA 0x103a8cd0) discriminates the
        // server Level, checked via slot +0x3c0 == levelTick
        // (RVA 0x2b3f4c0) and slot +0xcd0 == serverLevelTick
        // (RVA 0x20842a0).
        std::uintptr_t levelSubtick{0};
        std::uintptr_t levelTick{0};
        std::uintptr_t serverLevelTick{0};
        std::uintptr_t serverLevelVtable{0};
        // Pending + random tick queues (chunk+0x130/+0x138).
        std::uintptr_t blockTickQueueProcess{0};
        // neighbor_changed_queue (chunk+0x1a8).
        std::uintptr_t neighborQueueProcess{0};
        // LevelChunk::tickBlockEntities.
        std::uintptr_t blockEntityTick{0};
        // Named (script) tick queue (chunk+0x140).
        std::uintptr_t namedTickQueueProcess{0};
        // Circuit/redstone tick, sole caller is the
        // "Level - tick redstone" scope in Level subtick.
        std::uintptr_t circuitTick{0};
        // CommandBlockSystem ECS execute.
        std::uintptr_t commandBlockSystemExecute{0};
        // FallingBlockNormalTickSystem ECS impl
        // (descriptor vtable slot +0x28).
        std::uintptr_t fallingBlockSystemExecute{0};
        // FallingTimeKeep module: per-entity falling_block tick
        //   void tick(FallingBlockActor* this, void* arg2)
        // 71 RVA 0x51f3600 / 70 RVA 0x51ce150. The detour resets
        // the Time dword at this+fallingBlockTime (0x3f4 on both;
        // inc at entry+0x1fd, cmp 601 at +0x7ea, cmp 101 at
        // +0xa5d, all byte-checked at install) before the
        // original runs, so the timeout delete is never reached
        // while falling/landing/placement stay vanilla. 0 on
        // other builds, where the module auto-OFFs.
        // Findings: findings-falling-block-time-keep.md.
        std::uintptr_t fallingBlockTick{0};
        std::ptrdiff_t fallingBlockTime{0x3f4};
        // TpNoLimit / EffectNoLimit modules (2026-12-22,
        // extended to 70/Preview/Education the same day):
        // commandPositionGetPosition is the shared
        // CommandPosition::getPosition equivalent whose
        // +/-30,000,000 clamp sequences the module NOPs out.
        // tpClampKind selects the clamp codegen: 1 = packed
        // form, four sequences at +0x2c2/+0x2eb/+0x347/+0x3b2
        // (70 RVA 0x2741970, 71 RVA 0x2766990, Preview RVA
        // 0x80ba0c0 -- identical code/offsets, only the disp32s
        // to the .rdata constants move, and the module verifies
        // those constants really are -/+30M); 2 = Education
        // scalar form, six per-axis sequences (RVA 0x60662c0).
        // effectAmplifierLimitImm is the imm32 of
        // `cmp edx, 0x100` in the /effect wrapper, rewritten
        // to 0x10000 so amplifier 0..65535 passes (70 RVA
        // 0xa6f2b89, 71 RVA 0xa718d09, Preview RVA 0xa6117a9,
        // Education RVA 0x757e50d). 0 elsewhere, where the
        // modules auto-OFF. Findings:
        // findings-tp-coordinate-limit.md /
        // findings-effect-level-limit.md /
        // findings-tp-effect-preview-education.md.
        std::uintptr_t commandPositionGetPosition{0};
        int tpClampKind{0};
        // /tp execute function. TpNoLimit also NOPs its
        // outOfWorld je (test al,al; je) and far je
        // (cmp eax,2; je) at tpGateOutOffset/tpGateFarOffset:
        // with only the coordinate clamp lifted, destinations
        // past +/-30M still failed at those gates (2026-12-22
        // in-game report). Exec RVA / gate offsets: 70
        // 0xa66e930 +0x1667/+0x16c1, 71 0xa694ab0 same,
        // Preview 0xc7f60e0 +0x1657/+0x16ac, Education
        // 0x753b0c0 +0x1493/+0x14ea.
        std::uintptr_t teleportCommandExec{0};
        std::ptrdiff_t tpGateOutOffset{0};
        std::ptrdiff_t tpGateFarOffset{0};
        std::uintptr_t effectAmplifierLimitImm{0};
        // ItemLockBypass module (2026-12-28,
        // findings-item-lock.md): the two generic CompoundTag
        // key-lookup primitives every minecraft:item_lock check
        // in the process goes through (all 55 string xrefs on 71
        // are inline expansions calling one of these):
        //   itemLockKeyExists(self, key) -> Tag* / nullptr
        //     (type 0xff child treated as missing)
        //   itemLockGetByte(self, key)   -> ByteTag* or nullptr
        //     (only when the child's type byte is 1)
        // The module's detours return nullptr when the key is
        // "minecraft:item_lock" (len 0x13) and forward to the
        // trampoline otherwise, so the lock is invisible to every
        // check (client, Molang, scripts, integrated server)
        // while putByte / save keep writing the real key.
        // 71 RVA 0x3c9f310 / 0x3c9f410; Preview RVA 0x4a9b280 /
        // 0x4a9b380; Education RVA 0xb8d3d0 / 0xb8d4d0 (body
        // byte-identical on 71 and Education except call rel32s;
        // verified before hooking). 0 elsewhere (1.26.70.03 /
        // 1.26.63.01 unpinned) -- the module auto-OFFs there.
        std::uintptr_t itemLockKeyExists{0};
        std::uintptr_t itemLockGetByte{0};
        // Entity tick gate (2026-12-21, findings-tick-freeze-
        // entity-damage.md): ActorTickNeededComponent emplace
        // helper (RVA 0x37bbb90), called by chunk tick and
        // GlobalActorLegacyTickSystem to designate entities
        // for ticking. Gating it (player exempt) plus
        // stripping existing designations via the storage
        // erase (inner storage vtable RVA 0x102aff50 slot
        // +0x10 = RVA 0xc9ab70; the outer shared wrapper
        // vtable 0x1029eec0 pinned before 2026-12-21 never
        // matched a live storage, so stripping was a no-op)
        // stops non-player entity tick.
        std::uintptr_t actorTickNeededEmplace{0};
        std::uintptr_t actorTickNeededStorageVtable{0};
        std::uintptr_t actorTickNeededStorageErase{0};
        // ItemUseOnActor transaction dispatch lambda
        // (RVA 0x32f9040): capture {transaction, player,
        // result*, target}; transaction+0x70 action type
        // (1 = attack -> GameMode vtable slot +0x78 with
        // target and click pos at transaction+0xec).
        // TickFreeze queues attacks while frozen and
        // replays them on step/resume.
        std::uintptr_t itemUseOnActorDispatch{0};
        // Redstone propagation gate (2026-12-21): gating
        // CircuitSystem tick alone leaked, because circuit
        // evaluation also runs synchronously from Level
        // tick / Level circuit flush wrappers. The common
        // evaluate (RVA 0x20e9d80) and its two flush
        // wrappers (RVA 0x20e9bf0 / 0x20ea5a0, which also
        // drain pending component queues at circuit
        // +0x78 / +0x278) are gated too; pending changes
        // stay queued and evaluate on step/resume.
        std::uintptr_t circuitEvaluate{0};
        std::uintptr_t circuitUpdate{0};
        std::uintptr_t circuitFlush{0};
        // Partner-block chain-break protection
        // (2026-12-22, findings-tick-freeze-partner-
        // block.md): door / bed / piston partner removal
        // does not go through the neighbor queue; it runs
        // synchronously inside the outer setBlock (legacy
        // neighborChanged vtable slot +0x258 and/or the
        // component permutation dispatch, both ending in a
        // nested BlockSource::setBlock to air). The
        // setBlock wrapper (BlockSource vtable slot +0x108
        // on 71 / Preview, +0x100 on Education; 71 RVA
        // 0x3fe9e80, Preview RVA 0x4a778b0, Education RVA
        // 0x759770) is hooked optionally: while frozen, a
        // nested air setBlock of a partner-family block
        // adjacent to a same-family removal is deferred
        // and replayed on step/resume. blockSourceGetBlock
        // (vtable slot +0x10 on all three builds; 71 RVA
        // 0x3fe99c0, Preview RVA 0x4a77230, Education RVA
        // 0x759240) validates the source and reads the
        // current block id. 0 = protection unavailable on
        // the build; TickFreeze itself still runs.
        std::uintptr_t blockSourceSetBlock{0};
        std::uintptr_t blockSourceGetBlock{0};
        // Per-build offsets / signatures (71 defaults).
        TickFreezeOffsets tickFreeze;
        // Entity NBT (2026-12-21): Actor save/load common
        // functions, found via FallDistance/PortalCooldown/
        // Invulnerable string xrefs (save writes them, load
        // reads them; load is the Actor vtable entry present
        // in every derived vtable). save(actor, CompoundTag*)
        // fills the compound; load(actor, CompoundTag*,
        // DataLoadHelper*) returns bool. 0 = unsupported.
        // Write-back additionally needs dataLoadHelperVtable
        // (71 only), so Preview/Education are display-only.
        std::uintptr_t actorSave{0};
        std::uintptr_t actorLoad{0};
        const char* actorSaveSig{nullptr};
        const char* actorLoadSig{nullptr};

        // CompoundTag clone:
        //   unique_ptr<CompoundTag>* fn(const CompoundTag* src,
        //                               unique_ptr<CompoundTag>* out)
        // 1.26.71.01 RVA 0x3ca0950 (verified 2026-12-21 after a
        // crash: this was misidentified as a Block -> BlockState
        // tag conversion and called with a Block*, which walks
        // src+0x08 as a std::map header and faults at RVA
        // 0x3cad18d). Never pass a Block*. 0 elsewhere.
        std::uintptr_t compoundTagClone{0};
        // Default DataLoadHelper vtable for BlockActor::load
        // (slot1: load(this, Level*, CompoundTag*, helper)). The
        // chunk-load caller builds it on the stack as vtable +
        // zeroed fields; slot+0x80 returns 0 (not the legacy 3).
        // 1.26.71.01 RVA 0x103ab8c0; 0 elsewhere (BE edit off).
        std::uintptr_t dataLoadHelperVtable{0};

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

        // minecraft:agent gate branches inside the agent spawn body
        // (71: 0x32db5b0, 70: 0x32b60f0; gates at +0x72 / +0xa4,
        // byte-identical je rel32 on both). Gate 1 is
        // isEducationEditionLevel(), gate 2 isCodeBuilderEnabled --
        // both false in a normal world, so agent spawn is rejected
        // there even with the owning player as spawner. EntityList
        // agent clicks NOP these two branches for the duration of
        // the spawn call only (bytes verified, restored after), so
        // the education flags themselves are never touched.
        // 0 elsewhere (Education passes its gates natively; Preview
        // branch sites unpinned, agent spawn there stays gated).
        std::uintptr_t agentGate1;
        std::uintptr_t agentGate2;

        // Education-command registration gate: the je that skips the
        // whole education command block (ability / codebuilder /
        // getchunkdata / ... / worldbuilder) in the all-commands
        // registration function when isEducationEditionLevel() is
        // false (71: RVA 0x271aded, 70: RVA 0x26f5dcd; both
        // `84 c0 74 59 48 8b b5 98 01 00 00`, unique in .text).
        // The registry is rebuilt on world entry, before the
        // CodeBuilder module's runtime gate hooks can be armed, so
        // /codebuilder was never registered in a normal world even
        // with the hooks on (/agent registers unconditionally).
        // CodeBuilder NOPs this je while ON -- applied in onEnable,
        // i.e. before world entry when toggled on the menu or
        // restored from config at inject -- and restores it on OFF.
        // 0 elsewhere (Education registers natively; Preview
        // unpinned), where no patch is attempted.
        std::uintptr_t codebuilderRegGate;

        // Immediate mask byte of the AvailableCommands serializer's
        // visibility filter: `testb $0x14, 0xbc(%rax)` (node+0xbc =
        // command flags low byte) then je to include the command in
        // the payload sent to the client. /codebuilder registers
        // with flags=4 and /agent with flags=6, so even after the
        // registration je above is NOPed they are filtered out of
        // AvailableCommands and never reach client completion
        // (in Education the registration helper clears flag bits
        // 1-3, which is why they show there). CodeBuilder rewrites
        // the mask 0x14 -> 0x10 while ON (bit2 commands included,
        // bit4 commands like help stay hidden) and restores it on
        // OFF. Pattern `f6 80 bc 00 00 00 14 74 47` is unique in
        // .text on both retail builds (71: testb RVA 0x26f64a0,
        // mask byte 0x26f64a6; 70: testb RVA 0x26d1480, mask byte
        // 0x26d1486). 0 elsewhere, where no patch is attempted.
        std::uintptr_t codebuilderAvailMask;

        // Direct Code Builder screen opener (71: RVA 0xee7d70,
        // 70: RVA 0xec2e00; prologues byte-identical):
        //   shared_ptr<Screen>* open(void* game, shared_ptr<Screen>* out,
        //                            int mode = 2)
        // Builds the "code.code_screen" screen and pushes it; there
        // is no education gate inside, so the CodeBuilder module's
        // "Open Code Builder" button calls it directly instead of
        // relying on /codebuilder (whose origin-kind flags block
        // player-issued commands -- see codebuilderFlagsClearGate).
        // `game` comes from obj = *(LocalPlayer+0xdb0), then
        // vcall(obj, vtable+0x648); both call sites in the exe use
        // exactly that chain on 70 and 71 (measured 2026-12-19:
        // 71 callers 0x1c490db/0x35d50ab, 70 0x1c240bb/0x35afbeb,
        // the second of each loading [player+0xdb0] first). The out
        // shared_ptr is released by the caller with the standard
        // MSVC _Ref_count_base sequence (uses at control+8, weaks
        // at control+0xc, vtable[0]=destroy, vtable[1]=delete).
        // 0 elsewhere (Preview/Education/63 unpinned): the button
        // logs a warning and does nothing there.
        std::uintptr_t codebuilderOpenScreen;
        // obj = *(LocalPlayer+off), inner = *(game+off). Preview
        // is +8 on both (display path 0x1d88890 loads
        // [player+0xdb8]; opener 0x1588e5f loads [game+0x158]).
        std::uintptr_t codebuilderPlayerObjOffset = 0xDB0;
        std::uintptr_t codebuilderGameInnerOffset = 0x150;

        // Screen-layout function the opener chain calls with the
        // freshly created root control (71: RVA 0xe94710, 70:
        // RVA 0xe6f7a0; prologues identical for 0x1d bytes).
        // Retail resource packs carry NO "code.code_screen" JSON UI
        // definition (verified 2026-12-19: no code_screen in any
        // pack), so root-control creation returns null and this
        // function dereferences it unchecked -- exception
        // 0xc0000005 at RVA 0x5e9e7a5 on 71, real-hardware crash
        // 2026-12-19 23:40 JST. The module hooks this only for the
        // duration of the opener call and skips it when
        // [arg2+8] (the root control) is null, turning the crash
        // into a warning. 0 elsewhere: the button refuses to open
        // without the guard.
        std::uintptr_t codebuilderScreenLayout;

        // Flags-clear je in the command registration helper
        // (71: RVA 0x26d5459, 70: RVA 0x26b0439; identical context
        // `40 84 f6 74 0f 41 81 e5 f1 ff 00 00 ...`): when the
        // education-service condition in sil is true the helper
        // clears flag bits 1-3 (`and r13d, 0xfff1`) of every
        // command it registers. In a normal world sil is false, so
        // /agent keeps flags=6 and /codebuilder flags=4, and the
        // origin-kind check (bit2) rejects player-issued commands
        // with the permission-level error even after the
        // registration gate and AvailableCommands mask are patched
        // (real-hardware report 2026-12-19). CodeBuilder NOPs this
        // je while ON -- applied in onEnable, before world entry,
        // restored on OFF -- so registration always clears bits
        // 1-3 like Education. The permission=1 requirement on
        // /agent is NOT touched by this and remains. 0 elsewhere.
        std::uintptr_t codebuilderFlagsClearGate;

        // Existing-agent reuse branch in the agent spawn body
        // (71: RVA 0x32db86f, 70: RVA 0x32b63af; context
        // `48 85 c0 74 0d 80 b8 99 02 00 00 00`): the spawn body
        // first searches for the owner's existing agent; je (not
        // found) goes to fresh creation, fall-through reuses the
        // found agent -- that reuse is the whole 1-agent limit.
        // MultiAgent rewrites 74 0d -> eb 0d so creation always
        // runs. Only while CodeBuilder+MultiAgent are ON; restored
        // otherwise. Note the AgentID slot is single: command
        // targeting still addresses only the newest agent. 0
        // elsewhere.
        std::uintptr_t agentReuseGate;

        // Same reuse branch in the /agent create command
        // (71: RVA 0x2723c51, 70: RVA 0x26fec31; context
        // `48 85 c0 0f 84 cf 00 00 00 49 89 c7`): je (no existing
        // agent) jumps to creation, fall-through reuses. MultiAgent
        // rewrites 0f 84 cf000000 -> e9 cf000000 90 (jmp + nop) so
        // /agent create always creates. Same ON/OFF discipline and
        // newest-only targeting caveat as agentReuseGate. 0
        // elsewhere.
        std::uintptr_t agentCreateReuseGate;

        // WebView enablement for the Code Builder screen (案A,
        // findings-codebuilder-webview.md, re-verified 2026-12-20
        // on both retail builds). The screen, bindings and URL
        // generation all exist in retail, but a platform singleton
        // gate (vtable +0x9b0, a `xor eax,eax; ret` false stub in
        // retail) stops three things: WebviewSystem creation at
        // startup (71 fn 0x2111ab0 je 0x2111f21; 70 fn 0x20eca90
        // je 0x20ecf01), web_view_renderer drawing every frame
        // (71 0x2556d80 je 0x2556ed7; 70 0x2531d60 je 0x2531eb7),
        // and code_screen options registration (not required for
        // display). So the pushed screen stayed invisible and its
        // HTML never loaded: the controller ctor's navigate found
        // holder+0x60 (WebviewSystem*) null and silently did
        // nothing. CodeBuilder therefore, while ON and on every
        // Open press (the button works while OFF):
        //   1. swaps the singleton vtable+0x9b0 slot to the exe's
        //      own return-true stub (original saved, restored on
        //      OFF / eject; left alone when already true), and
        //   2. creates WebviewSystem into holder+0x60 when null,
        //      replicating the startup sequence exactly (game
        //      allocator 0xd0 bytes, base ctor with a moved
        //      std::string{"WebviewSystem"}, derived vtable,
        //      +0x88..+0xd0 zeroed except [+0xb8]=[holder+0x30]).
        // The singleton is a NonOwnerPointer triple in .data
        // (alive ptr at -0x10, control at -0x8, object ptr at
        // webviewGateSingleton); the object is resolved at
        // runtime and its vtable followed, never pinned.
        // The holder comes from root->[+0x20]+0x18's embedded lock
        // (vtable+0x10), the same path the navigate getter uses
        // (71 0x2e3d190 / 70 0x2e18160), where root is the UI root
        // control at controller+0xbf0 -- NOT the opener's game
        // argument (real-hardware failure 2026-12-20: feeding the
        // game object in made holder acquisition fail every time,
        // because [game+0x20] is not the getter's inner object).
        // The root only exists once the controller ctor runs, so
        // system creation happens in a hook on the controller's
        // navigate function (webviewNavigate: 71 0x168fa00 /
        // 70 0x166aa70, prologue byte-identical), installed while
        // ON and around the Open press while OFF; the detour
        // creates the system from [controller+0xbf0] and then
        // calls the original navigate, so instance creation, URL
        // load and delegate registration proceed in exe order.
        // Both stubs are unique
        // byte patterns at the same RVA on 70 and 71
        // (false 31 c0 c3 at 0x80fa0, true b8 01 00 00 00 c3 at
        // 0x1161d0, the latter referenced by thousands of
        // vtables, so it is a CFG-valid indirect-call target).
        // The created WebviewSystem is game-owned and is NOT
        // destroyed on OFF (live instances may reference it);
        // only the gate slot is restored. 0 elsewhere
        // (Education creates it natively; Preview unpinned),
        // where the screen keeps its previous behaviour.
        std::uintptr_t webviewGateSingleton;
        std::uintptr_t webviewGateTrueStub;
        std::uintptr_t webviewSystemVtable;
        std::uintptr_t webviewSystemBaseCtor;
        std::uintptr_t webviewNavigate;
        // Holder init step (71 0x1281cf0 / 70 0x125cd60): the
        // startup function that creates the WebView holder
        // (0x108 object, ctor 71 0x2111ab0 / 70 0x20eca90) and
        // stores it at inner+0x16b0, where inner=[root+0x20].
        // It is gated by the embedded object's vtable+0x38
        // (education check), so in retail the holder itself --
        // not just WebviewSystem -- never exists and the
        // navigate getter's lock returns empty (real-hardware
        // 2026-12-20 01:16: alivePtr=0 on every retry).
        // CodeBuilder calls this init step late with the
        // +0x38 slot temporarily swapped to the return-true
        // stub. Arg: struct { void* unused; void* inner;
        // string_view* name; } (name is overwritten by the
        // callee when it does not match). 0 elsewhere.
        std::uintptr_t webviewHolderInit;
        // Companion-origin service (Code Builder's real command path,
        // Education 26.34 docs 112/113). 71 counterparts:
        //   factory 0x267f080(owner, shared_ptr<service>*)
        //   payload 0x2682d90(service, std::string* json)
        //   set-response-callback 0x26860e0(service, callback*)
        // The service object itself is 0x267f080's allocation
        // (0x6f8 bytes). The owner is locked from
        // [root+0x20]+0x18 vtable+0x30; the WebView holder is the
        // same object's vtable+0x10 lock. 0 elsewhere (unpinned).
        std::uintptr_t companionServiceFactory;
        std::uintptr_t companionPayloadHandler;
        std::uintptr_t companionSetResponseCallback;
        // Function-wrapper vtable capturing the platform WebView for
        // response delivery (71 0x1029a080, loaded by setup at
        // 0x9409ea). The wrapper's slots 0/8 copy/move the captured
        // shared_ptr, 0x10 invokes, 0x20 destroys.
        std::uintptr_t companionResponseCallbackVtable;

        // Live chat/command send without a ChatScreen (70/71,
        // measured 2026-12-20 from sendChat 70 0x15ea060 /
        // 71 0x160eff0, byte-identical shape). The captured
        // ChatScreen dies when the chat screen closes (02:33
        // deadc0de crash), so sendLine() instead replicates
        // sendChat's tail from the live ClientInstance:
        //   name    = string at LocalPlayer+0xc00
        //   sender  = CI vcall +0x840, send = sender vcall +0x10
        //   idStr   = CI vcall +0x3b8 (out std::string)
        //   xuidStr = shared object from CI vcall +0x4c8; when
        //             its vcall +0x18 is false, the string its
        //             vcall +0xa8 returns (empty otherwise)
        //   packet  = textPacketFactory(out, &name, &line,
        //             &emptyOptional, &xuidStr, &idStr), 0x100 bytes
        //   after send: packet[0] = textPacketBaseVtable, then
        //             textPacketDtor(packet + 0x30)
        // gameSizedDelete is the sized operator delete the exe's
        // own std::string cleanups call (ptr, capacity + 1),
        // used to free the idStr buffer the game allocated.
        // 0 elsewhere: sendLine keeps the captured-ChatScreen
        // path there instead of guessing.
        std::uintptr_t textPacketFactory;
        std::uintptr_t textPacketDtor;
        std::uintptr_t textPacketBaseVtable;
        std::uintptr_t gameSizedDelete;

        // Slash-command execution (70/71, measured 2026-12-20).
        // A typed slash line NEVER becomes a TextPacket: onSend
        // (71 0x1685fa0 / 70 0x1661010) branches on the leading
        // '/' (71 0x16861df) into slashCommandHandler
        // (71 0x772d4e0 / 70 0x77082b0), which parses locally,
        // executes locally when the integrated-server conditions
        // hold, and otherwise sends a CommandRequestPacket.
        // Sending "/agent ..." as a TextPacket (the previous
        // sendLine behaviour) is therefore a no-op in game.
        //   slashCommandHandler(std::string* line,
        //                       NonOwner<ClientInstance>* triple)
        // The triple is {aliveFlag*, control*, ci*} copied from
        // the ChatScreen controller at +0x48/+0x50/+0x58, with
        // the control uses count (+8) incremented; it stays
        // valid after the chat screen closes while *alive == 1.
        //
        // When no triple was captured (chat never sent from),
        // commandExecute reproduces the handler's local-execute
        // tail from the live ClientInstance:
        //   obj    = CI vcall +0x468 out-triple, obj = triple.ci
        //   holder = [obj + 0xd8]  (registry = [holder + 0x10])
        //   origin = gameAllocator (global -> object, vcall +8)
        //            allocating 0x28 bytes; vtable base, then
        //            commandOriginUuidInit(origin + 8, 0), then
        //            vtable final; origin+0x18 =
        //            *commandOriginPlayerFn(localPlayer),
        //            origin+0x20 = [localPlayer + 0x200]
        //   commandExecute(holder, &out, &originPtr, &line,
        //                  version 0x39, internal 0)
        // The wrapper takes ownership of origin (it zeroes
        // originPtr and destroys the origin); out's first byte
        // is the result byte the handler reads. 0 elsewhere:
        // slash lines keep the legacy captured-ChatScreen path.
        std::uintptr_t slashCommandHandler;
        std::uintptr_t commandExecute;
        std::uintptr_t commandOriginVtableBase;
        std::uintptr_t commandOriginVtableFinal;
        std::uintptr_t commandOriginUuidInit;
        std::uintptr_t commandOriginPlayerFn;
        std::uintptr_t gameAllocatorGlobal;

        // ------------------------------------------------- menu mouse sinks
        //
        // The menu UI's mouse buttons do NOT arrive through window
        // messages: Xbox GameInput polling (71: RVA 0x8e3c80) reads the
        // physical button bitmask every frame and feeds the same two
        // sinks as the WndProc button handler (findings-menu-input-path
        // .md, 2026-12-19). That is why the settings panel click-through
        // survived the LL hook, the window subclass and Raw Input
        // removal. The render bridge hooks both sinks and drops events
        // whose cursor is inside the published panel rectangle:
        //   uiMouseButton(buttonMinus1, down)        -> OreUI/cohtml
        //   inputFeed(device, button, down, x, y, ...) -> input queue
        // inputDeviceA is the menu (non-grab) device object; the grab
        // device is never touched, so in-world attack is unaffected.
        // 0 on builds where they were not pinned: the hooks stay off
        // and the panel keeps the older message-side guards only.
        std::uintptr_t uiMouseButton;
        std::uintptr_t inputFeed;
        std::uintptr_t inputDeviceA;
        // Preview split the feed: the menu side is a deviceA-specialised
        // function with no device argument (inputFeedA), and
        // uiMouseButton is inlined into its producers there, so only
        // the queue side can be hooked. Education has no GameInput and
        // no ui sink at all; its feed is the only path. inputFeedHasData
        // is false on Education, whose feed has no data argument
        // (arg8 is the flag, not arg9).
        std::uintptr_t inputFeedA;
        bool inputFeedHasData;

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

