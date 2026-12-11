//
// Moonlit Client - signature table and resolution
//
#include "sig.hpp"

#include "../core/log.hpp"
#include "../core/memory.hpp"

#include <algorithm>
#include <cstring>
#include <format>
#include <mutex>
#include <unordered_map>

namespace mc::sig {
    namespace {

        // ------------------------------------------------------------------
        // THE TABLE
        //
        // Every entry was verified against Minecraft.Windows.exe 1.26.70.03;
        // the checks and hit counts are recorded in
        // offline analysis notes and offline analysis
        // ------------------------------------------------------------------
        const std::vector<Entry> g_table = {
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
                // MinecraftUIRenderContext ctor (this, IClientInstance&,
                // ScreenContext&, UIScene const&). Calls back into the client
                // list and, during UIScene::render, owns the stack context.
                "MinecraftUIRenderContext::ctor",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 80 00 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 45 F8 FE FF FF FF "
                "4C 89 CF 48 89 D3 48 89 CE 48 8D 05 ?? ?? ?? ?? "
                "48 89 01 48 89 51 08 4C 89 41 10",
                true, true,
            },
            {
                // The chat SEND function is only reachable from a CALL SITE: its
                // own prologue is shared with siblings, so a function signature
                // cannot single it out. This 46-byte sequence contains the
                // `call rel32` that targets it (verified unique, hit 0x1661323,
                // target 0x15EA060 on 1.26.70.3).
                //
                // NOT required: a build where it dies must keep the rest of the
                // client working instead of disabling the UI.
                "ChatScreen::sendChat_call",
                "E8 ?? ?? ?? ?? 3C 01 75 ?? 48 8B 8E 58 0D 00 00 "
                "48 C7 45 28 00 00 00 00 48 8B 01 48 8B 40 20 48 8D 55 F0 "
                "FF 15 ?? ?? ?? ?? 90 48 8B 4D 28",
                false, true,
            },
            {
                // MinecraftUIRenderContext::flushText(this, float deltaTime,
                // std::optional<float>). Called at the END of the game's UI
                // pass; this is where our queued primitives are submitted,
                // with the render pass fully set up (the constructor is too
                // early: the Tessellator/material state is not ready there).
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
                // The write site of the game's per-VK key state array. The
                // resolved address is the LEA instruction; its disp32 is
                // decoded into the global's address.
                "Input::KeyStateRef",
                "48 8D 15 ?? ?? ?? ?? 83 3C 8A 01",
                false, true,
            },
            {
                // The store of the WM_MOUSEMOVE cursor position
                // (mov dword [rip+d], eax).
                "Input::CursorRef",
                "89 05 ?? ?? ?? ?? 80 7B 78 01",
                false, true,
            },
            {
                // The store of the left-button state
                // (mov byte [rip+d], bl).
                "Input::LeftButtonRef",
                "41 FE CE 0F 85 ?? ?? ?? ?? 88 1D ?? ?? ?? ??",
                false, true,
            },
            {
                // GameMode attack common implementation (slot 15 of both vtables
                // funnels here). It builds the ItemUseOnActor transaction and sends
                // it through LocalPlayer::sendComplexInventoryTransaction, so
                // returning false while our UI owns the mouse means no attack
                // packet at all.
                //
                //   RVA 0x3a75300 on 1.26.70.3, 64-byte prologue, unique.
                //   ABI (approx): bool(GameMode*, Actor* target, bool, Vec3* pos)
                "GameMode::attack",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC F0 01 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 68 01 00 00 FE FF FF FF "
                "4C 89 CB 45 89 C6 49 89 D7 48 89 CF 48 8B 41 08 "
                "48 8B 88 00 02 00 00 48 85 C9 ?? ??",
                false, true,
            },
            {
                // GameMode slot 14 implementation (the other attack/interact body;
                // both send the same kind of transaction, and the naming is still
                // undecided -- see the analysis).
                //
                //   RVA 0x3a745f0 on 1.26.70.3, 64-byte prologue, unique.
                "GameMode::slot14",
                "55 41 57 41 56 41 55 41 54 56 57 53 48 81 EC 78 06 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 F0 05 00 00 FE FF FF FF "
                "44 89 CB 4D 89 C6 49 89 D7 48 89 CE C6 85 EF 05 00 00 00 "
                "48 8B 0D ?? ?? ?? ??",
                false, true,
            },
            {
                // Player::swing(this, source, hand) -- the arm animation and the
                // swing event, which the attack hooks above do NOT cover.
                //
                //   RVA 0x35adf30 on 1.26.70.3, 64-byte prologue, unique.
                "Player::swing",
                "56 57 55 53 48 81 EC 88 00 00 00 44 89 C7 89 D3 48 89 CE "
                "80 B9 75 04 00 00 01 ?? ?? 8B AE 48 04 00 00 "
                "0F B6 96 74 04 00 00 48 89 F1 E8 ?? ?? ?? ?? "
                "89 C1 C1 E9 1F 01 C1 D1 F9 39 CD ?? ?? 83 BE",
                false, true,
            },
            {
                // moveHotbarSelection(this, delta) -- the wheel's own hotbar step
                // (+/-1 modulo 9). The game reads the wheel from its GameInput
                // device poll, NOT from window messages, which is why swallowing
                // WM_MOUSEWHEEL never stopped it.
                //
                //   RVA 0x20df970 on 1.26.70.3, 36-byte prologue, unique.
                "moveHotbarSelection",
                "41 56 56 57 53 48 83 EC 38 89 D7 48 89 CE 48 8B 01 "
                "48 8B 40 68 FF 15 ?? ?? ?? ?? 48 85 C0 0F 84 3B 01 00 00",
                false, true,
            },
            {
                // setSelectedSlot(proxy, slot, force) -- the FINAL writer of the
                // hotbar selection (proxy+0x10) and the MobEquipment sender. The
                // wheel normally arrives through moveHotbarSelection above, but the
                // live test showed the ClickGui still scrolling the hotbar, so this
                // is the catch-all for every remaining path while a UI is open.
                // Blocking it is safe here because our UI also swallows the number
                // keys, so nothing legitimate changes the slot while it is enabled.
                //
                //   RVA 0x355a5f0 on 1.26.70.3, 64-byte prologue, unique.
                "setSelectedSlot",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 80 02 00 00 "
                "48 8D AC 24 80 00 00 00 48 C7 85 F8 01 00 00 FE FF FF FF "
                "45 84 C0 75 5E 83 FA 08 77 59 8B 59 10 89 51 10 "
                "C6 81 B0 00 00 00 00 B0 01 39 D3 74",
                false, true,
            },
            {
                // The game's own HUD item renderer (the one the "item flying to
                // the hotbar" effect uses). It decides internally whether an item
                // is a block (isometric) or flat, so the caller does not branch
                // on the type.
                //
                //   RVA 0xe63c0e0 on 1.26.70.3, prologue-only signature verified
                //   unique by walking .text.
                //
                // ABI: void drawItem(void* ctx, void* clientInstance,
                //                    ItemStack* stack, float x, float y,
                //                    float scaleY, int unknown)
                // (`scaleY` is 1.0 and `unknown` is 0 in Horion's ArmorHud and
                // InventoryViewer.)
                //
                // NOT required: without it the item cells stay empty and the name
                // tooltip + click-to-give keep working.
                "drawItemWrapper",
                "55 41 57 41 56 41 54 56 57 53 48 81 EC 60 01 00 00 "
                "48 8D AC 24 80 00 00 00 44 0F 29 85 D0 00 00 00 "
                "0F 29 BD C0 00 00 00 0F 29 B5 B0 00 00 00 "
                "48 C7 85 A8 00 00 00 FE FF FF FF",
                false, true,
            },
            {
                // ItemStack constructor taking (Item const&, count, aux, tag):
                //
                //   RVA 0x324a480 on 1.26.70.3 (prologue-only, unique).
                //
                // ABI: void* ItemStack(void* self, const Item* item, int count,
                //                      int aux, const CompoundTag* tagOrNull)
                // `self` is 0x80 bytes, 16-byte aligned.
                //
                // NOT required, for the same reason as drawItemWrapper.
                "itemStackCtorItem",
                "55 56 48 83 EC 58 48 8D 6C 24 50 48 C7 45 00 FE FF FF FF "
                "49 89 CA 48 8B 45 40 48 8D 0D ?? ?? ?? ?? 49 89 0A "
                "49 8D 4A 08 48 89 4D E0 0F 57 C0 41 0F 11 42 08 41 0F 11 42 13",
                false, true,
            },
        };

        std::mutex                                    g_mutex;
        std::unordered_map<std::string, Resolved>     g_results;
        bool                                          g_initialized = false;
        bool                                          g_ok = false;
        void*                                         g_tlsSlot = nullptr;
        ItemMapOffsets                                g_itemMap{};
        void*                                         g_inputKeys = nullptr;
        void*                                         g_inputCursor = nullptr;
        void*                                         g_inputLeft = nullptr;

        // Decodes a RIP-relative displacement inside a resolved instruction.
        [[nodiscard]] void* decodeRip(const std::uint8_t* match, std::size_t dispOffset,
                                      std::size_t instrEnd) {
            std::int32_t disp{};
            std::memcpy(&disp, match + dispOffset, sizeof(disp));
            auto* target = const_cast<std::uint8_t*>(match) + instrEnd + disp;
            return mem::inMainModule(target) ? target : nullptr;
        }

        [[nodiscard]] std::uint8_t* scanOne(const Entry& e, std::size_t* hits,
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

            const auto text = mem::findSection(".text");
            if (!text || !text->start || text->size < bytes.size()) {
                if (why) *why = ".text セクションがありません";
                return nullptr;
            }

            const std::size_t plen = bytes.size();
            const std::size_t limit = text->size - plen + 1;
            std::vector<std::uint8_t*> found;
            std::size_t pos = 0;
            while (pos < limit && found.size() < 8) {
                const void* hit = std::memchr(text->start + pos, bytes[0], limit - pos);
                if (!hit) break;
                const auto* cand = static_cast<const std::uint8_t*>(hit);
                bool ok = true;
                for (std::size_t k = 1; k < plen; ++k) {
                    if (mask[k] && cand[k] != bytes[k]) {
                        ok = false;
                        break;
                    }
                }
                if (ok) found.push_back(const_cast<std::uint8_t*>(cand));
                pos = static_cast<std::size_t>(cand - text->start) + 1;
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

        [[nodiscard]] std::ptrdiff_t imm32At(const std::uint8_t* fn, std::size_t max,
                                             const std::uint8_t (&op)[3],
                                             std::size_t* from = nullptr) {
            for (std::size_t i = from ? *from : 0; i + 7 <= max; ++i) {
                if (fn[i] != op[0] || fn[i + 1] != op[1] || fn[i + 2] != op[2]) continue;
                std::int32_t imm{};
                std::memcpy(&imm, fn + i + 3, sizeof(imm));
                if (from) *from = i + 7;
                return static_cast<std::ptrdiff_t>(imm);
            }
            return 0;
        }

        void decodeItemMap(const std::uint8_t* findFn) {
            // The find body embeds the unordered_map layout:
            //   48 8B 81 A8 00 00 00   mov rax,[rcx+0xa8]  (bucket array)
            //   48 8B 89 C0 00 00 00   mov rcx,[rcx+0xc0]  (mask)
            //   4C 3B B7 98 00 00 00   cmp r14,[rdi+0x98]  (sentinel)
            const std::uint8_t buckets[3] = {0x48, 0x8B, 0x81};
            const std::uint8_t mask[3]    = {0x48, 0x8B, 0x89};
            const std::uint8_t head[3]    = {0x4C, 0x3B, 0xB7};
            g_itemMap.buckets = imm32At(findFn, 0x80, buckets);
            g_itemMap.mask    = imm32At(findFn, 0x80, mask);
            g_itemMap.head    = imm32At(findFn, 0x80, head);
        }

    } // namespace

    const std::vector<Entry>& table() { return g_table; }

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

        bool allRequired = true;
        for (const auto& e : g_table) {
            std::size_t hits = 0;
            std::string why;
            std::uint8_t* addr = scanOne(e, &hits, &why);

            Resolved r;
            r.name    = std::string(e.name);
            r.address = addr;
            r.hits    = hits;
            r.ok      = addr != nullptr;
            r.detail  = why;

            if (!addr) {
                // Required log format (the client's convention):
                log::warn("Signature dead: {}", e.name);
                if (!why.empty()) log::warn("  {}: {}", e.name, why);
                if (e.required) allRequired = false;
            } else {
                const auto rva = static_cast<std::uintptr_t>(addr - mod.begin());
                log::info("sig: {} -> RVA {:#x} ({} 件{})", e.name, rva, hits,
                          e.uniqueOnly ? "" : " / 非一意を許容");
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
            decodeItemMap(it->second.address);
            log::info("sig: ItemRegistry map offsets decoded: head={:#x} buckets={:#x} mask={:#x}",
                      g_itemMap.head, g_itemMap.buckets, g_itemMap.mask);
        }

        // ---- input globals (game-owned .data, no OS polling) ------------
        if (auto it = g_results.find("Input::KeyStateRef");
            it != g_results.end() && it->second.ok) {
            g_inputKeys = decodeRip(it->second.address, 3, 7);  // lea rdx,[rip+d]
        }
        if (auto it = g_results.find("Input::CursorRef");
            it != g_results.end() && it->second.ok) {
            g_inputCursor = decodeRip(it->second.address, 2, 6);  // mov [rip+d],eax
        }
        if (auto it = g_results.find("Input::LeftButtonRef");
            it != g_results.end() && it->second.ok) {
            // 41 FE CE (3) / 0F 85 rel32 (6) / 88 1D disp32 (6) -> disp at +11
            g_inputLeft = decodeRip(it->second.address, 11, 15);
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
        log::info("sig: {} 件中 {} 件を解決 (required {})", g_table.size(),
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
        for (const auto& e : g_table) {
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
                  "(期待値 0x1661323 / 0x15ea060)", hitRva, targetRva);
        if (hitRva != 0x1661323 || targetRva != 0x15ea060) {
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
        g_tlsSlot = nullptr;
        g_itemMap = {};
    }

} // namespace mc::sig
