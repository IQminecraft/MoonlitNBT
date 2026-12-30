//
// Moonlit NBT Client - per-build game profiles
//     1.26.63.01 / 1.26.70.03 / 1.26.71.01 / 1.27.0.22 (Preview) /
//     1.26.34.00 (Education)
//
// EVIDENCE for every value: each field carries a comment saying how it was
// obtained -- "measured" (read from a live process), "static" (derived by
// matching the pinned function of an older build into the new binary and then
// reading the function body) or "estimated" (a layout that works but was not
// independently confirmed). A field that is not pinned is written as 0 with an
// explicit "not pinned" comment, never as an unexplained zero.
//
#include "game_profile.hpp"

#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "education_logic.hpp"

#include <windows.h>

#include <format>
#include <string>

namespace mc::game {
    namespace {

        // ---------------------------------------------------- 1.26.63.01
        constexpr Profile k_1_26_63_01{
            .id = "1.26.63.01",

            // Tag family vtables (LIVE copy; verified by Tag::create's jump table).
            .compoundTagVtable  = 0x14F153D80,
            .listTagVtable      = 0x14F0AF120,
            .stringTagVtable    = 0x14F1541C0,
            .intTagVtable       = 0x14F153F60,
            .byteTagVtable      = 0x14F153D20,
            .shortTagVtable     = 0x14F154160,
            .floatTagVtable     = 0x14F153E40,
            .doubleTagVtable    = 0x14F153DE0,
            .byteArrayTagVtable = 0x14F153CC0,
            .intArrayTagVtable  = 0x14F153F00,
            .longTagVtable      = 0x14F153EA0,

            .tagSlotGetId    = 5,
            .tagSlotGetIdAlt = 25,
            .tagSlotWrite    = 2,

            .tagCreate       = 0x14296BEF0,
            .putTag          = 0x142964440,
            .listAdd         = 0x14296D120,
            .compoundCopy    = 0x142966BC0,
            .allocatorGlobal = 0x15233E1A8,

            .itemStackVtable   = 0x14F106910,
            .itemCtor          = 0x141ACBF40,
            .itemSetUserData   = 0x141ACC130,
            .itemCopy          = 0x141ACE520,
            .itemSave          = 0x141AD59E0,
            .itemFromTag       = 0x141AD5E80,
            .itemIdentifier    = 0x141A5EF00,

            .localPlayerVtables = {0x14F0C57D0, 0x14EFF8DD0, 0, 0, 0, 0},
            .slotGetSelectedItem = 77,

            .itemWeak         = 0x08,
            .itemUserData     = 0x10,
            .itemBlock        = 0x18,
            .itemAux          = 0x20,
            .itemCount        = 0x22,
            .itemWasPickedUp  = 0x25,
            .itemStackSize    = 0x80,

            .playerInventoryProxy = 0x5E0,
            .proxyHasInventory    = 0xB0,
            .proxyInventory       = 0xB8,
            .proxySelectedSlot    = 0x10,

            .compoundMapHeader = 0x08,
            .mapHeaderRoot     = 0x08,
            .nodeLeft          = 0x00,
            .nodeParent        = 0x08,
            .nodeRight         = 0x10,
            .nodeColor         = 0x19,
            .nodeKey           = 0x20,
            .nodeValue         = 0x40,
            .nodeStride        = 0x60,

            .listElemType = 0x20,
            .listFirst    = 0x08,   // live copy; the dead copy uses 0x28/0x30
            .listEnd      = 0x10,

            .tagPayload = 0x08,

            .addMessage  = 0x140E8BFF0,
            .msgCopyCtor = 0x140E990F0,
            .msgDtor     = 0x140E8C810,

            .guiScreenSize  = 0x40,
            .guiScaledSize  = 0x50,
            .guiScale       = 0x5C,
            .guiMultiplier  = 0x60,
            .guiMessages    = 0x150,

            .msgSize   = 0x110,
            .msgText   = 0x08,
            .msgTts    = 0x50,
            .msgAuthor = 0x70,
            .msgFull   = 0x90,
            .msgXuid   = 0xD8,
            .msgOpt1    = 0x28,
            .msgOpt1Has = 0x48,
            .msgOpt2    = 0xB0,
            .msgOpt2Has = 0xD0,

            .chatBoxVtable = 0x14F090F40,
            .chatSend      = 0x140E8CAC0,
            .boxString     = 0x18,

            .strItemStack      = 0x14F5AB335,
            .strClientInstance = 0x14F5E6E19,
            .strCompoundTag    = 0x14F5B9EB8,

            // The item registry was only pinned for 1.26.70.03 (the code that
            // walks the map is different enough in this build that the pattern
            // used to find it there does not match). The item list reports
            // itself unavailable here rather than walking a guessed offset.
            .tlsRegistrySlot    = 0,
            .tlsContextRegistry = 0,
            .defaultRegistry    = 0,
            .itemMapHead        = 0,
            .itemMapSize        = 0,
            .itemNodeNext       = 0,
            .itemNodeName       = 0,
            .itemNodeItem       = 0,

            .ctxSlotGetLineLength = 1,
            .ctxSlotDrawDebugText = 4,
            .ctxSlotFillRectangle = 16,
            .ctxSlotDrawText = 5,
            .textApi = 5,
            .textItemStride = 0x68,
            .textItemColor = 0x40,
            .textItemAlignment = 0x50,
            .textItemMeasure = 0x54,
            .textItemCaret = 0x5C,
            .textItemFlags = 0x60,
            .textItemVariant = 0x38,
            .ciSlotGuiData = 0,        // not pinned for this build
            .ciSlotGrab = 280,
            .ciSlotRelease = 281,
            .ciSlotRefocus = 282,
            .ciVtable = 0,             // not pinned: cursor-trust only, see instance.hpp
            .ciSlotLocalPlayer = 13,
            .ciGuiDataOutParam = false,
            // Not measured on this build: every field below stays 0 so the code
            // falls back explicitly (heap walk for GuiData, no LocalPlayer weak
            // member, no player->CI link) instead of reading a guessed offset.
            .ciGuiData = 0,
            .ciGuiDataControl = 0,
            .ciLocalPlayerWeak = 0,
            .ciMinecraftGame = 0,
            .playerClientInstance = 0,
            .guiVtable = 0,
            .guiVtableAlt1 = 0,
            .guiVtableAlt2 = 0,
            .guiClientMessages = 0,
            // Not pinned on this build: no authoritative write.
            .serverPlayerVtable = 0,
            .serverPlayerCtor = 0,
            .inventoryVtable = 0,
            .photoCheck = 0,
            .photoHas = 0,
            .entitySpawn = 0,   // not pinned on this build
            .uiMouseButton = 0, .inputFeed = 0, .inputDeviceA = 0,
        };

        // ---------------------------------------------------- 1.26.70.03
        //
        // Measured on the 1.26.70.03 instance.  Notable differences from the old
        // build, each verified against the code that uses it:
        //   * Tag::create's jump table now stores the vtables below (types 1..11).
        //   * allocator global moved to 0x1538E3BF8 (the mov rcx,[rip+..] in
        //     Tag::create).
        //   * LocalPlayer is 0x18 bytes further into the object AND the inventory
        //     proxy moved 0x5E0 -> 0x5F8 (measured in getSelectedItem itself).
        //   * GuiData's message vector moved 0x150 -> 0x178 and
        //     sizeof(GuiMessage) grew 0x110 -> 0x118 (measured in _addMessage and
        //     GuiMessage's copy constructor).
        constexpr Profile k_1_26_70_03{
            .id = "1.26.70.03",

            .compoundTagVtable  = 0x15044F710,
            .listTagVtable      = 0x15036C480,
            .stringTagVtable    = 0x150376ED0,
            .intTagVtable       = 0x150376E70,
            .byteTagVtable      = 0x150376DB0,
            .shortTagVtable     = 0x15044FA30,
            .floatTagVtable     = 0x150376E10,
            .doubleTagVtable    = 0x15044F770,
            .byteArrayTagVtable = 0x15044F6B0,
            .intArrayTagVtable  = 0x15044F830,
            .longTagVtable      = 0x15044F7D0,

            .tagSlotGetId    = 5,
            .tagSlotGetIdAlt = 25,
            .tagSlotWrite    = 2,

            .tagCreate       = 0x143C80690,
            .putTag          = 0x143C78BF0,
            .listAdd         = 0x143C818B0,
            .compoundCopy    = 0x143C7B370,
            .allocatorGlobal = 0x1538E3BF8,

            .itemStackVtable = 0x1503DE200,
            .itemCtor        = 0x14324A350,
            .itemSetUserData = 0x14321DED0,
            .itemCopy        = 0x14324A930,
            .itemSave        = 0x143257F60,
            .itemFromTag     = 0x143258420,
            .itemIdentifier  = 0x14322EFD0,

            .localPlayerVtables = {0x150381900, 0x1503A3F00, 0x1503E6280,
                                   0x150428D40, 0x1505B9170, 0},
            .slotGetSelectedItem = 77,

            .itemWeak         = 0x08,
            .itemUserData     = 0x10,
            .itemBlock        = 0x18,
            .itemAux          = 0x20,
            .itemCount        = 0x22,
            .itemWasPickedUp  = 0x25,
            .itemStackSize    = 0x80,

            .playerInventoryProxy = 0x5F8,
            .proxyHasInventory    = 0xB0,
            .proxyInventory       = 0xB8,
            .proxySelectedSlot    = 0x10,

            .compoundMapHeader = 0x08,
            .mapHeaderRoot     = 0x08,
            .nodeLeft          = 0x00,
            .nodeParent        = 0x08,
            .nodeRight         = 0x10,
            .nodeColor         = 0x19,
            .nodeKey           = 0x20,
            .nodeValue         = 0x40,
            .nodeStride        = 0x60,

            .listElemType = 0x20,
            .listFirst    = 0x08,
            .listEnd      = 0x10,

            .tagPayload = 0x08,

            .addMessage  = 0x141C0C0C0,
            .msgCopyCtor = 0x141C1B0C0,
            .msgDtor     = 0x141C0C940,

            .guiScreenSize  = 0x40,
            .guiScaledSize  = 0x50,
            .guiScale       = 0x5C,
            .guiMultiplier  = 0x60,
            .guiMessages    = 0x178,

            .msgSize   = 0x118,
            .msgText   = 0x08,
            .msgTts    = 0x50,
            .msgAuthor = 0x70,
            .msgFull   = 0x90,
            .msgXuid   = 0xD8,
            .msgOpt1    = 0x28,
            .msgOpt1Has = 0x48,
            .msgOpt2    = 0xB0,
            .msgOpt2Has = 0xD0,

            .chatBoxVtable = 0,              // filled in once located live
            .chatSend      = 0x141C0CBF0,
            .boxString     = 0x18,

            .strItemStack      = 0,
            .strClientInstance = 0,
            .strCompoundTag    = 0,

            // Item registry, measured with offline analysis and the
            // item-map finder signature from the 1.26.70.3 analysis notes.
            //   TLS slot dword        RVA 0x13910EE8
            //   context +0x28F8       ItemRegistry*
            //   .data default SharedPtr<RVA 0x139E3AD8>
            //   map at registry+0x98 (head), +0xA0 (size)
            //   node: _Next +0x00, name std::string +0x18, Item* (shared) +0x48
            .tlsRegistrySlot    = 0x153910EE8,
            .tlsContextRegistry = 0x28F8,
            .defaultRegistry    = 0x1539E3AD8,
            .itemMapHead        = 0x98,
            .itemMapSize        = 0xA0,
            .itemNodeNext       = 0x00,
            .itemNodeName       = 0x18,
            .itemNodeItem       = 0x48,

            .ctxSlotGetLineLength = 1,
            .ctxSlotDrawDebugText = 4,
            .ctxSlotFillRectangle = 16,
            .ctxSlotDrawText = 5,
            .textApi = 5,
            .textItemStride = 0x68,
            .textItemColor = 0x40,
            .textItemAlignment = 0x50,
            .textItemMeasure = 0x54,
            .textItemCaret = 0x5C,
            .textItemFlags = 0x60,
            .textItemVariant = 0x38,
            .ciSlotGuiData = 190,      // slot 13 is the LocalPlayer getter
            .ciSlotGrab = 280,
            .ciSlotRelease = 281,
            .ciSlotRefocus = 282,
            .ciVtable = 0x1505B31B0,   // RVA 0x105B31B0
            .ciSlotLocalPlayer = 13,
            .ciGuiDataOutParam = true, // slot 189/190 fill a 24-byte NonOwnerPointer
            // Measured 2026-12-19: getGuiData (RVA 0x7969380) reads the
            // shared_ptr<GuiData> member at CI+0x678/+0x680; the GuiData ctor
            // (RVA 0x1C097B0) stores the final vtables below. With these pinned
            // the CI path resolves GuiData and the heap walk never runs.
            .ciGuiData = 0x678,
            .ciGuiDataControl = 0x680,
            .ciLocalPlayerWeak = 0,
            .ciMinecraftGame = 0,
            .playerClientInstance = 0,
            .guiVtable = 0x15036CA40,
            .guiVtableAlt1 = 0x15036CA50, // +0x08
            .guiVtableAlt2 = 0x15036CAF8, // +0x28
            .guiClientMessages = 0,
            // Static analysis 2026-12-13 (findings-serverplayer-ctor-abi.md).
            .serverPlayerVtable = 0x150381900,   // RVA 0x10381900, slot 227 string ref
            .serverPlayerCtor   = 0x142062760,   // RVA 0x2062760, 20 integer args
            .inventoryVtable    = 0x1503EEE30,   // RVA 0x103EEE30, slot7 getItem
            .photoCheck         = 0x14315ACF0,   // RVA 0x315acf0
            .photoHas           = 0x1420CB5F0,   // RVA 0x20cb5f0
            .fallingBlockTick   = 0x1451CE150,   // RVA 0x51ce150 (71: 0x51f3600)
            .fallingBlockTime   = 0x3f4,
            .commandPositionGetPosition = 0x142741970, // RVA 0x2741970 (TpNoLimit)
            .tpClampKind                = 1,
            .teleportCommandExec        = 0x14A66E930, // RVA 0xa66e930 (TpNoLimit gates)
            .tpGateOutOffset            = 0x1667,
            .tpGateFarOffset            = 0x16c1,
            .effectAmplifierLimitImm    = 0x14A6F2B89, // RVA 0xa6f2b89 (EffectNoLimit)
            .entitySpawn        = 0x1426DD7F0,   // RVA 0x26dd7f0 (71: 0x2702810)
            .agentGate1         = 0x1432B6162,   // RVA 0x32b6162 je (education level)
            .agentGate2         = 0x1432B6194,   // RVA 0x32b6194 je (code builder)
            .codebuilderRegGate = 0x1426F5DCD,   // RVA 0x26f5dcd je (education cmd registration)
            .codebuilderAvailMask = 0x1426D1486, // RVA 0x26d1486 mask byte (AvailableCommands flags filter)
            .codebuilderOpenScreen = 0x140EC2E00, // RVA 0xec2e00 Code Builder screen opener
            .codebuilderScreenLayout = 0x140E6F7A0, // RVA 0xe6f7a0 screen layout (null-root guard)
            .codebuilderFlagsClearGate = 0x1426B0439, // RVA 0x26b0439 je (registration flags bits1-3 clear)
            .agentReuseGate     = 0x1432B63AF,   // RVA 0x32b63af je (spawn body existing-agent reuse)
            .agentCreateReuseGate = 0x1426FEC31, // RVA 0x26fec31 je (/agent create existing-agent reuse)
            .webviewGateSingleton = 0x153958CF8, // RVA 0x13958cf8 .data NonOwner object ptr (alive -0x10, ctrl -0x8)
            .webviewGateTrueStub  = 0x1401161D0, // RVA 0x1161d0 return-true stub (same RVA on 71)
            .webviewSystemVtable  = 0x1502718F8, // RVA 0x102718f8 WebviewSystem vtable
            .webviewSystemBaseCtor = 0x141124490, // RVA 0x1124490 base ctor(this, std::string&&)
            .webviewNavigate       = 0x14166AA70, // RVA 0x166aa70 controller navigate(this, &url); root at this+0xbf0
            .webviewHolderInit     = 0x14125CD60, // RVA 0x125cd60 holder init step (gate vtable+0x38, store inner+0x16b0)
            .textPacketFactory     = 0x14607E100, // RVA 0x607e100 TextPacket factory (sendChat tail)
            .textPacketDtor        = 0x141611F20, // RVA 0x1611f20 packet dtor helper (packet + 0x30)
            .textPacketBaseVtable  = 0x15034A960, // RVA 0x1034a960 base vtable stored before dtor
            .gameSizedDelete       = 0x1500BAE10, // RVA 0x100bae10 sized operator delete
            .slashCommandHandler   = 0x1477082B0, // RVA 0x77082b0 typed slash-line handler
            .commandExecute        = 0x1426EFC60, // RVA 0x26efc60 execute wrapper (holder,&out,&origin,&line,0x39,0)
            .commandOriginVtableBase  = 0x1503A4720, // RVA 0x103a4720 origin vtable before uuid init
            .commandOriginVtableFinal = 0x1503A4960, // RVA 0x103a4960 origin vtable after uuid init
            .commandOriginUuidInit    = 0x141DC9CD0, // RVA 0x1dc9cd0 uuid init (origin+8, 0)
            .commandOriginPlayerFn    = 0x141BB27D0, // RVA 0x1bb27d0 *(fn(player)) -> origin+0x18
            .gameAllocatorGlobal      = 0x1538E3BF8, // RVA 0x138e3bf8 allocator object ptr (vcall +8 alloc)
            .uiMouseButton      = 0x140B27CA0,   // RVA 0xb27ca0 (71: 0xb4cbe0)
            .inputFeed          = 0x140F256C0,   // RVA 0xf256c0
            .inputDeviceA       = 0x1539AC070,   // RVA 0x139ac070
            .inputFeedHasData   = true,
        };

        // ---------------------------------------------------- 1.26.71.01
        //
        // Static analysis 2026-12-18 (findings-moonlitnbt-sigs-71.md):
        // signature table 18/18 matches unchanged, all 38 fixed addresses
        // re-identified (functions by unique pattern, vtables by slot
        // fingerprint + Tag::create lea + getId thunk, globals by xref).
        // Struct offsets are carried over from 1.26.70.03: the ones embedded
        // in signatures / getSelectedItem / _addMessage were confirmed
        // unchanged, the rest are NOT yet verified in game.
        constexpr Profile k_1_26_71_01{
            .id = "1.26.71.01",

            .compoundTagVtable  = 0x150477940,
            .listTagVtable      = 0x1503946B0,
            .stringTagVtable    = 0x15039F100,
            .intTagVtable       = 0x15039F0A0,
            .byteTagVtable      = 0x15039EFE0,
            .shortTagVtable     = 0x150477C60,
            .floatTagVtable     = 0x15039F040,
            .doubleTagVtable    = 0x1504779A0,
            .byteArrayTagVtable = 0x1504778E0,
            .intArrayTagVtable  = 0x150477A60,
            .longTagVtable      = 0x150477A00,

            .tagSlotGetId    = 5,
            .tagSlotGetIdAlt = 25,
            .tagSlotWrite    = 2,

            .tagCreate       = 0x143CA5B40,
            .putTag          = 0x143C9E0A0,
            .listAdd         = 0x143CA6D60,
            .compoundCopy    = 0x143CA0820,
            .allocatorGlobal = 0x15390BBF8,

            .itemStackVtable = 0x150406440,
            .itemCtor        = 0x14326F810,
            .itemSetUserData = 0x143243390,
            .itemCopy        = 0x14326FDF0,
            .itemSave        = 0x14327D420,
            .itemFromTag     = 0x14327D8E0,
            .itemIdentifier  = 0x143254490,

            .localPlayerVtables = {0x1503A9B40, 0x1503CC140, 0x15040E4B0,
                                   0x150450F70, 0x1505E13A0, 0},
            .slotGetSelectedItem = 77,

            .itemWeak         = 0x08,
            .itemUserData     = 0x10,
            .itemBlock        = 0x18,
            .itemAux          = 0x20,
            .itemCount        = 0x22,
            .itemWasPickedUp  = 0x25,
            .itemStackSize    = 0x80,

            .playerInventoryProxy = 0x5F8,
            .proxyHasInventory    = 0xB0,
            .proxyInventory       = 0xB8,
            .proxySelectedSlot    = 0x10,

            .compoundMapHeader = 0x08,
            .mapHeaderRoot     = 0x08,
            .nodeLeft          = 0x00,
            .nodeParent        = 0x08,
            .nodeRight         = 0x10,
            .nodeColor         = 0x19,
            .nodeKey           = 0x20,
            .nodeValue         = 0x40,
            .nodeStride        = 0x60,

            .listElemType = 0x20,
            .listFirst    = 0x08,
            .listEnd      = 0x10,

            .tagPayload = 0x08,

            .addMessage  = 0x141C310E0,
            .msgCopyCtor = 0x141C400E0,
            .msgDtor     = 0x141C31960,

            .guiScreenSize  = 0x40,
            .guiScaledSize  = 0x50,
            .guiScale       = 0x5C,
            .guiMultiplier  = 0x60,
            .guiMessages    = 0x178,

            .msgSize   = 0x118,
            .msgText   = 0x08,
            .msgTts    = 0x50,
            .msgAuthor = 0x70,
            .msgFull   = 0x90,
            .msgXuid   = 0xD8,
            .msgOpt1    = 0x28,
            .msgOpt1Has = 0x48,
            .msgOpt2    = 0xB0,
            .msgOpt2Has = 0xD0,

            .chatBoxVtable = 0,              // filled in once located live
            .chatSend      = 0x141C31C10,
            .boxString     = 0x18,

            .strItemStack      = 0,
            .strClientInstance = 0,
            .strCompoundTag    = 0,

            // Item registry, measured with offline analysis and the
            // item-map finder signature (layout confirmed unchanged on 71).
            //   TLS slot dword        RVA 0x13938EE8
            //   context +0x28F8       ItemRegistry*
            //   .data default SharedPtr<RVA 0x13A0BAD8>
            //   map at registry+0x98 (head), +0xA0 (size)
            //   node: _Next +0x00, name std::string +0x18, Item* (shared) +0x48
            .tlsRegistrySlot    = 0x153938EE8,
            .tlsContextRegistry = 0x28F8,
            .defaultRegistry    = 0x153A0BAD8,
            .itemMapHead        = 0x98,
            .itemMapSize        = 0xA0,
            .itemNodeNext       = 0x00,
            .itemNodeName       = 0x18,
            .itemNodeItem       = 0x48,

            .ctxSlotGetLineLength = 1,
            .ctxSlotDrawDebugText = 4,
            .ctxSlotFillRectangle = 16,
            .ctxSlotDrawText = 5,
            .textApi = 5,
            .textItemStride = 0x68,
            .textItemColor = 0x40,
            .textItemAlignment = 0x50,
            .textItemMeasure = 0x54,
            .textItemCaret = 0x5C,
            .textItemFlags = 0x60,
            .textItemVariant = 0x38,
            .ciSlotGuiData = 190,      // slot 13 is the LocalPlayer getter
            .ciSlotGrab = 280,
            .ciSlotRelease = 281,
            .ciSlotRefocus = 282,
            .ciVtable = 0x1505DB3E0,   // RVA 0x105DB3E0
            .ciSlotLocalPlayer = 13,
            .ciGuiDataOutParam = true, // slot 189/190 fill a 24-byte NonOwnerPointer
            // Measured 2026-12-19: getGuiData (RVA 0x798EDB0) reads the
            // shared_ptr<GuiData> member at CI+0x678/+0x680; the GuiData ctor
            // (RVA 0x1C2E7D0) stores the final vtables below. With these pinned
            // the CI path resolves GuiData and the heap walk never runs.
            .ciGuiData = 0x678,
            .ciGuiDataControl = 0x680,
            .ciLocalPlayerWeak = 0,
            .ciMinecraftGame = 0,
            .playerClientInstance = 0,
            .guiVtable = 0x150394C70,
            .guiVtableAlt1 = 0x150394C80, // +0x08
            .guiVtableAlt2 = 0x150394D28, // +0x28
            .guiClientMessages = 0,
            // Static analysis 2026-12-13 (findings-serverplayer-ctor-abi.md).
            .serverPlayerVtable = 0x1503A9B40,   // RVA 0x103A9B40 (70: 0x10381900)
            .serverPlayerCtor   = 0x142087780,   // RVA 0x2087780 (70: 0x2062760), 20 integer args
            .inventoryVtable    = 0x150417060,   // RVA 0x10417060 (70: 0x103EEE30), slot7 getItem
            .photoCheck         = 0x1431801B0,   // RVA 0x31801b0 (70: 0x315acf0)
            .photoHas           = 0x1420F0610,   // RVA 0x20f0610 (70: 0x20cb5f0)
            .flatPresetToJson   = 0x148082930,   // RVA 0x8082930
            .jsonReaderCtor     = 0x14000CD60,   // RVA 0xcd60
            .jsonReaderParse    = 0x14000D2D0,   // RVA 0xd2d0
            .jsonReaderDtor     = 0x14000CF60,   // RVA 0xcf60
            .jsonValueMoveAssign = 0x1400019B0,  // RVA 0x19b0
            .jsonValueDtor      = 0x1400010E0,   // RVA 0x10e0
            .setSimTimePause    = 0x141E576F0,   // RVA 0x1e576f0
            .isSimTimePaused    = 0x141E57B70,   // RVA 0x1e57b70
            .minecraftUpdate    = 0x141E54BD0,   // RVA 0x1e54bd0
            .levelSubtick       = 0x142B3F910,   // RVA 0x2b3f910
            .levelTick          = 0x142B3F4C0,   // RVA 0x2b3f4c0
            .serverLevelTick    = 0x1420842A0,   // RVA 0x20842a0
            .serverLevelVtable  = 0x1503A8CD0,   // RVA 0x103a8cd0
            .blockTickQueueProcess = 0x143FFA230, // RVA 0x3ffa230
            .neighborQueueProcess  = 0x1419BA540, // RVA 0x19ba540
            .blockEntityTick       = 0x143DC0A00, // RVA 0x3dc0a00
            .namedTickQueueProcess = 0x143FE0930, // RVA 0x3fe0930
            .circuitTick           = 0x1420EA110, // RVA 0x20ea110
            .commandBlockSystemExecute  = 0x147740190, // RVA 0x7740190
            .fallingBlockSystemExecute  = 0x1451218D0, // RVA 0x51218d0
            .fallingBlockTick           = 0x1451F3600, // RVA 0x51f3600 (70: 0x51ce150)
            .fallingBlockTime           = 0x3f4,
            .commandPositionGetPosition = 0x142766990, // RVA 0x2766990 (TpNoLimit)
            .tpClampKind                = 1,
            .teleportCommandExec        = 0x14A694AB0, // RVA 0xa694ab0 (TpNoLimit gates)
            .tpGateOutOffset            = 0x1667,
            .tpGateFarOffset            = 0x16c1,
            .effectAmplifierLimitImm    = 0x14A718D09, // RVA 0xa718d09 (EffectNoLimit)
            .itemLockKeyExists          = 0x143C9F310, // RVA 0x3c9f310 (ItemLockBypass)
            .itemLockGetByte            = 0x143C9F410, // RVA 0x3c9f410 (ItemLockBypass)
            .actorTickNeededEmplace     = 0x1437BBB90, // RVA 0x37bbb90
            .actorTickNeededStorageVtable = 0x1502AFF50, // RVA 0x102aff50 (inner storage)
            .actorTickNeededStorageErase  = 0x140C9AB70, // RVA 0xc9ab70
            .itemUseOnActorDispatch     = 0x1432F9040, // RVA 0x32f9040
            .circuitEvaluate            = 0x1420E9D80, // RVA 0x20e9d80
            .circuitUpdate              = 0x1420E9BF0, // RVA 0x20e9bf0
            .circuitFlush               = 0x1420EA5A0, // RVA 0x20ea5a0
            .blockSourceSetBlock        = 0x143FE9E80, // RVA 0x3fe9e80 (partner protection)
            .blockSourceGetBlock        = 0x143FE99C0, // RVA 0x3fe99c0
            .actorSave                  = 0x141BF1950, // RVA 0x1bf1950
            .actorLoad                  = 0x141BF8920, // RVA 0x1bf8920
            .actorSaveSig =
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC F8 04 00 00 "
                "48 8D AC 24 80 00 00 00 0F 29 B5 60 04 00 00",
            .actorLoadSig =
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC D8 01 00 00 "
                "48 8D AC 24 80 00 00 00 44 0F 29 85 40 01 00 00",
            .compoundTagClone   = 0x143CA0950,   // RVA 0x3ca0950
            .dataLoadHelperVtable = 0x1503AB8C0, // RVA 0x103ab8c0
            .entitySpawn        = 0x142702810,   // RVA 0x2702810 (70: 0x26dd7f0)
            .agentGate1         = 0x1432DB622,   // RVA 0x32db622 je (education level)
            .agentGate2         = 0x1432DB654,   // RVA 0x32db654 je (code builder)
            .codebuilderRegGate = 0x14271ADED,   // RVA 0x271aded je (education cmd registration)
            .codebuilderAvailMask = 0x1426F64A6, // RVA 0x26f64a6 mask byte (AvailableCommands flags filter)
            .codebuilderOpenScreen = 0x140EE7D70, // RVA 0xee7d70 Code Builder screen opener
            .codebuilderScreenLayout = 0x140E94710, // RVA 0xe94710 screen layout (null-root guard)
            .codebuilderFlagsClearGate = 0x1426D5459, // RVA 0x26d5459 je (registration flags bits1-3 clear)
            .agentReuseGate     = 0x1432DB86F,   // RVA 0x32db86f je (spawn body existing-agent reuse)
            .agentCreateReuseGate = 0x142723C51, // RVA 0x2723c51 je (/agent create existing-agent reuse)
            .webviewGateSingleton = 0x153980CF8, // RVA 0x13980cf8 .data NonOwner object ptr (alive -0x10, ctrl -0x8)
            .webviewGateTrueStub  = 0x1401161D0, // RVA 0x1161d0 return-true stub (same RVA on 70)
            .webviewSystemVtable  = 0x150299AF8, // RVA 0x10299af8 WebviewSystem vtable
            .webviewSystemBaseCtor = 0x141149400, // RVA 0x1149400 base ctor(this, std::string&&)
            .webviewNavigate       = 0x14168FA00, // RVA 0x168fa00 controller navigate(this, &url); root at this+0xbf0
            .webviewHolderInit     = 0x141281CF0, // RVA 0x1281cf0 holder init step (gate vtable+0x38, store inner+0x16b0)
            .companionServiceFactory = 0x14267F080, // RVA 0x267f080 companion service factory(owner, out shared_ptr)
            .companionPayloadHandler = 0x142682D90, // RVA 0x2682d90 payload handler(service, &json string)
            .companionSetResponseCallback = 0x1426860E0, // RVA 0x26860e0 set command response callback
            .companionResponseCallbackVtable = 0x15029A080, // RVA 0x1029a080 response functor vtable (setup 0x9409ea)
            .textPacketFactory     = 0x1460A35B0, // RVA 0x60a35b0 TextPacket factory (sendChat tail)
            .textPacketDtor        = 0x141636EB0, // RVA 0x1636eb0 packet dtor helper (packet + 0x30)
            .textPacketBaseVtable  = 0x150372B90, // RVA 0x10372b90 base vtable stored before dtor
            .gameSizedDelete       = 0x1500E0EC0, // RVA 0x100e0ec0 sized operator delete
            .slashCommandHandler   = 0x14772D4E0, // RVA 0x772d4e0 typed slash-line handler
            .commandExecute        = 0x142714C80, // RVA 0x2714c80 execute wrapper (holder,&out,&origin,&line,0x39,0)
            .commandOriginVtableBase  = 0x1503CC960, // RVA 0x103cc960 origin vtable before uuid init
            .commandOriginVtableFinal = 0x1503CCBA0, // RVA 0x103ccba0 origin vtable after uuid init
            .commandOriginUuidInit    = 0x141DEECF0, // RVA 0x1deecf0 uuid init (origin+8, 0)
            .commandOriginPlayerFn    = 0x141BD77F0, // RVA 0x1bd77f0 *(fn(player)) -> origin+0x18
            .gameAllocatorGlobal      = 0x15390BBF8, // RVA 0x1390bbf8 allocator object ptr (vcall +8 alloc)
            // Menu mouse sinks (findings-menu-input-path.md): GameInput
            // polling + WndProc handler both feed these two.
            .uiMouseButton      = 0x140B4CBE0,   // RVA 0xb4cbe0
            .inputFeed          = 0x140F4A630,   // RVA 0xf4a630
            .inputDeviceA       = 0x1539D4070,   // RVA 0x139d4070 (menu device)
            .inputFeedHasData   = true,
        };


        // ---------------------------------------------------- 1.27.0.22 (Preview)
        //
        // Re-measured against the Preview build (Minecraft.Windows.exe
        // 1.27.0.22, 389,341,040 bytes, ImageBase 0x140000000):
        //   * the Tag vtables were read out of Tag::create's jump table
        //     (RVA 0x4AA8AA0), so these are the LIVE copy the game stores;
        //   * tagCreate / putTag / listAdd / compoundCopy, the ItemStack
        //     functions and GuiData::_addMessage / GuiMessage copy+dtor were
        //     matched by instruction-level comparison with 1.26.70.03 and then
        //     checked against their callers;
        //   * GuiData's message vector moved +0x178 -> +0x170 (the end/capacity
        //     pair is +0x178/+0x180; sizeof(GuiMessage) is still 0x118);
        //   * ItemRegistry is still at registry+0x98 (head) / +0xA0 (size);
        //     the TLS context offset moved to +0x18C0 and the default
        //     SharedPtr to RVA 0x16581540 (integrated analysis);
        //   * the chat text box vtable is still not pinned (0), so the text-box
        //     hook stays off; chat SEND is pinned at 0x1610040.
        constexpr Profile k_1_27_0_22{
            .id = "1.27.0.22",

            .compoundTagVtable  = 0x152696D40,
            .listTagVtable      = 0x1525819C0,
            .stringTagVtable    = 0x152647B90,
            .intTagVtable       = 0x152647B30,
            .byteTagVtable      = 0x152647A70,
            .shortTagVtable     = 0x152697060,
            .floatTagVtable     = 0x152647AD0,
            .doubleTagVtable    = 0x152696DA0,
            .byteArrayTagVtable = 0x152696CE0,
            .intArrayTagVtable  = 0x152696E60,
            .longTagVtable      = 0x152696E00,

            .tagSlotGetId    = 5,
            .tagSlotGetIdAlt = 25,
            .tagSlotWrite    = 2,

            .tagCreate       = 0x144AA8AA0,
            .putTag          = 0x144A99F70,
            .listAdd         = 0x144AA9CF0,
            .compoundCopy    = 0x144A9C7A0,
            .allocatorGlobal = 0x156472A80,

            .itemStackVtable = 0x15266CAE0,
            .itemCtor        = 0x1441534D0,
            .itemSetUserData = 0x144128000,
            .itemCopy        = 0x144153B30,
            .itemSave        = 0x144161650,
            .itemFromTag     = 0x144161B10,
            .itemIdentifier  = 0x14413A5F0,

            .localPlayerVtables = {0x15257E270, 0x15257EB40, 0x1526A4450,
                                   0x1527ACC70, 0x1527AD450, 0},
            .slotGetSelectedItem = 77,

            .itemWeak         = 0x08,
            .itemUserData     = 0x10,
            .itemBlock        = 0x18,
            .itemAux          = 0x20,
            .itemCount        = 0x22,
            .itemWasPickedUp  = 0x25,
            .itemStackSize    = 0x80,

            .playerInventoryProxy = 0x5F8,
            .proxyHasInventory    = 0xB0,
            .proxyInventory       = 0xB8,
            .proxySelectedSlot    = 0x10,

            .compoundMapHeader = 0x08,
            .mapHeaderRoot     = 0x08,
            .nodeLeft          = 0x00,
            .nodeParent        = 0x08,
            .nodeRight         = 0x10,
            .nodeColor         = 0x19,
            .nodeKey           = 0x20,
            .nodeValue         = 0x40,
            .nodeStride        = 0x60,

            .listElemType = 0x20,
            .listFirst    = 0x08,
            .listEnd      = 0x10,

            .tagPayload = 0x08,

            .addMessage  = 0x141C4AB50,
            .msgCopyCtor = 0x141C69630,
            .msgDtor     = 0x141C4B340,

            .guiScreenSize  = 0x40,
            .guiScaledSize  = 0x50,
            .guiScale       = 0x5C,
            .guiMultiplier  = 0x60,
            .guiMessages    = 0x170,

            .msgSize   = 0x118,
            .msgText   = 0x08,
            .msgTts    = 0x50,
            .msgAuthor = 0x70,
            .msgFull   = 0x90,
            .msgXuid   = 0xD8,
            .msgOpt1    = 0x28,
            .msgOpt1Has = 0x48,
            .msgOpt2    = 0xB0,
            .msgOpt2Has = 0xD0,

            .chatBoxVtable = 0,              // not pinned for Preview yet
            .chatSend      = 0x141610040,
            .boxString     = 0x18,

            .strItemStack      = 0,
            .strClientInstance = 0,
            .strCompoundTag    = 0,

            // Preview 1.27.0.22:
            //   TLS slot dword        RVA 0x1649BE30 (decoded from render)
            //   context +0x18C0       ItemRegistry* (SharedPtr pair)
            //   .data default SharedPtr RVA 0x16581540
            //   map at registry+0x98 (head), +0xA0 (size)
            //   node: _Next +0x00, name std::string +0x18, Item* (shared) +0x48
            .tlsRegistrySlot    = 0x15649BE30,
            .tlsContextRegistry = 0x18C0,
            .defaultRegistry    = 0x156581540,
            .itemMapHead        = 0x98,
            .itemMapSize        = 0xA0,
            .itemNodeNext       = 0x00,
            .itemNodeName       = 0x18,
            .itemNodeItem       = 0x48,

            .ctxSlotGetLineLength = 1,
            .ctxSlotDrawDebugText = 4,
            .ctxSlotFillRectangle = 16,
            .ctxSlotDrawText = 5,
            .textApi = 5,
            .textItemStride = 0x68,
            .textItemColor = 0x40,
            .textItemAlignment = 0x50,
            .textItemMeasure = 0x54,
            .textItemCaret = 0x5C,
            .textItemFlags = 0x60,
            .textItemVariant = 0x38,
            .ciSlotGuiData = 190,      // slot 13 is the LocalPlayer getter
            .ciSlotGrab = 280,
            .ciSlotRelease = 281,
            .ciSlotRefocus = 282,
            .ciVtable = 0x152772130,   // RVA 0x12772130
            .ciSlotLocalPlayer = 13,
            // Follow-up analysis 2026-12-19: slot 189/190 fill a 24-byte
            // NonOwnerPointer (out-param, GuiData* at out+0x10) from the
            // CI+0x678 member, exactly as on 71; the GuiData ctor stores
            // the vtable trio below. ciLocalPlayerWeak / ciMinecraftGame /
            // playerClientInstance / guiClientMessages stay 0 (unmeasured),
            // so those paths keep falling back explicitly.
            .ciGuiDataOutParam = true,
            .ciGuiData = 0x678,
            .ciGuiDataControl = 0x680,
            .ciLocalPlayerWeak = 0,
            .ciMinecraftGame = 0,
            .playerClientInstance = 0,
            .guiVtable = 0x152579810,     // RVA 0x12579810
            .guiVtableAlt1 = 0x152579820, // +0x08
            .guiVtableAlt2 = 0x1525798C8, // +0x28
            .guiClientMessages = 0,
            // Not pinned on this build: no authoritative write.
            // Static analysis 2026-12-13 (Preview 1.27.0.22): ServerPlayer vt
            // RVA 0x127acc70, ctor RVA 0x8096540 (20 args), Inventory vt
            // RVA 0x125ea3d0 (slot7 getItem).
            .serverPlayerVtable = 0x1527ACC70,
            .serverPlayerCtor   = 0x148096540,
            .inventoryVtable    = 0x1525EA3D0,
            // Follow-up analysis 2026-12-19 (signature + caller graph):
            // photoCheck/photoHas keep the 71 state machine; the spawn
            // entry wrapper no longer exists, so entitySpawn is the core
            // itself (same 5-arg ABI, no post-spawn notification).
            .photoCheck         = 0x141D17A90,   // RVA 0x1d17a90
            .photoHas           = 0x141B1C9E0,   // RVA 0x1b1c9e0

            // TickFreeze (2026-12-21, structural anchors: string
            // xrefs, caller graph, descriptor vtables, chunk-tick
            // queue call pattern; findings-tick-freeze-preview-
            // education.md). All 14 hooks identified. The emplace
            // helper takes the registry (storage resolved inside
            // by hash 0x2744aa41 via RVA 0x3a920c0); inner storage
            // vtable RVA 0x126534a0 slot +0x10 erase RVA 0x1b33790.
            // Attack dispatch bytes are identical to 71.
            .minecraftUpdate    = 0x14214EF20,   // RVA 0x214ef20
            .levelSubtick       = 0x141C9AA10,   // RVA 0x1c9aa10
            .levelTick          = 0x141CA14B0,   // RVA 0x1ca14b0
            .serverLevelTick    = 0x148093050,   // RVA 0x8093050
            .serverLevelVtable  = 0x1527ABDF8,   // RVA 0x127abdf8
            .blockTickQueueProcess = 0x144A89840, // RVA 0x4a89840
            .neighborQueueProcess  = 0x141CC3F60, // RVA 0x1cc3f60
            .blockEntityTick       = 0x143A58C60, // RVA 0x3a58c60
            .namedTickQueueProcess = 0x144A6D690, // RVA 0x4a6d690
            .circuitTick           = 0x141B16250, // RVA 0x1b16250
            .commandBlockSystemExecute  = 0x14760FAA0, // RVA 0x760faa0 (desc slot +0x28)
            .fallingBlockSystemExecute  = 0x145A109A0, // RVA 0x5a109a0 (desc slot +0x28)
            .commandPositionGetPosition = 0x1480BA0C0, // RVA 0x80ba0c0 (TpNoLimit)
            .tpClampKind                = 1,
            .teleportCommandExec        = 0x14C7F60E0, // RVA 0xc7f60e0 (TpNoLimit gates)
            .tpGateOutOffset            = 0x1657,
            .tpGateFarOffset            = 0x16ac,
            .effectAmplifierLimitImm    = 0x14A6117A9, // RVA 0xa6117a9 (EffectNoLimit)
            .itemLockKeyExists          = 0x144A9B280, // RVA 0x4a9b280 (ItemLockBypass)
            .itemLockGetByte            = 0x144A9B380, // RVA 0x4a9b380 (ItemLockBypass)
            .actorTickNeededEmplace     = 0x143A91F60, // RVA 0x3a91f60 (registry arg)
            .actorTickNeededStorageVtable = 0x1526534A0, // RVA 0x126534a0
            .actorTickNeededStorageErase  = 0x141B33790, // RVA 0x1b33790
            .itemUseOnActorDispatch     = 0x14951C320, // RVA 0x951c320
            .circuitEvaluate            = 0x141B15FF0, // RVA 0x1b15ff0
            .circuitUpdate              = 0x141B15F30, // RVA 0x1b15f30
            .circuitFlush               = 0x141B16AE0, // RVA 0x1b16ae0
            .blockSourceSetBlock        = 0x144A778B0, // RVA 0x4a778b0 (partner protection)
            .blockSourceGetBlock        = 0x144A77230, // RVA 0x4a77230
            .tickFreeze = {
                .emplaceArgIsRegistry = true,
                .actorTickStorageGetter = 0x143A920C0, // RVA 0x3a920c0
                .sigMinecraftUpdate =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 08 02 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 BD 70 01 00 00",
                .sigLevelSubtick =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC C8 02 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 B5 30 02 00 00",
                .sigBlockTickQueue =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC D8 00 00 00 "
                    "48 8D AC 24 80 00 00 00 48 C7 45 50 FE FF FF FF 4C 89 C3",
                .sigNeighborQueue =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 83 EC 78 "
                    "48 8D 6C 24 70 48 C7 45 00 FE FF FF FF 48 89 D7 48 89 CB",
                .sigBlockEntityTick =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC E8 00 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 75 50 48 C7 45 48 FE FF FF FF",
                .sigNamedTickQueue =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC B8 01 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 B5 20 01 00 00",
                .sigCircuitTick =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 98 01 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 B5 00 01 00 00",
                .sigCommandBlock =
                    "55 56 57 53 48 83 EC 68 48 8D 6C 24 60 "
                    "48 C7 45 00 FE FF FF FF 48 89 D7 48 89 CE 80 79 60 00 75 0B",
                .sigFallingBlock =
                    "55 56 57 48 81 EC 90 00 00 00 48 8D AC 24 80 00 00 00 "
                    "48 C7 45 08 FE FF FF FF 48 89 D7 48 89 CE 80 79 60 00 75 0B",
                .sigActorTickEmplace =
                    "41 56 56 57 53 48 83 EC 48 4C 89 C6 48 89 D3 49 89 CE "
                    "BA 41 AA 44 27",
                .sigCircuitEvaluate =
                    "55 56 57 48 83 EC 40 48 8D 6C 24 40 "
                    "48 C7 45 F8 FE FF FF FF 48 89 D6 48 89 CF 0F 57 C0",
                .sigCircuitUpdate =
                    "55 56 48 83 EC 48 48 8D 6C 24 40 "
                    "48 C7 45 00 FE FF FF FF 48 89 CE E8 A5 00 00 00",
                .sigCircuitFlush =
                    "55 56 48 83 EC 48 48 8D 6C 24 40 "
                    "48 C7 45 00 FE FF FF FF 48 89 CE 31 D2 E8 F3 F4 FF FF",
                .sigBlockSourceGetBlock =
                    "56 57 48 83 EC 58 48 89 D6 48 89 CF "
                    "48 8B 05 ?? ?? ?? ?? 48 31 E0 48 89 44 24 50 "
                    "31 D2 E8 ?? ?? ?? ?? 8B 46 04",
            },
            .actorSave                  = 0x141DFFC40, // RVA 0x1dffc40
            .actorLoad                  = 0x141E05400, // RVA 0x1e05400
            .actorSaveSig =
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 05 00 00 "
                "48 8D AC 24 80 00 00 00 0F 29 B5 C0 04 00 00",
            .actorLoadSig =
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 38 02 00 00 "
                "48 8D AC 24 80 00 00 00 44 0F 29 85 A0 01 00 00",
            .entitySpawn        = 0x143249220,   // RVA 0x3249220 (core)
            // CodeBuilder (2026-12-20, structural anchors: string/call
            // xrefs, .pdata boundaries, vtable offsets; byte-exact for
            // availMask/payload/setCallback/textPacketDtor):
            .agentGate1         = 0x147D5AC58,   // RVA 0x7d5ac58 je (education level)
            .agentGate2         = 0x147D5ACD9,   // RVA 0x7d5acd9 je (code builder)
            .codebuilderRegGate = 0x14B3717DB,   // RVA 0xb3717db je (education cmd registration)
            .codebuilderAvailMask = 0x14323DFA6, // RVA 0x323dfa6 mask byte
            .codebuilderOpenScreen = 0x141588E40, // RVA 0x1588e40 screen opener
            .codebuilderPlayerObjOffset = 0xDB8,
            .codebuilderGameInnerOffset = 0x158,
            .codebuilderScreenLayout = 0x141FD1FE0, // RVA 0x1fd1fe0 screen layout
            .codebuilderFlagsClearGate = 0x14321AC13, // RVA 0x321ac13 je
            .agentReuseGate     = 0x147D5AE07,   // RVA 0x7d5ae07 je
            .agentCreateReuseGate = 0x14B386309, // RVA 0xb386309 je
            .webviewGateSingleton = 0x1564E38D8, // RVA 0x164e38d8 .data
            .webviewGateTrueStub  = 0x14012C760, // RVA 0x12c760 return-true stub
            .webviewSystemVtable  = 0x15248D778, // RVA 0x1248d778
            .webviewSystemBaseCtor = 0x140FD1540, // RVA 0xfd1540
            .webviewNavigate       = 0x141692E00, // RVA 0x1692e00
            .webviewHolderInit     = 0x1411BB900, // RVA 0x11bb900
            .companionServiceFactory = 0x143845A60, // RVA 0x3845a60
            .companionPayloadHandler = 0x142131E20, // RVA 0x2131e20
            .companionSetResponseCallback = 0x142134F50, // RVA 0x2134f50
            .companionResponseCallbackVtable = 0x15248DEC0, // RVA 0x1248dec0
            .textPacketFactory     = 0x144D33230, // RVA 0x4d33230
            .textPacketDtor        = 0x1431C5EC0, // RVA 0x31c5ec0
            .textPacketBaseVtable  = 0x152623E10, // RVA 0x12623e10
            .gameSizedDelete       = 0x1522CE090, // RVA 0x122ce090
            .slashCommandHandler   = 0x140EF6E40, // RVA 0xef6e40
            .commandExecute        = 0x14325BB90, // RVA 0x325bb90
            .commandOriginVtableBase  = 0x152626220, // RVA 0x12626220
            .commandOriginVtableFinal = 0x1526243B0, // RVA 0x126243b0
            .commandOriginUuidInit    = 0x14291A820, // RVA 0x291a820
            .commandOriginPlayerFn    = 0x141DE61B0, // RVA 0x1de61b0
            .gameAllocatorGlobal      = 0x156472A80, // RVA 0x16472a80
            .uiMouseButton = 0, .inputFeed = 0, .inputDeviceA = 0,
            .inputFeedA         = 0x140CAEC10,   // RVA 0xcaec10 deviceA-specialised feed
            // Entity offsets: 71 defaults except the factory member
            // (Level+0x5d0), the alias target (node+0xe8 identifier
            // instead of the +0x170 string) and the core prologue.
            .entity = {
                .levelFactory = 0x5D0,
                .aliasTarget = 0xE8,
                .aliasTargetKind = AliasTargetKind::Identifier,
                .spawnPrologue = {0x55, 0x41, 0x57, 0x41, 0x56, 0x41, 0x55,
                                  0x41, 0x54, 0x56, 0x57, 0x53, 0x48, 0x81},
            },
        };

        // ---------------------------------------------------- 1.26.34.00 (Education)
        //
        // Measured against Minecraft.Windows.exe 1.26.34.0 (package
        // 1.26.3400.0, 273,927,168 bytes). Education is an older branch, not a
        // near relative of 1.26.70.03:
        //   * Tag vtables were read out of Tag::create's jump table
        //     (RVA 0xB938B0);
        //   * ctx vtable slots moved (fillRectangle 16 -> 15, flushText 7 -> 6),
        //     TextItem is 0x60 bytes with the colour at +0x38 and no variant byte;
        //   * the item registry node stores Item* at +0x40 (not +0x48) and
        //     _Next at +0x08; the +0x98 map itself is unchanged;
        //   * TLS is a different chain: slot 0xF5ABF90, context+0x2800, default
        //     SharedPtr 0xF63A860; render has no TLS prologue, so the UIScene
        //     fallback is required;
        //   * the CI / GuiData / LocalPlayer slots were pinned statically on
        //     2026-12-12 (RVA 0xCC6C210 CI vtable, 423 slots). The GuiData
        //     vector is +0x150 with stride 0x110; +0x168 is the second, usually
        //     empty client-message vector.
        constexpr Profile k_1_26_34_00{
            .id = "1.26.34.00",

            .compoundTagVtable  = 0x14CA1DFB0,
            .listTagVtable      = 0x14CA00990,
            .stringTagVtable    = 0x14C9FF710,
            .intTagVtable       = 0x14C9FF6B0,
            .byteTagVtable      = 0x14C9FF5F0,
            .shortTagVtable     = 0x14CA1E2C0,
            .floatTagVtable     = 0x14C9FF650,
            .doubleTagVtable    = 0x14CA1E010,
            .byteArrayTagVtable = 0x14CA1DF50,
            .intArrayTagVtable  = 0x14CA1E0D0,
            .longTagVtable      = 0x14CA1E070,

            .tagSlotGetId    = 5,
            .tagSlotGetIdAlt = 25,
            .tagSlotWrite    = 2,

            .tagCreate       = 0x140B938B0,
            .putTag          = 0x140B8C040,
            .listAdd         = 0x140B94C40,
            .compoundCopy    = 0x140B8E900,
            .allocatorGlobal = 0x14F134EC0,

            .itemStackVtable = 0x14CA19F40,
            .itemCtor        = 0x140B58AD0,
            .itemSetUserData = 0x140B5DA90,
            .itemCopy        = 0x140B5B730,
            .itemSave        = 0x140B64FD0,
            .itemFromTag     = 0x140B654C0,
            .itemIdentifier  = 0x140EBF140,

            .localPlayerVtables = {0x14CA327C0, 0x14CA746E0, 0x14CA74EE0,
                                   0x14CBBC000, 0x14CBC3C60, 0},
            .slotGetSelectedItem = 77,

            .itemWeak         = 0x08,
            .itemUserData     = 0x10,
            .itemBlock        = 0x18,
            .itemAux          = 0x20,
            .itemCount        = 0x22,
            .itemWasPickedUp  = 0x25,
            .itemStackSize    = 0x80,

            .playerInventoryProxy = 0x5B8,
            .proxyHasInventory    = 0xB0,
            .proxyInventory       = 0xB8,
            .proxySelectedSlot    = 0x10,

            .compoundMapHeader = 0x08,
            .mapHeaderRoot     = 0x08,
            .nodeLeft          = 0x00,
            .nodeParent        = 0x08,
            .nodeRight         = 0x10,
            .nodeColor         = 0x19,
            .nodeKey           = 0x20,
            .nodeValue         = 0x40,
            .nodeStride        = 0x60,

            .listElemType = 0x20,
            .listFirst    = 0x08,
            .listEnd      = 0x10,

            .tagPayload = 0x08,

            .addMessage  = 0x141BD3980,   // GuiData::_addMessage (len 10877)
            .msgCopyCtor = 0x141BD9350,
            .msgDtor     = 0x141BD1FA0,

            .guiScreenSize  = 0x40,
            .guiScaledSize  = 0x50,
            .guiScale       = 0x5C,
            .guiMultiplier  = 0x60,
            .guiMessages    = 0x150,      // +0x168 is the second vector

            .msgSize   = 0x110,
            .msgText   = 0x08,
            .msgTts    = 0x50,
            .msgAuthor = 0x70,
            .msgFull   = 0x90,
            .msgXuid   = 0xD8,
            .msgOpt1    = 0x28,
            .msgOpt1Has = 0x48,
            .msgOpt2    = 0xB0,
            .msgOpt2Has = 0xD0,

            .chatBoxVtable = 0,              // not pinned for Education
            .chatSend      = 0x142CF41C0,
            .boxString     = 0x18,

            .strItemStack      = 0,
            .strClientInstance = 0,
            .strCompoundTag    = 0,

            .tlsRegistrySlot    = 0x14F5ABF90,
            .tlsContextRegistry = 0x2800,
            .defaultRegistry    = 0x14F63A860,
            .itemMapHead        = 0x98,
            .itemMapSize        = 0xA0,
            .itemNodeNext       = 0x08,
            .itemNodeName       = 0x18,
            .itemNodeItem       = 0x40,

            .ctxSlotGetLineLength = 1,
            .ctxSlotDrawDebugText = 4,
            .ctxSlotFillRectangle = 15,
            .ctxSlotDrawText = 5,      // slot5 takes std::string*; NOT retail's string_view drawText
            .textApi = 4,              // slot4 (drawDebugText) is the only safe path on Education
            .textItemStride = 0x60,
            .textItemColor = 0x38,
            .textItemAlignment = 0x48,
            .textItemMeasure = 0x4C,
            .textItemCaret = 0x54,
            .textItemFlags = 0x58,
            .textItemVariant = 0,      // no variant byte in the older TextItem
            .ciSlotGuiData = 219,      // +0x6D8: NonOwnerPointer<GuiData> out
            .ciSlotGrab = 311,         // +0x9B8
            .ciSlotRelease = 312,      // +0x9C0
            .ciSlotRefocus = 313,      // +0x9C8
            .ciVtable = 0x14CC6C210,   // RVA 0xCC6C210, 423 slots
            .ciSlotLocalPlayer = 31,   // +0xF8
            .ciGuiDataOutParam = true, // getter fills 24 bytes, not a return value
            .ciGuiData = 0x648,        // shared_ptr<GuiData> raw pointer
            .ciGuiDataControl = 0x650,
            .ciLocalPlayerWeak = 0x240,
            .ciMinecraftGame = 0x1A0,
            .playerClientInstance = 0xD70,
            .guiVtable = 0x14CA77888,
            .guiVtableAlt1 = 0x14CA778A0,
            .guiVtableAlt2 = 0x14CA77940,
            .guiClientMessages = 0x168,
            // Not pinned on this build: no authoritative write.
            // Static analysis 2026-12-13 (Education 1.26.34.0): ServerPlayer vt
            // RVA 0xcbbc000, ctor RVA 0x600ea30 (20 args), Inventory vt
            // RVA 0xc9e2f20 (slot7 getItem).
            .serverPlayerVtable = 0x14CBBC000,
            .serverPlayerCtor   = 0x14600EA30,
            .inventoryVtable    = 0x14C9E2F20,
            // Follow-up analysis 2026-12-19: photoCheck signature-matched,
            // photoHas pinned through its sole caller inside photoCheck
            // (its own signature is not unique on this build), entitySpawn
            // signature-matched + /summon caller. Same semantics/ABI as 71.
            .photoCheck         = 0x141909D10,   // RVA 0x1909d10
            .photoHas           = 0x142AB1490,   // RVA 0x2ab1490

            // TickFreeze (2026-12-21, same anchors as Preview;
            // findings-tick-freeze-preview-education.md). PARTIAL:
            // neighbor queue, named tick queue and CommandBlock
            // system execute were not identified on this older
            // branch (no system-name strings, no queue processors
            // in chunk tick; possibly inlined/different), so they
            // stay 0 and the module gates the other 11 hooks and
            // logs the gap. CI->Minecraft is +0x1a8 (not the
            // ciMinecraftGame +0x1a0 field), Minecraft timers are
            // +0xd0/+0xd8 with mSteppingTick at Timer+0x3c,
            // ServerLevel vtable slots are +0x3a8/+0xca8, the
            // attack capture is shifted +8 and Player GameMode
            // is +0xaa0 / click pos transaction+0xe4. Inner
            // storage vtable RVA 0xca11340 slot +0x10 erase
            // RVA 0x94f100.
            .minecraftUpdate    = 0x1410484A0,   // RVA 0x10484a0
            .levelSubtick       = 0x140A8F7C0,   // RVA 0xa8f7c0
            .levelTick          = 0x140A8F450,   // RVA 0xa8f450
            .serverLevelTick    = 0x14600CDD0,   // RVA 0x600cdd0
            .serverLevelVtable  = 0x14CBBB1F0,   // RVA 0xcbbb1f0
            .blockTickQueueProcess = 0x141B02540, // RVA 0x1b02540
            .blockEntityTick       = 0x143E90DD0, // RVA 0x3e90dd0
            .circuitTick           = 0x140BEC9F0, // RVA 0xbec9f0
            .fallingBlockSystemExecute  = 0x1453C0080, // RVA 0x53c0080 (desc slot +0x28)
            .commandPositionGetPosition = 0x1460662C0, // RVA 0x60662c0 (TpNoLimit, scalar clamp)
            .tpClampKind                = 2,
            .teleportCommandExec        = 0x14753B0C0, // RVA 0x753b0c0 (TpNoLimit gates)
            .tpGateOutOffset            = 0x1493,
            .tpGateFarOffset            = 0x14ea,
            .effectAmplifierLimitImm    = 0x14757E50D, // RVA 0x757e50d (EffectNoLimit)
            .itemLockKeyExists          = 0x140B8D3D0, // RVA 0xb8d3d0 (ItemLockBypass)
            .itemLockGetByte            = 0x140B8D4D0, // RVA 0xb8d4d0 (ItemLockBypass)
            .actorTickNeededEmplace     = 0x140971110, // RVA 0x971110 (storage arg)
            .actorTickNeededStorageVtable = 0x14CA11340, // RVA 0xca11340
            .actorTickNeededStorageErase  = 0x14094F100, // RVA 0x94f100
            .itemUseOnActorDispatch     = 0x14102D470, // RVA 0x102d470
            .circuitEvaluate            = 0x140BEC650, // RVA 0xbec650
            .circuitUpdate              = 0x140BEC4C0, // RVA 0xbec4c0
            .circuitFlush               = 0x140BECE80, // RVA 0xbece80
            .blockSourceSetBlock        = 0x140759770, // RVA 0x759770 (partner protection)
            .blockSourceGetBlock        = 0x140759240, // RVA 0x759240
            .tickFreeze = {
                .ciMinecraft = 0x1a8,
                .mcSimTimer = 0xd0,
                .mcRealTimer = 0xd8,
                .timerStepping = 0x3c,
                .playerGameMode = 0xaa0,
                .captureTransaction = 0x08,
                .capturePlayer = 0x10,
                .captureTarget = 0x20,
                .transactionClick = 0xe4,
                .levelTickSlot = 0x3a8,
                .serverLevelTickSlot = 0xca8,
                .sigMinecraftUpdate =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 38 01 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 BD A0 00 00 00",
                .sigLevelSubtick =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC C8 02 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 B5 30 02 00 00",
                .sigBlockTickQueue =
                    "41 57 41 56 41 55 41 54 41 56 57 55 53 48 81 EC B8 00 00 00 "
                    "4C 89 C3 48 89 D7 49 89 CD",
                .sigBlockEntityTick =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC B8 00 00 00 "
                    "48 8D AC 24 80 00 00 00 0F 29 75 20 48 C7 45 18 FE FF FF FF",
                .sigCircuitTick =
                    "55 41 57 41 56 56 57 53 48 81 EC 88 00 00 00 "
                    "48 8D AC 24 80 00 00 00 48 C7 45 00 FE FF FF FF 4C 8B 71 68",
                .sigFallingBlock =
                    "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 28 01 00 00 "
                    "48 8D AC 24 80 00 00 00 48 C7 85 A0 00 00 00 FE FF FF FF",
                .sigActorTickEmplace =
                    "55 56 57 48 81 EC 80 00 00 00 48 8D AC 24 80 00 00 00 "
                    "48 C7 45 F8 FE FF FF FF 4C 89 C6 48 89 CF 8B 02 89 45 F4",
                .sigAttackDispatch =
                    "4C 8B 41 08 41 8B 40 70 83 F8 02 74 61 83 F8 01 74 2B "
                    "85 C0 75 4E 48 8B 41 10 48 8B 51 20 48 8B 88 A0 0A 00 00 "
                    "49 81 C0 E4 00 00 00",
                .sigCircuitEvaluate =
                    "55 56 57 53 48 83 EC 48 48 8D 6C 24 40 "
                    "48 C7 45 00 FE FF FF FF 48 89 CF 0F 57 C0 0F 29 45 E0",
                .sigCircuitUpdate =
                    "55 56 57 48 83 EC 40 48 8D 6C 24 40 "
                    "48 C7 45 F8 FE FF FF FF 48 89 CE E8 74 01 00 00",
                .sigCircuitFlush =
                    "55 56 57 48 83 EC 40 48 8D 6C 24 40 "
                    "48 C7 45 F8 FE FF FF FF 48 89 CE 31 D2 E8 B2 F7 FF FF",
            },
            .actorSave                  = 0x140472EB0, // RVA 0x472eb0
            .actorLoad                  = 0x14047A330, // RVA 0x47a330
            .actorSaveSig =
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 38 07 00 00 "
                "48 8D AC 24 80 00 00 00 0F 29 B5 A0 06 00 00",
            .actorLoadSig =
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC D8 01 00 00 "
                "48 8D AC 24 80 00 00 00 44 0F 29 85 40 01 00 00",
            .entitySpawn        = 0x1416B3210,   // RVA 0x16b3210 (core 0x16b3300)
            .inputFeed          = 0x14172A360,   // RVA 0x172a360
            .inputDeviceA       = 0x14F640CA8,   // RVA 0xf640ca8
            .inputFeedHasData   = false,         // no data argument on Education
            // Entity offsets: this older branch shifts most of them. The
            // Level->factory member offset is unpinned, so levelFactory=0
            // selects the Level vtable+0x8f8 getter the spawn core calls;
            // factoryMapSize (+0x58) is layout inference and is only a
            // cross-check. The entry-wrapper prologue matches 71 (default).
            .entity = {
                .levelFactory = 0,
                .levelFactoryGetterSlot = 0x8F8,
                .factoryMapHead = 0x50,
                .factoryMapSize = 0x58,
                .nodeSpawnFn = 0x198,
                .nodeNumericId = 0x1A8,
                .nodeAliasFlag = 0x1B0,
                .aliasTarget = 0x168,
                .aliasTargetKind = AliasTargetKind::PlainString,
                .actorLevel = 0x1D8,
                .actorDimension = 0x1C8,
                .dimensionLockSlot = 0x60,
                .dimensionGetLevelSlot = 0x158,
                .dimensionBlockSourceSlot = 0x60,
                .legacyHashedString = 0xE0,
                .actorPosition = 0x218,
            },
        };

        const Profile* g_profile = &k_1_26_70_03;
        std::string   g_moduleVersion;

        std::string readModuleVersion() {
            const auto& m = mem::mainModule();
            if (!m.valid()) return {};

            wchar_t path[MAX_PATH]{};
            const DWORD n = GetModuleFileNameW(
                reinterpret_cast<HMODULE>(m.base), path, MAX_PATH);
            if (n == 0 || n >= MAX_PATH) return {};

            DWORD handle = 0;
            const DWORD size = GetFileVersionInfoSizeW(path, &handle);
            if (size == 0) return {};

            std::string out;
            std::vector<std::uint8_t> buf(size);
            if (!GetFileVersionInfoW(path, 0, size, buf.data())) return out;

            VS_FIXEDFILEINFO* ffi = nullptr;
            UINT len = 0;
            if (VerQueryValueW(buf.data(), L"\\", reinterpret_cast<void**>(&ffi), &len) &&
                ffi && len >= sizeof(VS_FIXEDFILEINFO)) {
                out = std::format("{}.{}.{}.{}",
                                  HIWORD(ffi->dwFileVersionMS),
                                  LOWORD(ffi->dwFileVersionMS),
                                  HIWORD(ffi->dwFileVersionLS),
                                  LOWORD(ffi->dwFileVersionLS));
            }
            return out;
        }

        bool versionMatches(const std::string& version, std::string_view id) {
            // "1.26.70.3" vs "1.26.70.03": compare the numeric components through
            // the ONE parser (edu::logic::parseVersion, also used by the Education
            // gate). The launcher's patch field is compared by isEducationVersion
            // when it matters; the profile choice only needs major.minor.build.
            const auto a = edu::logic::parseVersion(version);
            const auto b = edu::logic::parseVersion(id);
            return a.count >= 3 && b.count >= 3 && a.parts[0] == b.parts[0] &&
                   a.parts[1] == b.parts[1] && a.parts[2] == b.parts[2];
        }

    } // namespace

    const Profile& profile() { return *g_profile; }

    bool isEducationVersion() {
        return !g_moduleVersion.empty() &&
               edu::logic::isEducationVersion(g_moduleVersion);
    }

    const Profile& uiProfile() {
        // The UI profile is the Education table whenever the executable itself
        // is 1.26.34.0, independent of whether the NBT table validated. Other
        // builds keep the exact previous behaviour.
        if (isEducationVersion()) return k_1_26_34_00;
        return profile();
    }

    std::string_view moduleVersion() { return g_moduleVersion; }

    bool validateProfile(const Profile& p, std::string* why) {
        const auto& m = mem::mainModule();
        if (!m.valid()) {
            if (why) *why = "main module not found";
            return false;
        }

        struct Entry { const char* name; std::uintptr_t fileVa; int expected; };
        const Entry tagVtables[] = {
            {"CompoundTag",  p.compoundTagVtable,  10},
            {"ListTag",      p.listTagVtable,       9},
            {"StringTag",    p.stringTagVtable,     8},
            {"IntTag",       p.intTagVtable,        3},
            {"ShortTag",     p.shortTagVtable,      2},
            {"FloatTag",     p.floatTagVtable,      5},
            {"DoubleTag",    p.doubleTagVtable,     6},
            {"ByteArrayTag", p.byteArrayTagVtable,  7},
            {"IntArrayTag",  p.intArrayTagVtable,  11},
            {"LongTag",      p.longTagVtable,       4},
            {"ByteTag",      p.byteTagVtable,       1},
        };

        for (const auto& e : tagVtables) {
            if (!e.fileVa) continue;
            void* runtime = va(e.fileVa);
            const auto* rp = static_cast<const std::uint8_t*>(runtime);
            if (rp < m.begin() || rp >= m.end()) {
                if (why) *why = std::format("{} vtable ({:#x}) outside module", e.name, e.fileVa);
                return false;
            }
            auto** vtbl = static_cast<void**>(runtime);
            if (!mem::isReadable(vtbl + p.tagSlotGetId, 8)) {
                if (why) *why = std::format("{} vtable unreadable", e.name);
                return false;
            }
            void* fn = vtbl[p.tagSlotGetId];
            if (!fn || !mem::inMainModule(fn) || !mem::isReadable(fn, 3)) {
                if (why) *why = std::format("{} getId slot invalid", e.name);
                return false;
            }
            const auto* b = static_cast<const std::uint8_t*>(fn);
            if (b[0] != 0xB0 || b[2] != 0xC3 || b[1] != e.expected) {
                if (why) {
                    *why = std::format("{} getId thunk is {:02X} {:02X} {:02X} (expected {})",
                                       e.name, b[0], b[1], b[2], e.expected);
                }
                return false;
            }
        }
        return true;
    }

    bool selectProfile() {
        g_moduleVersion = readModuleVersion();
        g_profile = nullptr;

        const std::array<const Profile*, 5> candidates{
            &k_1_26_63_01, &k_1_26_70_03, &k_1_26_71_01, &k_1_27_0_22,
            &k_1_26_34_00};

        // 1. exact version match
        if (!g_moduleVersion.empty()) {
            for (const Profile* p : candidates) {
                if (versionMatches(g_moduleVersion, p->id)) {
                    std::string why;
                    if (validateProfile(*p, &why)) {
                        g_profile = p;
                        log::info("game: バージョン {} -> プロファイル {}",
                                  g_moduleVersion, p->id);
                        return true;
                    }
                    log::warn("game: バージョン {} は {} に一致しますが検証に失敗しました ({})",
                              g_moduleVersion, p->id, why);
                }
            }
        } else {
            log::warn("game: モジュールのバージョンを読めませんでした。"
                      "vtable 検証でプロファイルを選びます");
        }

        // 2. fallback: whichever table validates against the live module.
        for (const Profile* p : candidates) {
            if (!g_moduleVersion.empty() && versionMatches(g_moduleVersion, p->id)) {
                continue;   // already rejected above
            }
            std::string why;
            if (validateProfile(*p, &why)) {
                g_profile = p;
                log::warn("game: バージョン不明 ({} の vtable が一致) のため "
                          "プロファイル {} を使用します",
                          p->id, p->id);
                return true;
            }
        }

        // 3. nothing matched: keep a default so callers can still inspect it,
        //    and report failure. Every caller validates addresses before use.
        g_profile = &k_1_26_70_03;
        log::error("game: 対応しているプロファイルがありません "
                   "(version={})", g_moduleVersion.empty() ? "?" : g_moduleVersion);
        return false;
    }

} // namespace mc::game
