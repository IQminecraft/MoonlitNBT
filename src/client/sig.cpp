//
// Moonlit Client - signature table and resolution
//
#include "sig.hpp"

#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "education_logic.hpp"
#include "game.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace mc::sig {
    namespace {

        // ------------------------------------------------------------------
        // THE TABLES
        //
        // One table per game build. The table is selected from the module's
        // file version (1.26.x -> retail, 1.27.x -> Preview); the rest of the
        // client only ever asks for an entry by name.
        //
        // Entry notes shared by every build:
        //   * InGamePlayScreen::render / UIScene::render start with the TLS
        //     prologue; decodeTlsSlot() reads the dword it loads.
        //   * ChatScreen::sendChat_call is a CALL SITE, not a function start:
        //     the E8 rel32 operand is wildcarded and chatSendTarget() follows it.
        //   * Input::KeyStateRef / CursorRef / LeftButtonRef resolve to the
        //     instruction, not a function; their disp offsets differ per build.
        //   * drawItemWrapper / itemStackCtorItem are optional: if they die the
        //     item icons stay empty but NBT save/load still works.
        //
        // 1.26.70.03 entries were verified against Minecraft.Windows.exe
        // 1.26.70.3. The Preview entries were extracted from
        // Minecraft.Windows.exe 1.27.0.22 (389,341,040 bytes) at the RVAs in
        // the integrated re-identification report, then normalised (RIP
        // displacements / rel32 operands wildcarded) and verified unique by a
        // full .text scan.
        // ------------------------------------------------------------------
        const std::vector<Entry> k_table_1_26_70_03 = {
            {
                "InGamePlayScreen::render",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC C0 00 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 45 38 FE FF FF FF "
                "4C 89 C3 48 89 D6 48 89 CF 8B 05 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? "
                "65 48 8B 14 25 58 00 00 00 48 8B 0C CA",
                true, true,
            },
            {
                "UIScene::render",
                "55 56 57 53 48 81 EC D8 01 00 00 48 8D AC 24 80 00 00 00 "
                "48 C7 85 50 01 00 00 FE FF FF FF 48 89 D7 48 89 CB "
                "8B 05 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? "
                "65 48 8B 14 25 58 00 00 00 48 8B 0C CA 3B 81 04 00 00 00",
                false, true,
            },
            {
                "ItemRegistry::find",
                "41 57 41 56 56 57 53 48 83 EC 20 48 89 D6 48 89 CF "
                "48 8B 81 A8 00 00 00 48 8B 89 C0 00 00 00 49 23 08 "
                "48 C1 E1 04 4C 8B 74 08 08 4C 3B B7 98 00 00 00 "
                "?? ?? 4C 89 C3 4C 8B 3C 08 0F 1F 44 00 00",
                false, true,
            },
            {
                "ItemRegistryRef::wrapper",
                "56 57 53 48 83 EC 20 48 89 D6 48 8B 51 08 48 85 D2 ?? ?? "
                "8B 42 08 31 FF 0F 1F 84 00 00 00 00 00 85 C0 ?? ?? "
                "44 8D 48 01 F0 44 0F B1 4A 08 ?? ?? "
                "48 8B 01 48 8B 79 08 48 85 C0 ?? ?? 48 89 C1 48 89 F2",
                false, false,
            },
            {
                "Item::getItem",
                "55 56 57 53 48 81 EC 08 01 00 00 48 8D AC 24 80 00 00 00 "
                "48 C7 85 80 00 00 00 FE FF FF FF 44 89 C6 48 89 D7 44 89 4D 74 "
                "48 8D 05 ?? ?? ?? ?? 48 89 01 0F 57 C0 0F 11 41 08 0F 11 41 13 "
                "66 C7 41 23 01 01",
                false, true,
            },
            {
                "MinecraftUIRenderContext::ctor",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 80 00 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 45 F8 FE FF FF FF "
                "4C 89 CF 48 89 D3 48 89 CE 48 8D 05 ?? ?? ?? ?? "
                "48 89 01 48 89 51 08 4C 89 41 10",
                true, true,
            },
            {
                "ChatScreen::sendChat_call",
                "E8 ?? ?? ?? ?? 3C 01 75 ?? 48 8B 8E 58 0D 00 00 "
                "48 C7 45 28 00 00 00 00 48 8B 01 48 8B 40 20 48 8D 55 F0 "
                "FF 15 ?? ?? ?? ?? 90 48 8B 4D 28",
                false, true,
            },
            {
                "MinecraftUIRenderContext::flushText",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 98 02 00 00 "
                "48 8D AC 24 80 00 00 00 "
                "44 0F 29 BD 00 02 00 00 44 0F 29 B5 F0 01 00 00 "
                "44 0F 29 AD E0 01 00 00 44 0F 29 A5 D0 01 00 00 "
                "44 0F 29 9D C0 01 00 00 44 0F 29 95 B0 01 00 00 "
                "44 0F 29 8D A0 01 00 00 44 0F 29 85 90 01 00 00 "
                "0F 29 BD 80 01 00 00 0F 29 B5 70 01 00 00 "
                "48 C7 85 68 01 00 00 FE FF FF FF 4C 89 C3",
                true, true,
            },
            {
                "Input::KeyStateRef",
                "48 8D 15 ?? ?? ?? ?? 83 3C 8A 01",
                false, true,
            },
            {
                "Input::CursorRef",
                "89 05 ?? ?? ?? ?? 80 7B 78 01",
                false, true,
            },
            {
                "Input::LeftButtonRef",
                "41 FE CE 0F 85 ?? ?? ?? ?? 88 1D ?? ?? ?? ??",
                false, true,
            },
            {
                "GameMode::attack",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC F0 01 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 68 01 00 00 FE FF FF FF "
                "4C 89 CB 45 89 C6 49 89 D7 48 89 CF 48 8B 41 08 "
                "48 8B 88 00 02 00 00 48 85 C9 ?? ??",
                false, true,
            },
            {
                "GameMode::slot14",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 78 06 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 F0 05 00 00 FE FF FF FF "
                "44 89 CB 4D 89 C6 49 89 D7 48 89 CE C6 85 EF 05 00 00 00 "
                "48 8B 0D ?? ?? ?? ??",
                false, true,
            },
            {
                "GameMode::useItemOn",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 05 00 00 48 8D AC 24 80 00 00 00 48 C7 85 D0 04 00 00 FE FF FF FF 4C 89 CF 4D 89 C7",
                false, true,
            },
            {
                "GameMode::startDestroyBlock",
                "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 78 4C 89 CB 44 89 C5",
                false, true,
            },
            {
                "GameMode::continueDestroyBlock",
                "55 41 57 41 56 41 54 56 57 53 48 83 EC 78 48 8D 6C 24 70 48 C7 45 00 FE FF FF FF 44 89 C3 48 89 D7 48 89 CE 48 8B 49 08",
                false, true,
            },
            {
                "Player::swing",
                "56 57 55 53 48 81 EC 88 00 00 00 44 89 C7 89 D3 48 89 CE "
                "80 B9 75 04 00 00 01 ?? ?? 8B AE 48 04 00 00 "
                "0F B6 96 74 04 00 00 48 89 F1 E8 ?? ?? ?? ?? "
                "89 C1 C1 E9 1F 01 C1 D1 F9 39 CD ?? ?? 83 BE",
                false, true,
            },
            {
                "moveHotbarSelection",
                "41 56 56 57 53 48 83 EC 38 89 D7 48 89 CE 48 8B 01 "
                "48 8B 40 68 FF 15 ?? ?? ?? ?? 48 85 C0 0F 84 3B 01 00 00",
                false, true,
            },
            {
                "setSelectedSlot",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 80 02 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 F8 01 00 00 FE FF FF FF "
                "45 84 C0 75 5E 83 FA 08 77 59 8B 59 10 89 51 10 "
                "C6 81 B0 00 00 00 00 B0 01 39 D3 74",
                false, true,
            },
            {
                "drawItemWrapper",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 60 01 00 00 "
                "48 8D AC 24 80 00 00 00 44 0F 29 85 D0 00 00 00 "
                "0F 29 BD C0 00 00 00 0F 29 B5 B0 00 00 00 "
                "48 C7 85 A8 00 00 00 FE FF FF FF",
                false, true,
            },
            {
                "itemStackCtorItem",
                "55 56 48 83 EC 58 48 8D 6C 24 50 48 C7 45 00 FE FF FF FF "
                "49 89 CA 48 8B 45 40 48 8D 0D ?? ?? ?? ?? 49 89 0A "
                "49 8D 4A 08 48 89 4D E0 0F 57 C0 41 0F 11 42 08 41 0F 11 42 13",
                false, true,
            },
        };

        const std::vector<Entry> k_table_1_27_0_22 = {
            {
                "InGamePlayScreen::render",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC D0 00 00 00 "
                "48 8D AC 24 ?? ?? ?? ?? 48 C7 45 ?? FE FF FF FF "
                "4C 89 C3 48 89 D6 48 89 CF 8B 05 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? "
                "65 48 8B 14 25 ?? ?? ?? ?? 48 8B 0C CA",
                true, true,
            },
            {
                "UIScene::render",
                "55 56 57 53 48 81 EC 18 02 00 00 48 8D AC 24 ?? ?? ?? ?? "
                "48 C7 85 ?? ?? ?? ?? FE FF FF FF 48 89 D7 48 89 CB "
                "8B 05 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? "
                "65 48 8B 14 25 ?? ?? ?? ?? 48 8B 0C CA 3B 81 ?? ?? ?? ?? "
                "0F 8F ?? ?? ?? ??",
                false, true,
            },
            {
                "ItemRegistry::find",
                "55 41 57 41 56 41 54 56 57 53 48 83 EC 70 48 8D 6C 24 ?? "
                "48 C7 45 ?? FE FF FF FF 4D 89 CE 4D 89 C7 48 89 D6 48 89 CF "
                "41 0F B6 49 ?? B8 18 00 00 00 85 C9 74 ?? 83 F9 01 "
                "0F 85 ?? ?? ?? ?? B8 10",
                false, true,
            },
            {
                "ItemRegistryRef::wrapper",
                "55 56 57 53 48 83 EC 68 48 8D 6C 24 ?? 48 C7 45 ?? FE FF FF FF "
                "4C 89 CF 48 89 D6 0F 57 C0 0F 29 45 ?? 48 8B 51 ?? 48 85 D2 74 ?? "
                "8B 42 ?? 66 90 85 C0 74 ?? 44 8D 48 ?? F0 44 0F B1 4A ?? 75 ?? "
                "0F 10 01 48 8B 09 0F 29 45 ?? 48 85 C9 75 ?? EB ?? 48 8B 4D ?? "
                "48 85 C9 75 ?? 4C 89 C3 48 8D 05 ?? ?? ?? ?? 48 89 45 ?? "
                "48 C7 45 ?? 7C 00 00 00 48 8D 05 ?? ?? ?? ?? 48 89 45 ?? "
                "48 C7 45 E8 08",
                false, true,
            },
            {
                "Item::getItem",
                "55 56 57 48 81 EC 20 01 00 00 48 8D AC 24 ?? ?? ?? ?? "
                "48 C7 85 ?? ?? ?? ?? FE FF FF FF 44 89 C6 48 89 D7 "
                "44 89 8D ?? ?? ?? ?? 48 8D 05 ?? ?? ?? ?? 48 89 01 "
                "0F 57 C0 0F 11 41 ?? 0F 11 41 ?? 66",
                false, true,
            },
            {
                "MinecraftUIRenderContext::ctor",
                "55 56 57 53 48 81 EC 88 00 00 00 48 8D AC 24 ?? ?? ?? ?? "
                "48 C7 45 ?? FE FF FF FF 4C 89 CE 48 89 D7 48 89 CB "
                "48 8D 05 ?? ?? ?? ?? 48 89 01 48 89 51 ?? 4C 89 41 ?? "
                "48 8B 02 48 8B 80 ?? ?? ?? ?? 48 8D 55 ?? 48 89 F9 FF",
                true, true,
            },
            {
                "ChatScreen::sendChat_call",
                "E8 ?? ?? ?? ?? 3C 01 75 ?? 48 8B 8E ?? ?? ?? ?? "
                "48 C7 45 ?? 00 00 00 00 48 8B 01 48 8B 40 ?? 48 8D 55 ?? "
                "FF 15 ?? ?? ?? ?? 90 48 8B 4D ??",
                false, true,
            },
            {
                "MinecraftUIRenderContext::flushText",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC C8 02 00 00 "
                "48 8D AC 24 ?? ?? ?? ?? "
                "44 0F 29 BD ?? ?? ?? ?? 44 0F 29 B5 ?? ?? ?? ?? "
                "44 0F 29 AD ?? ?? ?? ?? 44 0F 29 A5 ?? ?? ?? ?? "
                "44 0F 29 9D ?? ?? ?? ?? 44 0F 29 95 ?? ?? ?? ?? "
                "44 0F 29 8D ?? ?? ?? ?? 44 0F 29 85 ?? ?? ?? ?? "
                "0F 29 BD ?? ?? ?? ?? 0F 29 B5 ?? ?? ?? ?? "
                "48 C7 85 ?? ?? ?? ?? FE FF FF FF 4C 89 C7 0F 28 F1 "
                "48 89 8D ?? ?? ?? ??",
                true, true,
            },
            {
                "Input::KeyStateRef",
                "48 8D 0D ?? ?? ?? ?? 44 39 04 81 41 0F 94 C1 44 89 04 81",
                false, true,
            },
            {
                "Input::CursorRef",
                "89 05 ?? ?? ?? ?? 80 7B 78 01",
                false, true,
            },
            {
                "Input::LeftButtonRef",
                "80 FB 01 0F 85 ?? ?? ?? ?? 40 88 3D ?? ?? ?? ??",
                false, true,
            },
            {
                "GameMode::attack",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC B0 01 00 00 "
                "48 8D AC 24 ?? ?? ?? ?? 48 C7 85 ?? ?? ?? ?? FE FF FF FF "
                "4C 89 CB 45 89 C6 49 89 D7 48 89 CF 48 8B 41 ?? "
                "48 8B 88 ?? ?? ?? ?? 48 85 C9 74 ??",
                false, true,
            },
            {
                "GameMode::slot14",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 88 06 00 00 "
                "48 8D AC 24 ?? ?? ?? ?? 48 C7 85 ?? ?? ?? ?? FE FF FF FF "
                "44 89 CB 4C 89 85 ?? ?? ?? ?? 49 89 D4 48 89 CE "
                "C6 85 ?? ?? ?? ?? 00 48 8B 0D",
                false, true,
            },
            {
                "GameMode::useItemOn",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 05 00 00 48 8D AC 24 80 00 00 00 48 C7 85 D0 04 00 00 FE FF FF FF 4D 89 CD 4D 89 C6",
                false, true,
            },
            {
                "GameMode::startDestroyBlock",
                "41 57 41 56 56 57 55 53 48 81 EC 88 00 00 00 4C 89 CB 44 89 C5 48 89 D6",
                false, true,
            },
            {
                "GameMode::continueDestroyBlock",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 80 00 00 00 48 8D AC 24 80 00 00 00 48 C7 45 F8 FE FF FF FF 44 89 C3 48 89 D7 48 89 CE 48 8B 49 08",
                false, true,
            },
            {
                "Player::swing",
                "41 56 56 57 55 53 48 81 EC 80 00 00 00 44 89 C3 89 D7 48 89 CE "
                "80 B9 ?? ?? ?? ?? 01 75 ?? 8B AE ?? ?? ?? ?? "
                "0F B6 96 ?? ?? ?? ?? 48 89 F1 E8 ?? ?? ?? ?? "
                "89 C1 C1 E9 1F 01 C1 D1 F9 39 CD 7D ??",
                false, true,
            },
            {
                "moveHotbarSelection",
                "55 56 57 53 48 81 EC 88 00 00 00 48 8D AC 24 ?? ?? ?? ?? "
                "48 C7 45 ?? FE FF FF FF 89 D7 48 89 CE 48 8B 01 "
                "48 8B 40 ?? FF 15 ?? ?? ?? ?? 48 85 C0 0F 84 ?? ?? ?? ?? "
                "48 89 C3 48 8B 06 48 8B 80 30",
                false, true,
            },
            {
                "setSelectedSlot",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC A8 02 00 00 "
                "48 8D AC 24 ?? ?? ?? ?? 48 C7 85 ?? ?? ?? ?? FE FF FF FF "
                "45 84 C0 75 ?? 83 FA 08 77 ?? 8B 59 ?? 89 51 ?? "
                "C6 81 ?? ?? ?? ?? 00 40 B6 01",
                false, true,
            },
            {
                "drawItemWrapper",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 60 01 00 00 "
                "48 8D AC 24 80 00 00 00 44 0F 29 85 D0 00 00 00 "
                "0F 29 BD C0 00 00 00 0F 29 B5 B0 00 00 00 "
                "48 C7 85 A8 00 00 00 FE FF FF FF",
                false, true,
            },
            {
                "itemStackCtorItem",
                "55 56 48 83 EC 58 48 8D 6C 24 50 48 C7 45 00 FE FF FF FF "
                "49 89 CA 48 8B 45 40 48 8D 0D ?? ?? ?? ?? 49 89 0A "
                "49 8D 4A 08 48 89 4D E0 0F 57 C0 41 0F 11 42 08 41 0F 11 42 13",
                false, true,
            },
        };

        // ---------------------------------------------------- Education 1.26.34
        //
        // Education is an older branch with a different UI vtable and a smaller
        // TextItem. Its 15 zero-hit entries were re-identified from the RVAs in
        // the Education report; UIScene::render / drawItemWrapper /
        // itemStackCtorItem reuse the retail patterns unchanged.
        const std::vector<Entry> k_table_1_26_34_00 = {
            {
                "InGamePlayScreen::render",
                "41 56 56 57 53 48 83 EC 28 4C 89 C3 48 89 D6 48 89 CF "
                "E8 ?? ?? ?? ?? 84 C0 74 ?? 48 83 C4 28 5B 5F 5E 41 5E C3 "
                "48 83 BF 78 01 00 00 00 75 ?? 48 8D 05 ?? ?? ?? ?? "
                "48 89 44 24 20 48 8D 0D ?? ?? ?? ??",
                true, true,
            },
            {
                "UIScene::render",
                "55 56 57 53 48 81 EC D8 01 00 00 48 8D AC 24 80 00 00 00 "
                "48 C7 85 50 01 00 00 FE FF FF FF 48 89 D7 48 89 CB "
                "8B 05 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? "
                "65 48 8B 14 25 58 00 00 00 48 8B 0C CA 3B 81 04 00 00 00",
                false, true,
            },
            {
                "ItemRegistry::find",
                "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 78 48 89 D6 "
                "4D 8B 79 18 4D 85 FF 74 ?? 4C 89 CB 4D 89 C6 48 89 CF "
                "48 89 74 24 30 49 8B 29 48 8B 81 00 01 00 00 48 21 E8 "
                "48 8B 89 E8 00 00 00 48 89",
                false, true,
            },
            {
                "ItemRegistryRef::wrapper",
                "55 41 56 56 57 53 48 83 EC 60 48 8D 6C 24 60 "
                "48 C7 45 F8 FE FF FF FF 4C 89 CB 4C 89 C7 48 89 D6 "
                "0F 57 C0 0F 29 45 E0 48 8B 51 08 48 85 D2 74 ?? 8B 42 08 "
                "66 66 66 66 2E 0F 1F 84 00 00 00 00 00 85 C0 74 ?? "
                "44 8D 40 01 F0 44 0F B1 42 08 75 ?? 48 8B 01 48 89 45 E0 "
                "48 8B 49 08 48 89 4D E8 48",
                false, true,
            },
            {
                "Item::getItem",
                "55 56 57 53 48 81 EC C8 00 00 00 48 8D AC 24 80 00 00 00 "
                "48 C7 45 40 FE FF FF FF 44 89 C6 48 89 D7 48 89 CB "
                "44 89 4D 34 48 8D 05 ?? ?? ?? ?? 48 89 01 0F 57 C0 "
                "0F 11 41 08 0F 11 41 13 66",
                false, true,
            },
            {
                "MinecraftUIRenderContext::ctor",
                "55 41 56 56 57 53 48 81 EC 80 00 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 45 F8 FE FF FF FF "
                "4C 89 CE 48 89 D7 49 89 CE 48 8D 05 ?? ?? ?? ?? "
                "48 89 01 48 89 51 08 4C 89 41 10 48 8B 02 "
                "48 8B 80 38 0B 00 00",
                true, true,
            },
            {
                "ChatScreen::sendChat_call",
                "E8 ?? ?? ?? ?? 3C 01 75 ?? 48 8B 8E 58 0C 00 00 "
                "48 C7 45 28 00 00 00 00 48 8B 01 48 8B 40 20 48 8D 55 F0 "
                "FF 15 ?? ?? ?? ?? 48 8B 4D 28",
                false, true,
            },
            {
                "MinecraftUIRenderContext::flushText",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC A8 02 00 00 "
                "48 8D AC 24 80 00 00 00 "
                "44 0F 29 BD 10 02 00 00 44 0F 29 B5 00 02 00 00 "
                "44 0F 29 AD F0 01 00 00 44 0F 29 A5 E0 01 00 00 "
                "44 0F 29 9D D0 01 00 00 44 0F 29 95 C0 01 00 00 "
                "44 0F 29 8D B0 01 00 00 44 0F 29 85 A0 01 00 00 "
                "0F 29 BD 90 01 00 00 0F 29 B5 80 01 00 00 "
                "48 C7 85 78 01 00 00 FE FF FF FF 4C 89 85 A0 00 00 00 "
                "F3 0F 11 8D EC 00 00 00 48 89 8D 60 01 00 00 "
                "48 8B 41 10 0F 57 C0 0F 29 85 B0 00 00 00 "
                "48 8B 88 A0 00 00 00",
                true, true,
            },
            {
                "Input::KeyStateRef",
                "4C 8D 05 ?? ?? ?? ?? 41 83 3C 80 01 0F 94 C1 "
                "0F 94 44 24 67 C7 44 24 60 01 00 00 00",
                false, true,
            },
            {
                "Input::CursorRef",
                "0F BF 05 ?? ?? ?? ?? F3 0F 2A C0 F3 0F 11 02 "
                "0F BF 05 ?? ?? ?? ?? 0F 57 C0 F3 0F 2A C0 F3 41 0F 11 00",
                false, true,
            },
            {
                "Input::LeftButtonRef",
                "C6 05 ?? ?? ?? ?? 01 48 8B 05 ?? ?? ?? ?? 48 85 C0 "
                "0F 84 ?? ?? ?? ?? 80 B8 78 07 00 00 01 0F 85 ?? ?? ?? ??",
                false, true,
            },
            {
                "GameMode::attack",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC D0 01 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 48 01 00 00 FE FF FF FF "
                "4C 89 CB 45 89 C6 49 89 D7 48 89 CF 48 8B 41 08 "
                "48 8B 88 D8 01 00 00 48 85 C9 74 ??",
                false, true,
            },
            {
                "GameMode::slot14",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC A8 06 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 20 06 00 00 FE FF FF FF "
                "4C 89 C3 49 89 D6 48 89 CE C6 85 1F 06 00 00 00 "
                "48 8B 0D ?? ?? ?? ?? 48 8B 01",
                false, true,
            },
            {
                "GameMode::useItemOn",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 58 05 00 00 48 8D AC 24 80 00 00 00 48 C7 85 D0 04 00 00 FE FF FF FF 4D 89 CF 4D 89 C6",
                false, true,
            },
            {
                "GameMode::startDestroyBlock",
                "41 57 41 56 41 55 41 54 56 57 55 53 48 83 EC 78 4C 89 CB",
                false, true,
            },
            {
                "GameMode::continueDestroyBlock",
                "41 57 41 56 41 54 56 57 55 53 48 83 EC 30 44 89 C3 48 89 D6",
                false, true,
            },
            {
                "Player::swing",
                "56 57 53 48 81 EC 90 00 00 00 89 D3 48 89 CE "
                "80 B9 34 04 00 00 01 75 ?? 8B BE 10 04 00 00 48 89 F1 "
                "E8 ?? ?? ?? ?? 89 C1 C1 E9 1F 01 C1 D1 F9 39 CF 7D ?? "
                "83 BE 10 04 00 00 00 78 ?? 31 C0 E9 ?? ?? ?? ??",
                false, true,
            },
            {
                "moveHotbarSelection",
                "55 41 56 56 57 53 48 83 EC 50 48 8D 6C 24 50 "
                "48 C7 45 F8 FE FF FF FF 89 D7 48 89 CE 48 8B 01 "
                "48 8B 80 F8 00 00 00 FF 15 ?? ?? ?? ?? 48 85 C0 "
                "0F 84 ?? ?? ?? ?? 48 89 C3 48 8B 06 48 8B 80 18 07 00 00",
                false, true,
            },
            {
                "setSelectedSlot",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 88 02 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 00 02 00 00 FE FF FF FF "
                "89 D6 83 FA 08 0F 87 ?? ?? ?? ?? 44 8B 71 10 89 71 10 "
                "44 88 81 B0 00 00 00 45 84 C0",
                false, true,
            },
            {
                "drawItemWrapper",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 60 01 00 00 "
                "48 8D AC 24 80 00 00 00 44 0F 29 85 D0 00 00 00 "
                "0F 29 BD C0 00 00 00 0F 29 B5 B0 00 00 00 "
                "48 C7 85 A8 00 00 00 FE FF FF FF",
                false, true,
            },
            {
                "itemStackCtorItem",
                "55 56 48 83 EC 58 48 8D 6C 24 50 48 C7 45 00 FE FF FF FF "
                "49 89 CA 48 8B 45 40 48 8D 0D ?? ?? ?? ?? 49 89 0A "
                "49 8D 4A 08 48 89 4D E0 0F 57 C0 41 0F 11 42 08 41 0F 11 42 13",
                false, true,
            },
        };

        // Per-build decoding rules. The names/entries are shared; only the
        // operand position of a decoded global and the guarded call-site pair
        // differ.
        enum class ItemMapForm {
            BucketsFirst,   // 1.26.70.3 / 1.27.0.22: mov [buckets], then [mask]
            MaskFirst,      // 1.26.34.0 Education: mov [mask], then [buckets]
        };

        struct BuildParams {
            std::string_view          id;
            const std::vector<Entry>* table;
            std::size_t               leftButtonDisp;
            std::size_t               leftButtonEnd;
            std::size_t               cursorDisp;
            std::size_t               cursorEnd;
            std::uintptr_t            chatSite;
            std::uintptr_t            chatTarget;
            ItemMapForm               itemMapForm;
            std::uint8_t              itemMapFirstOp;
            std::uint8_t              itemMapSecondOp;
            std::uint8_t              itemMapHeadOp;
            std::size_t               itemMapRange;
        };

        const BuildParams k_1_26_70_03_params{
            "1.26.70.03", &k_table_1_26_70_03,
            11, 15,                    // 41 FE CE (3) / 0F 85 rel32 (6) / 88 1D disp32
            2, 6,                      // 89 05 disp32
            0x1661323, 0x15EA060,      // verified pair for 1.26.70.3
            ItemMapForm::BucketsFirst, 0x81, 0x89, 0xB7, 0x80,
        };

        // 1.26.71.01: the 1.26.70.03 signature table matches 18/18
        // unchanged (findings-moonlitnbt-sigs-71.md); only the chat
        // call-site/target verification pair moved.
        const BuildParams k_1_26_71_01_params{
            "1.26.71.01", &k_table_1_26_70_03,
            11, 15,                    // same instruction forms as 1.26.70.03
            2, 6,                      // 89 05 disp32
            0x16862B3, 0x160EFF0,      // verified pair for 1.26.71.01
            ItemMapForm::BucketsFirst, 0x81, 0x89, 0xB7, 0x80,
        };

        const BuildParams k_1_27_0_22_params{
            "1.27.0.22", &k_table_1_27_0_22,
            12, 16,                    // 80 FB 01 / 0F 85 rel32 / 40 88 3D disp32
            2, 6,                      // 89 05 disp32
            0x1684993, 0x1610040,      // verified pair for 1.27.0.22
            ItemMapForm::BucketsFirst, 0x87, 0x8F, 0xB7, 0x200,
        };

        const BuildParams k_1_26_34_00_params{
            "1.26.34.00", &k_table_1_26_34_00,
            2, 7,                      // C6 05 disp32 01
            3, 7,                      // 0F BF 05 disp32
            0x9814FC6, 0x2CF41C0,      // Education call site -> send function
            ItemMapForm::MaskFirst, 0x87, 0x8F, 0xBF, 0x200,
        };

        std::mutex                                    g_mutex;
        std::unordered_map<std::string, Resolved>     g_results;
        bool                                          g_initialized = false;
        bool                                          g_ok = false;
        const BuildParams*                            g_params = &k_1_26_70_03_params;
        void*                                         g_tlsSlot = nullptr;
        ItemMapOffsets                                g_itemMap{};
        void*                                         g_inputKeys = nullptr;
        void*                                         g_inputCursor = nullptr;
        void*                                         g_inputLeft = nullptr;

        // Version selection uses the shared parser (education_logic.hpp), so the
        // Education gate, the profile choice and the signature table cannot
        // disagree about what "1.26.34.0" means.
        [[nodiscard]] const BuildParams& selectParams() {
            std::string_view version = mc::game::moduleVersion();
            if (version.empty()) version = mc::game::P().id;
            const auto p = edu::logic::parseVersion(version);
            if (p.count < 3) return k_1_26_70_03_params;
            if (p.parts[0] == 1 && p.parts[1] == 27) return k_1_27_0_22_params;
            if (p.parts[0] == 1 && p.parts[1] == 26 && p.parts[2] == 34) {
                return k_1_26_34_00_params;
            }
            if (p.parts[0] == 1 && p.parts[1] == 26 && p.parts[2] == 71) {
                return k_1_26_71_01_params;
            }
            return k_1_26_70_03_params;
        }

        // Decodes a RIP-relative displacement inside a resolved instruction.
        [[nodiscard]] void* decodeRip(const std::uint8_t* match, std::size_t dispOffset,
                                      std::size_t instrEnd) {
            std::int32_t disp{};
            std::memcpy(&disp, match + dispOffset, sizeof(disp));
            auto* target = const_cast<std::uint8_t*>(match) + instrEnd + disp;
            return mem::inMainModule(target) ? target : nullptr;
        }

        // Sampled byte-frequency table for .text, built once per initialize().
        // scanOne() anchors memchr() on the pattern's rarest literal byte
        // instead of its first byte: prologues start with very common bytes
        // (55/41/56...), so anchoring there makes memchr() return millions of
        // candidates to reject one by one. The anchor only chooses where the
        // search starts; every candidate still has to match the FULL pattern
        // and the whole section is still walked, so uniqueness checking is
        // exactly as strict as before.
        using ByteHistogram = std::array<std::size_t, 256>;

        [[nodiscard]] ByteHistogram sampleHistogram(const mem::Section& text) {
            ByteHistogram hist{};
            // One sample per page is plenty to tell common opcode bytes from
            // rare ones, and it touches each page once before the scans fault
            // the rest in.
            for (std::size_t i = 0; i < text.size; i += 4096) {
                ++hist[text.start[i]];
            }
            return hist;
        }

        [[nodiscard]] std::uint8_t* scanOne(const Entry& e,
                                            const mem::Section& text,
                                            const ByteHistogram& hist,
                                            std::size_t* hits,
                                            std::string* why) {
            // Compile the SlimMem text ourselves and walk .text directly.
            // (mem::scan is deliberately not used here: it reported two hits
            // for patterns the loaded .text contains once, and the duplicate
            // addresses matter for diagnosis.)
            std::vector<std::uint8_t> bytes;
            std::vector<std::uint8_t> mask;
            {
                std::size_t i = 0;
                const auto text = e.pattern;
                while (i < text.size()) {
                    while (i < text.size() &&
                           (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
                            text[i] == '\n')) {
                        ++i;
                    }
                    if (i >= text.size()) break;
                    if (text[i] == '?') {
                        ++i;
                        if (i < text.size() && text[i] == '?') ++i;
                        bytes.push_back(0);
                        mask.push_back(0);
                        continue;
                    }
                    const auto hex = [](char c) -> int {
                        if (c >= '0' && c <= '9') return c - '0';
                        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                        return -1;
                    };
                    if (i + 1 >= text.size()) break;
                    const int hi = hex(text[i]);
                    const int lo = hex(text[i + 1]);
                    if (hi < 0 || lo < 0) break;
                    bytes.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
                    mask.push_back(1);
                    i += 2;
                }
            }
            if (bytes.empty()) {
                if (why) *why = "パターン不正";
                return nullptr;
            }

            if (!text.start || text.size < bytes.size()) {
                if (why) *why = ".text セクションがありません";
                return nullptr;
            }

            // Rarest literal byte = the memchr anchor (see sampleHistogram).
            std::size_t anchor = bytes.size();
            std::size_t anchorScore = static_cast<std::size_t>(-1);
            for (std::size_t i = 0; i < bytes.size(); ++i) {
                if (!mask[i]) continue;
                if (hist[bytes[i]] < anchorScore) {
                    anchorScore = hist[bytes[i]];
                    anchor = i;
                }
            }
            if (anchor == bytes.size()) {
                if (why) *why = "パターン不正";
                return nullptr;
            }

            const std::size_t plen = bytes.size();
            const std::size_t limit = text.size - plen + 1;
            std::vector<std::uint8_t*> found;
            // Anchor occurrences that can still start a full match live in
            // [anchor, anchor + limit).
            std::size_t pos = anchor;
            const std::size_t anchorEnd = anchor + limit;
            while (pos < anchorEnd && found.size() < 8) {
                const void* hit =
                    std::memchr(text.start + pos, bytes[anchor], anchorEnd - pos);
                if (!hit) break;
                const auto* anchorHit = static_cast<const std::uint8_t*>(hit);
                const auto* cand = anchorHit - anchor;
                bool ok = true;
                for (std::size_t k = 0; k < plen; ++k) {
                    if (mask[k] && cand[k] != bytes[k]) {
                        ok = false;
                        break;
                    }
                }
                if (ok) found.push_back(const_cast<std::uint8_t*>(cand));
                pos = static_cast<std::size_t>(anchorHit - text.start) + 1;
            }

            if (hits) *hits = found.size();
            if (found.empty()) {
                if (why) *why = "一致 0 件";
                return nullptr;
            }
            if (found.size() > 1) {
                const auto& mod = mem::mainModule();
                std::string list;
                for (auto* p : found) {
                    list += std::format(" {:#x}",
                                        static_cast<std::uintptr_t>(p - mod.begin()));
                }
                if (why) *why = std::format("一致 {} 件 (一意でない):{}", found.size(), list);
                if (e.uniqueOnly) return nullptr;
            }
            return found.front();
        }

        // Finds the 3-instruction TLS prologue inside the first `max` bytes of a
        // resolved function and returns the dword it reads:
        //     mov ecx, dword ptr [rip+disp32]
        //     mov rdx, qword ptr gs:[0x58]
        //     mov rcx, qword ptr [rdx+rcx*8]
        [[nodiscard]] void* decodeTlsSlot(const std::uint8_t* fn, std::size_t max) {
            static constexpr std::uint8_t kTail[] = {
                0x65, 0x48, 0x8B, 0x14, 0x25, 0x58, 0x00, 0x00, 0x00,
                0x48, 0x8B, 0x0C, 0xCA,
            };
            for (std::size_t i = 0; i + 6 + sizeof(kTail) <= max; ++i) {
                if (fn[i] != 0x8B || fn[i + 1] != 0x0D) continue;  // mov ecx,[rip+d]
                if (std::memcmp(fn + i + 6, kTail, sizeof(kTail)) != 0) continue;
                std::int32_t disp{};
                std::memcpy(&disp, fn + i + 2, sizeof(disp));
                auto* target = const_cast<std::uint8_t*>(fn) + i + 6 + disp;
                if (mem::inMainModule(target)) return target;
            }
            return nullptr;
        }

        // Decodes the item map layout from the integrated ItemRegistry::find.
        //
        // 1.26.70.3 (single +0x98 map):
        //   48 8B 81 A8 00 00 00   mov rax,[rcx+0xa8]  (buckets)
        //   48 8B 89 C0 00 00 00   mov rcx,[rcx+0xc0]  (mask)
        //   4C 3B B7 98 00 00 00   cmp r14,[rdi+0x98]  (head)
        //
        // 1.27.0.22 (integrated find, +0x98 map is the SECOND lookup, ~+0x13e):
        //   48 8B 87 A8 00 00 00   mov rax,[rdi+0xa8]
        //   48 8B 8F C0 00 00 00   mov rcx,[rdi+0xc0]
        //   4C 3B B7 98 00 00 00   cmp r14,[rdi+0x98]
        //
        // The buckets/mask instructions are adjacent in both builds, so we look
        // for the pair instead of the first `48 8B 8x` in the prologue.
        bool decodeItemMap(const std::uint8_t* findFn, std::size_t max,
                           const BuildParams& params) {
            for (std::size_t i = 0; i + 14 <= max; ++i) {
                if (findFn[i] != 0x48 || findFn[i + 1] != 0x8B ||
                    findFn[i + 2] != params.itemMapFirstOp) {
                    continue;
                }
                // The two loads are within a few instructions of each other:
                // 0x80 (retail), 0x13e (Preview), 0x19e (Education).
                std::size_t j = i + 7;
                const std::size_t pairEnd = std::min(max, i + 0x20);
                for (; j + 7 <= pairEnd; ++j) {
                    if (findFn[j] == 0x48 && findFn[j + 1] == 0x8B &&
                        findFn[j + 2] == params.itemMapSecondOp) {
                        break;
                    }
                }
                if (j + 7 > pairEnd) continue;

                std::int32_t first = 0;
                std::int32_t second = 0;
                std::memcpy(&first, findFn + i + 3, sizeof(first));
                std::memcpy(&second, findFn + j + 3, sizeof(second));
                const bool bucketsFirst =
                    params.itemMapForm == ItemMapForm::BucketsFirst;
                const std::int32_t buckets = bucketsFirst ? first : second;
                const std::int32_t mask = bucketsFirst ? second : first;

                // The head/sentinel compare follows the bucket lookup. Its
                // opcode is 4C 3B B7 on retail/Preview and 4C 3B BF on Education.
                const std::size_t headEnd = std::min(max, j + 0x40);
                for (std::size_t k = j; k + 7 <= headEnd; ++k) {
                    if (findFn[k] != 0x4C || findFn[k + 1] != 0x3B ||
                        findFn[k + 2] != params.itemMapHeadOp) {
                        continue;
                    }
                    std::int32_t head = 0;
                    std::memcpy(&head, findFn + k + 3, sizeof(head));
                    g_itemMap.buckets = buckets;
                    g_itemMap.mask = mask;
                    g_itemMap.head = head;
                    return true;
                }
            }
            return false;
        }

    } // namespace

    const std::vector<Entry>& table() { return *g_params->table; }

    bool initialize() {
        std::scoped_lock lock(g_mutex);
        if (g_initialized) return g_ok;
        g_initialized = true;

        const auto& mod = mem::mainModule();
        if (!mod.valid()) {
            log::error("sig: Minecraft.Windows.exe のモジュール情報がありません");
            g_ok = false;
            return false;
        }

        g_params = &selectParams();
        const auto& entries = *g_params->table;
        log::info("sig: シグネチャ表 {} ({} 件) を使用", g_params->id, entries.size());

        // Scan in parallel: each entry walks the whole .text (269 MB on
        // 1.26.71) to prove uniqueness, and doing 18 of those sequentially
        // was ~5.2 s of the inject time. The scans are independent reads of
        // already-loaded memory; results are collected per entry and logged
        // afterwards in table order, so the log is unchanged.
        const auto textSection = mem::findSection(".text");
        const mem::Section text = textSection ? *textSection : mem::Section{};
        const ByteHistogram hist = sampleHistogram(text);

        struct ScanOutcome {
            std::uint8_t* address{};
            std::size_t   hits{};
            std::string   why;
        };
        std::vector<ScanOutcome> outcomes(entries.size());
        const auto scanStart = std::chrono::steady_clock::now();
        {
            std::atomic<std::size_t> next{0};
            const auto worker = [&] {
                for (;;) {
                    const std::size_t i =
                        next.fetch_add(1, std::memory_order_relaxed);
                    if (i >= entries.size()) return;
                    outcomes[i].address = scanOne(entries[i], text, hist,
                                                  &outcomes[i].hits,
                                                  &outcomes[i].why);
                }
            };
            unsigned workers = std::thread::hardware_concurrency();
            if (workers == 0) workers = 4;
            workers = std::min<unsigned>(workers, 8);
            workers = std::min<unsigned>(
                workers, static_cast<unsigned>(entries.size()));
            std::vector<std::thread> threads;
            threads.reserve(workers > 0 ? workers - 1 : 0);
            for (unsigned i = 1; i < workers; ++i) {
                try {
                    threads.emplace_back(worker);
                } catch (...) {
                    break;  // fewer workers is fine; this thread drains too
                }
            }
            worker();
            for (auto& t : threads) t.join();
            const auto scanMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - scanStart)
                    .count();
            log::info("sig: スキャン {} 件を {} スレッドで {} ms",
                      entries.size(), threads.size() + 1, scanMs);
        }

        bool allRequired = true;
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const auto& e = entries[i];
            const auto& outcome = outcomes[i];
            std::uint8_t* addr = outcome.address;

            Resolved r;
            r.name    = std::string(e.name);
            r.address = addr;
            r.hits    = outcome.hits;
            r.ok      = addr != nullptr;
            r.detail  = outcome.why;

            if (!addr) {
                // Required log format (the client's convention):
                log::warn("Signature dead: {}", e.name);
                if (!outcome.why.empty()) {
                    log::warn("  {}: {}", e.name, outcome.why);
                }
                if (e.required) allRequired = false;
            } else {
                const auto rva = static_cast<std::uintptr_t>(addr - mod.begin());
                log::info("sig: {} -> RVA {:#x} ({} 件{})", e.name, rva,
                          outcome.hits, e.uniqueOnly ? "" : " / 非一意を許容");
            }
            g_results.emplace(std::string(e.name), std::move(r));
        }

        // ---- derived anchors -------------------------------------------
        if (auto it = g_results.find("InGamePlayScreen::render");
            it != g_results.end() && it->second.ok) {
            g_tlsSlot = decodeTlsSlot(it->second.address, 0x80);
        }
        if (!g_tlsSlot) {
            if (auto it = g_results.find("UIScene::render");
                it != g_results.end() && it->second.ok) {
                g_tlsSlot = decodeTlsSlot(it->second.address, 0x80);
            }
        }
        if (g_tlsSlot) {
            const auto rva = static_cast<std::uintptr_t>(
                static_cast<std::uint8_t*>(g_tlsSlot) - mod.begin());
            log::info("sig: TLS スロット dword -> RVA {:#x}", rva);
        } else {
            log::warn("Signature dead: TLSRegistrySlot (render の TLS プロローグから復号できません)");
        }

        if (auto it = g_results.find("ItemRegistry::find");
            it != g_results.end() && it->second.ok) {
            if (decodeItemMap(it->second.address, g_params->itemMapRange, *g_params)) {
                log::info("sig: ItemRegistry map offsets decoded: head={:#x} buckets={:#x} mask={:#x}",
                          g_itemMap.head, g_itemMap.buckets, g_itemMap.mask);
            } else {
                log::warn("sig: ItemRegistry map offsets を復号できません "
                          "(build={} form={} ops={:02X}/{:02X}/{:02X})",
                          g_params->id,
                          g_params->itemMapForm == ItemMapForm::BucketsFirst
                              ? "buckets-first" : "mask-first",
                          g_params->itemMapFirstOp, g_params->itemMapSecondOp,
                          g_params->itemMapHeadOp);
            }
        }

        // ---- input globals (game-owned .data, no OS polling) ------------
        if (auto it = g_results.find("Input::KeyStateRef");
            it != g_results.end() && it->second.ok) {
            g_inputKeys = decodeRip(it->second.address, 3, 7);  // lea rdx/rcx,[rip+d]
        }
        if (auto it = g_results.find("Input::CursorRef");
            it != g_results.end() && it->second.ok) {
            g_inputCursor = decodeRip(it->second.address, g_params->cursorDisp,
                                      g_params->cursorEnd);
        }
        if (auto it = g_results.find("Input::LeftButtonRef");
            it != g_results.end() && it->second.ok) {
            // 80 FB 01 (3) / 0F 85 rel32 (6) / 40 88 3D disp32 (7) -> disp at +12
            // 1.26: 41 FE CE (3) / 0F 85 rel32 (6) / 88 1D disp32 (6) -> disp at +11
            g_inputLeft = decodeRip(it->second.address, g_params->leftButtonDisp,
                                    g_params->leftButtonEnd);
        }
        if (g_inputKeys && g_inputCursor && g_inputLeft) {
            const auto rvaOf = [&](void* p) {
                return static_cast<std::uintptr_t>(static_cast<std::uint8_t*>(p) - mod.begin());
            };
            log::info("sig: 入力グローバル keys={:#x} cursor={:#x} lmb={:#x}", rvaOf(g_inputKeys),
                      rvaOf(g_inputCursor), rvaOf(g_inputLeft));
        } else {
            log::warn("Signature dead: InputGlobals (キー/カーソル/左ボタンの一部が未解決)");
        }

        g_ok = allRequired;
        log::info("sig: {} 件中 {} 件を解決 (required {})", entries.size(),
                  g_results.size(), g_ok ? "OK" : "FAILED");
        return g_ok;
    }

    const Resolved* find(std::string_view name) {
        std::scoped_lock lock(g_mutex);
        auto it = g_results.find(std::string(name));
        return it == g_results.end() ? nullptr : &it->second;
    }

    void* address(std::string_view name) {
        const auto* r = find(name);
        return (r && r->ok) ? r->address : nullptr;
    }

    std::string report() {
        std::scoped_lock lock(g_mutex);
        std::string out;
        for (const auto& e : *g_params->table) {
            auto it = g_results.find(std::string(e.name));
            if (it == g_results.end()) {
                out += std::format("  {:<32} (未スキャン)\n", e.name);
                continue;
            }
            const auto& r = it->second;
            if (r.ok) {
                out += std::format("  {:<32} {:p} ({} 件)\n", e.name,
                                   static_cast<void*>(r.address), r.hits);
            } else {
                out += std::format("  {:<32} DEAD ({})\n", e.name, r.detail);
            }
        }
        return out;
    }

    void* tlsSlotDword() { return g_tlsSlot; }

    ItemMapOffsets itemMapOffsets() { return g_itemMap; }

    void* inputKeyState() { return g_inputKeys; }
    void* inputCursor() { return g_inputCursor; }
    void* inputLeftButton() { return g_inputLeft; }

    void* chatSendTarget() {
        const void* site = address("ChatScreen::sendChat_call");
        if (!site) {
            log::warn("sig: チャット送信の call サイトが未解決です "
                      "(ChatScreen::sendChat_call)");
            return nullptr;
        }
        const auto* p = static_cast<const std::uint8_t*>(site);
        if (!mem::isReadable(p, 5) || p[0] != 0xE8) {
            log::warn("sig: call サイトの先頭が E8 ではありません ({:#02x})", p[0]);
            return nullptr;
        }
        std::int32_t rel = 0;
        std::memcpy(&rel, p + 1, sizeof(rel));
        auto* target = const_cast<std::uint8_t*>(p) + 5 + rel;
        if (!mem::inMainModule(target) || !mem::isExecutable(target)) {
            log::warn("sig: 送信関数 {:p} が本体モジュールの実行領域ではありません",
                      static_cast<void*>(target));
            return nullptr;
        }
        const auto& mod = mem::mainModule();
        const auto rvaOf = [&](const void* q) -> std::uintptr_t {
            return reinterpret_cast<std::uintptr_t>(q) -
                   reinterpret_cast<std::uintptr_t>(mod.base);
        };
        const auto hitRva = rvaOf(p);
        const auto targetRva = rvaOf(target);
        log::info("sig: チャット送信 call サイト {:#x} -> 送信関数 {:#x} "
                  "(期待値 {:#x} / {:#x}, build {})",
                  hitRva, targetRva, g_params->chatSite, g_params->chatTarget,
                  g_params->id);
        if (hitRva != g_params->chatSite || targetRva != g_params->chatTarget) {
            // A different build: the call site matched but the addresses are not
            // the verified pair. Report and refuse to hook.
            log::warn("sig: 送信関数の解決結果が期待値と違うためフックしません");
            return nullptr;
        }
        return target;
    }

    void shutdown() {
        std::scoped_lock lock(g_mutex);
        g_results.clear();
        g_initialized = false;
        g_ok = false;
        g_params = &k_1_26_70_03_params;
        g_tlsSlot = nullptr;
        g_itemMap = {};
    }

} // namespace mc::sig
