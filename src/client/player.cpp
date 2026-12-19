//
// Moonlit NBT Client - the authoritative held ItemStack (see player.hpp)
//
#include "player.hpp"

#include "../core/heap.hpp"
#include "../core/hooks.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "game.hpp"
#include "flags.hpp"
#include "instance.hpp"
#include "item_finder.hpp"

#include <windows.h>

#include <atomic>
#include <format>
#include <mutex>
#include <vector>

namespace mc::player {
    namespace {

        // The player pointer is read from the game thread (CI slot, every
        // frame) and from the worker (commands, give). It is therefore atomic;
        // g_mutex only serialises the heap scan and its bookkeeping, so the game
        // thread NEVER waits behind a 5-second scan.
        std::atomic<void*> g_player{nullptr};
        // The authoritative (integrated-server) Player, captured by the
        // ServerPlayer constructor hook. Kept apart from g_player on purpose:
        // g_player is the DISPLAY LocalPlayer (CI slot), the one whose write is
        // overwritten by the next inventory update.
        std::atomic<void*> g_authPlayer{nullptr};

        // ServerPlayer::ServerPlayer -- 20 integer arguments (RCX/RDX/R8/R9 plus
        // 16 stack qwords up to [rsp+0x98]), returns `this` in RAX. The caller
        // allocates; we never construct one ourselves.
        using ServerPlayerCtorFn = void* (__fastcall*)(
            void*, void*, void*, void*,
            std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t,
            std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t,
            std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t,
            std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);

        ServerPlayerCtorFn g_serverCtor{};

        void* __fastcall detourServerPlayerCtor(
            void* self, void* a2, void* a3, void* a4,
            std::uintptr_t a5, std::uintptr_t a6, std::uintptr_t a7,
            std::uintptr_t a8, std::uintptr_t a9, std::uintptr_t a10,
            std::uintptr_t a11, std::uintptr_t a12, std::uintptr_t a13,
            std::uintptr_t a14, std::uintptr_t a15, std::uintptr_t a16,
            std::uintptr_t a17, std::uintptr_t a18, std::uintptr_t a19,
            std::uintptr_t a20) {
            void* result = g_serverCtor
                               ? g_serverCtor(self, a2, a3, a4, a5, a6, a7, a8,
                                              a9, a10, a11, a12, a13, a14, a15,
                                              a16, a17, a18, a19, a20)
                               : self;
            const auto& p = game::P();
            if (!result || !p.serverPlayerVtable) return result;

            // After construction the exact vtable tells ServerPlayer from
            // SimulatedPlayer (0x103a3f00) and every other class in the chain.
            void* vt = nullptr;
            if (!mem::safeRead(result, &vt, sizeof(vt)) ||
                vt != game::va(p.serverPlayerVtable)) {
                return result;
            }
            g_authPlayer.store(result, std::memory_order_release);
            log::info("authplayer: ServerPlayer を捕捉しました {:p} (ctor)", result);
            return result;
        }

        // Bumped by reset(). A scan that started before the reset must not
        // publish its result afterwards: that would resurrect the player of the
        // previous world right after the caches were dropped.
        std::atomic<std::uint64_t> g_generation{0};
        std::mutex g_mutex;
        bool       g_checked{false};
        bool       g_ok{false};

        // A failed scan costs ~5 s over the heap. "Not in a world yet" is
        // remembered for a few seconds instead of being retried on every
        // command, which is what made a first `.give` feel like a hang.
        constexpr std::uint64_t kScanRetryMs = 5000;
        std::uint64_t g_lastScanMs{};
        bool          g_scanFailed{false};

        // Calls a virtual on an object. `slot` is in qwords.
        using GetItemFn = void* (*)(void* self);

        // The memory region that holds this thread's stack.
        //
        // The heap scan walks every readable PRIVATE page, and the stack is one
        // of them. Our own frame contains the vtable addresses being searched
        // for, so the stack ALWAYS yields false hits; skipping it by region (not
        // by individual address) also removes the frames of our callers.
        struct StackBounds {
            const std::uint8_t* lo{};
            const std::uint8_t* hi{};
            [[nodiscard]] bool contains(const void* p) const noexcept {
                const auto* a = static_cast<const std::uint8_t*>(p);
                return lo && a >= lo && a < hi;
            }
        };

        StackBounds thisStackRegion() {
            // A local's address is inside the stack; VirtualQuery tells us where
            // that region starts and how big it is.
            std::uint8_t probe = 0;
            MEMORY_BASIC_INFORMATION mbi{};
            if (VirtualQuery(&probe, &mbi, sizeof(mbi)) != sizeof(mbi) ||
                !mbi.BaseAddress || mbi.State != MEM_COMMIT) {
                return {};
            }
            const auto* base = static_cast<const std::uint8_t*>(mbi.BaseAddress);
            return {base, base + mbi.RegionSize};
        }

        // Sanity-checks that `p` plausibly points at an ItemStack:
        //   * readable
        //   * its vtable is inside the game module
        //   * the count byte (+0x22) is a legal stack size
        bool looksLikeItemStack(const void* p) {
            if (!p) return false;
            const auto* b = static_cast<const std::uint8_t*>(p);
            if (!mem::isReadable(b, 0x30)) return false;

            void* vt = nullptr;
            if (!mem::safeRead(b, &vt, sizeof(vt)) || !vt) return false;
            if (!mem::inMainModule(vt)) return false;

            std::uint8_t count = 0;
            if (!mem::safeRead(b + game::P().itemCount, &count, 1)) return false;
            return count <= 64;
        }

        // Verifies the build before anything is called: slot 77 of every known
        // vtable must hold a real function inside the module. This is what makes
        // scanning safe -- an unexpected build is refused instead of calling a
        // garbage address.
        bool verifyChain() {
            int good = 0;
            for (const auto fileVa : game::P().localPlayerVtables) {
                if (fileVa == 0) continue;
                void* vt = game::va(fileVa);
                if (!vt || !mem::inMainModule(vt)) continue;
                if (!mem::isReadable(static_cast<std::uint8_t*>(vt) +
                                         game::P().slotGetSelectedItem * 8,
                                     sizeof(void*))) {
                    continue;
                }
                void* fn = nullptr;
                if (!mem::safeRead(static_cast<std::uint8_t*>(vt) +
                                       game::P().slotGetSelectedItem * 8,
                                   &fn, sizeof(fn))) {
                    continue;
                }
                if (fn && mem::inMainModule(reinterpret_cast<const void*>(fn)) &&
                    mem::isExecutable(reinterpret_cast<const void*>(fn))) {
                    ++good;
                }
            }

            if (good == 0) {
                log::error("player: getSelectedItem (slot {}) を持つ vtable が"
                           "見つかりません。このビルドには未対応です",
                           game::P().slotGetSelectedItem);
                return false;
            }
            log::info("player: vtable 検証 OK ({} 個の vtable の slot {})", good,
                      game::P().slotGetSelectedItem);
            return true;
        }

        // Runtime addresses of every known LocalPlayer vtable.
        //
        // These MUST be base+RVA. An earlier version passed the FILE VAs
        // (0x14F0C57D0 / 0x14EFF8DD0) straight to the scanner, which compares
        // heap qwords literally. No object in the process ever holds a file VA,
        // so every "hit" was one of our OWN copies of those two constants -- a
        // `std::vector` in this very function plus spilled registers on the
        // stack -- and the slot-77 read then dereferenced 0x14F0C57D0 as if it
        // were a live pointer, failed `isReadable`, and produced `called=0` for
        // every candidate. The dump proved it: candidate[2] read back
        // `000000014F0C57D0` where a live vtable pointer belongs.
        std::vector<std::uintptr_t> runtimeVtables() {
            std::vector<std::uintptr_t> out;
            for (const std::uintptr_t fileVa : game::P().localPlayerVtables) {
                if (fileVa == 0) continue;
                if (void* p = game::va(fileVa)) {
                    out.push_back(reinterpret_cast<std::uintptr_t>(p));
                }
            }
            return out;
        }

        // runtimeVtables() allocates; the validation paths run per call, so the
        // list is built once from the selected profile.
        bool looksLikePlayer(const void* obj,
                             const std::vector<std::uintptr_t>& vtables,
                             std::string* why,
                             void** proxyOut,
                             void** inventoryOut,
                             int* slotOut);

        const std::vector<std::uintptr_t>& knownVtables() {
            static const std::vector<std::uintptr_t> v = runtimeVtables();
            return v;
        }

        // Cheap structural re-check (no game call). Used before using a cached
        // pointer and by the CI slot feed on the game thread.
        bool validPlayer(void* obj) {
            if (!obj) return false;
            void* proxy = nullptr;
            void* inventory = nullptr;
            int slot = -1;
            std::string why;
            return looksLikePlayer(obj, knownVtables(), &why, &proxy, &inventory,
                                   &slot);
        }

        // Structural proof that `obj` is a live LocalPlayer.
        //
        // This is deliberately checked BEFORE any virtual call. The scan also
        // sees our own data (any qword holding a vtable address matches), and
        // calling slot 77 on a vector buffer would jump into who-knows-where.
        // The chain below is the same one `getSelectedItem` itself walks, so a
        // candidate that passes it is a player in every way the call needs:
        //   obj+0x5E0 -> proxy ; proxy+0xB0 flag ; proxy+0xB8 inventory ;
        //   proxy+0x10 selected slot ; inventory vtable slot 7 = getItem.
        bool looksLikePlayer(const void* obj,
                             const std::vector<std::uintptr_t>& vtables,
                             std::string* why,
                             void** proxyOut,
                             void** inventoryOut,
                             int* slotOut) {
            const auto* b = static_cast<const std::uint8_t*>(obj);
            if (!mem::isReadable(b, game::P().playerInventoryProxy + 8)) {
                *why = "player not readable";
                return false;
            }

            void* vt = nullptr;
            if (!mem::safeRead(b, &vt, sizeof(vt)) || !vt) {
                *why = "no vtable";
                return false;
            }
            bool known = false;
            for (const auto v : vtables) {
                if (reinterpret_cast<std::uintptr_t>(vt) == v) {
                    known = true;
                    break;
                }
            }
            if (!known) {
                *why = "unknown vtable";
                return false;
            }

            void* proxy = nullptr;
            if (!mem::safeRead(b + game::P().playerInventoryProxy, &proxy,
                               sizeof(proxy)) ||
                !proxy) {
                *why = "no inventory proxy";
                return false;
            }
            const auto* pb = static_cast<const std::uint8_t*>(proxy);
            if (!mem::isReadable(pb, game::P().proxyInventory + 8)) {
                *why = "proxy not readable";
                return false;
            }

            std::uint8_t hasInventory = 0;
            if (!mem::safeRead(pb + game::P().proxyHasInventory, &hasInventory, 1)) {
                *why = "flag unreadable";
                return false;
            }

            void* inventory = nullptr;
            if (!mem::safeRead(pb + game::P().proxyInventory, &inventory,
                               sizeof(inventory)) ||
                !inventory) {
                *why = "no inventory";
                return false;
            }

            int slot = -1;
            if (!mem::safeRead(pb + game::P().proxySelectedSlot, &slot, sizeof(slot))) {
                *why = "slot unreadable";
                return false;
            }
            if (slot < 0 || slot > 64) {
                *why = std::format("implausible slot {}", slot);
                return false;
            }

            void* invVt = nullptr;
            if (!mem::safeRead(inventory, &invVt, sizeof(invVt)) || !invVt ||
                !mem::inMainModule(invVt)) {
                *why = "inventory vtable bad";
                return false;
            }
            void* getItem = nullptr;
            if (!mem::safeRead(static_cast<void**>(invVt) + 7, &getItem, sizeof(getItem)) ||
                !getItem || !mem::inMainModule(getItem) ||
                !mem::isExecutable(getItem)) {
                *why = "getItem bad";
                return false;
            }

            *proxyOut = proxy;
            *inventoryOut = inventory;
            *slotOut = slot;
            (void)hasInventory;
            return true;
        }

        // Finds the live player by scanning the heap for its vtable.
        //
        // `publish` false returns the result through `playerOut` without
        // publishing it (used when a caller only wants to probe the scan).
        void* findPlayer(bool publish, void** playerOut) {
            // A reset during the (multi-second) walk means the result belongs to
            // the previous world; it must not be published.
            const std::uint64_t generation = g_generation.load(std::memory_order_acquire);
            const std::vector<std::uintptr_t> vtables = runtimeVtables();
            if (vtables.empty()) {
                log::error("player: LocalPlayer の vtable アドレスを解決できません");
                return nullptr;
            }
            for (const auto v : vtables) {
                log::info("player: vtable 実行時アドレス {:p}",
                          reinterpret_cast<const void*>(v));
            }

            mem::installGuard();

            mem::ScanBudget budget;
            // NO byte budget: the earlier 512 MB cap was actively harmful.
            // `findObjectsWithAnyVtable` examines the SMALLEST regions first, so
            // the cap only ever covered small allocations while the player lives
            // in one of the multi-hundred-MB arenas. The result was 33 candidates
            // and not one real player ("no inventory proxy", "inventory vtable
            // bad", ...). A full pass over ~2.2 GB costs roughly 5 s once per
            // session -- the result is cached -- which is a fair price for
            // actually finding the object.
            budget.maxBytes = 0;
            budget.maxHits = 20000;

            const auto hits = mem::findObjectsWithAnyVtable(vtables, budget);
            log::info("player: vtable ヒット {} 件", hits.size());

            // This thread's own stack region, so stack false hits can be skipped.
            StackBounds stack{thisStackRegion()};

            std::size_t tried = 0;
            std::size_t called = 0;

            // A structurally valid candidate whose item is a static, in-module
            // stack (the game's "empty hand" singleton). Kept only as a last
            // resort so an empty hand still resolves to a player.
            void* fallbackPlayer = nullptr;
            void* fallbackItem = nullptr;

            // Attempts one candidate. Returns the item when this is THE player.
            auto consider = [&](const mem::VtableHit& h) -> void* {
                void* obj = h.object;
                if (!obj) return nullptr;
                if (stack.contains(obj)) return nullptr;   // our own stack

                ++tried;

                if (tried <= 6) {
                    std::uint8_t raw[0x20]{};
                    std::string hex;
                    if (mem::safeRead(obj, raw, sizeof(raw))) {
                        for (std::size_t i = 0; i < sizeof(raw); i += 8) {
                            hex += std::format("{:016X} ",
                                               *reinterpret_cast<const std::uint64_t*>(raw + i));
                        }
                    }
                    log::info("player: 候補[{}] obj={:p} vt={:p} raw[ {}]", tried, obj,
                              static_cast<void*>(h.vtable), hex);
                }

                // Structural proof before any virtual call (see looksLikePlayer).
                void* proxy = nullptr;
                void* inventory = nullptr;
                int slot = -1;
                std::string why;
                if (!looksLikePlayer(obj, vtables, &why, &proxy, &inventory, &slot)) {
                    if (tried <= 6) {
                        log::info("player: 候補[{}] 不採用: {}", tried, why);
                    }
                    return nullptr;
                }

                void** vt = nullptr;
                if (!mem::safeRead(obj, &vt, sizeof(vt)) || !vt) return nullptr;
                GetItemFn fn = nullptr;
                if (!mem::safeRead(vt + game::P().slotGetSelectedItem, &fn,
                                   sizeof(fn))) {
                    return nullptr;
                }
                if (!fn || !mem::inMainModule(reinterpret_cast<const void*>(fn))) {
                    return nullptr;
                }

                ++called;
                const auto vtRva = reinterpret_cast<std::uintptr_t>(vt) -
                                   reinterpret_cast<std::uintptr_t>(
                                       mem::mainModule().base);
                log::info("player: 候補[{}/{}] obj={:p} vtable={:p} RVA={:#x} "
                          "proxy={:p} inventory={:p} slot={} fn={:p}",
                          called, hits.size(), obj, static_cast<void*>(vt), vtRva,
                          proxy, inventory, slot,
                          reinterpret_cast<const void*>(fn));

                void* item = fn(obj);
                if (!item) return nullptr;

                // A REAL ItemStack is heap-allocated. `getSelectedItem` returns
                // the game's static empty stack (inside .data) for an empty hand,
                // and a base-table object with a perfectly plausible proxy chain
                // exists that always returns exactly that. Accepting it made F6
                // save "{Count:0b,Damage:0s,WasPickedUp:0b}" from a player who was
                // visibly holding an enchanted pickaxe -- right after a
                // re-injection, which is what exposed it.
                const bool heapItem = !mem::inMainModule(item);
                log::info("player:   -> item={:p} (ItemStack={} heap={} inModule={})",
                          item, looksLikeItemStack(item) ? "yes" : "no",
                          heapItem ? "yes" : "no",
                          mem::inMainModule(item) ? "yes" : "no");

                if (looksLikeItemStack(item) && heapItem) {
                    log::info("player: LocalPlayer を特定 {:p} (vtable {:p}) -> item {:p}",
                              obj, static_cast<void*>(vt), item);
                    if (playerOut) *playerOut = obj;
                    if (publish &&
                        generation == g_generation.load(std::memory_order_acquire)) {
                        g_player.store(obj, std::memory_order_release);
                    }
                    // Return the ITEM, not the player. Returning `obj` here is a
                    // bug that has already cost one game process: the caller
                    // passed the player object to `saveLive`, which read its
                    // fields as an ItemStack and faulted.
                    return item;
                }
                if (!fallbackPlayer && looksLikeItemStack(item)) {
                    fallbackPlayer = obj;
                    fallbackItem = item;
                }
                return nullptr;
            };

            // Try each known vtable in profile order. The first entry is the
            // concrete LocalPlayer table observed on a live player; the others
            // are base tables / subclasses that also carry getSelectedItem at
            // slot 77. Every candidate is structurally validated (see
            // looksLikePlayer) before the virtual call, so an impostor is
            // rejected instead of trusted.
            for (const auto v : vtables) {
                for (const auto& h : hits) {
                    if (reinterpret_cast<std::uintptr_t>(h.vtable) != v) continue;
                    if (void* item = consider(h)) return item;
                }
            }

            if (fallbackPlayer) {
                log::warn("player: 手持ちが空のため静的 ItemStack {:p} を使用します "
                          "(player {:p})", fallbackItem, fallbackPlayer);
                if (playerOut) *playerOut = fallbackPlayer;
                if (publish &&
                    generation == g_generation.load(std::memory_order_acquire)) {
                    g_player.store(fallbackPlayer, std::memory_order_release);
                }
                return fallbackItem;
            }

            log::error("player: 適切な LocalPlayer が見つかりません (候補={} 呼び出し={})",
                       tried, called);
            return nullptr;
        }

        // The cache first, then the heap scan. Runs with g_mutex held, which is
        // what serialises the scan; the cached pointer itself is atomic so the
        // game thread never waits here.
        //
        // The CI slot (player::observeClientInstancePlayer, game thread) fills
        // g_player without scanning, so the scan below is the fallback: it only
        // runs when no instance has been observed yet (1.26.63.01, or before the
        // first world frame).
        void* resolveLocked() {
            if (!g_checked) {
                g_ok = verifyChain();
                g_checked = true;
            }
            if (!g_ok) return nullptr;

            void* cached = g_player.load(std::memory_order_acquire);
            if (cached) {
                void* proxy = nullptr;
                void* inventory = nullptr;
                int slot = -1;
                std::string why;
                if (looksLikePlayer(cached, knownVtables(), &why, &proxy, &inventory,
                                    &slot)) {
                    return cached;
                }
                log::info("player: 保持していた LocalPlayer {:p} が無効になりました ({})",
                          cached, why);
                g_player.store(nullptr, std::memory_order_release);
            }

            const std::uint64_t now = GetTickCount64();
            if (g_scanFailed && now - g_lastScanMs < kScanRetryMs) return nullptr;
            g_lastScanMs = now;
            (void)findPlayer(true, nullptr);
            void* found = g_player.load(std::memory_order_acquire);
            g_scanFailed = (found == nullptr);
            return found;
        }

    } // namespace

    void* selectedItem() {
        void* p = g_player.load(std::memory_order_acquire);
        if (p && !validPlayer(p)) {
            // The object went away (left the world). Drop it and resolve again.
            g_player.store(nullptr, std::memory_order_release);
            p = nullptr;
        }
        if (!p) {
            std::scoped_lock lock(g_mutex);
            p = resolveLocked();
        }
        if (!p) return nullptr;

        void** vt = nullptr;
        GetItemFn fn = nullptr;
        if (!mem::safeRead(p, &vt, sizeof(vt)) || !vt ||
            !mem::safeRead(vt + game::P().slotGetSelectedItem, &fn, sizeof(fn)) ||
            !fn || !mem::inMainModule(reinterpret_cast<const void*>(fn))) {
            return nullptr;
        }

        void* item = fn(p);
        if (looksLikeItemStack(item)) return item;
        log::info("player: LocalPlayer {:p} の item が不正 ({:p})", p, item);
        return nullptr;
    }

    void reset() {
        // Non-blocking on purpose: the render thread calls this on a world
        // switch and must not wait behind a heap scan.
        g_generation.fetch_add(1, std::memory_order_acq_rel);
        g_player.store(nullptr, std::memory_order_release);
        // Do NOT clear g_authPlayer here: the ServerPlayer ctor fires during
        // world loading, before the CI generation change that calls reset(),
        // so clearing it here loses the only capture and give falls back to
        // display-only (observed on 1.26.71.01, 2026-12-19). Stale captures
        // are dropped by authoritativePlayer()'s vtable + structural check.
    }

    bool authoritativeAvailable() {
        const auto& p = game::P();
        return p.serverPlayerVtable != 0 && p.serverPlayerCtor != 0 &&
               p.inventoryVtable != 0;
    }

    bool initializeAuthoritative() {
        if (!authoritativeAvailable()) {
            log::info("authplayer: 権威側の値が未固定のビルドのため、実体書き込みは"
                      "行いません (表示のみ)");
            return false;
        }
        const auto& p = game::P();
        void* target = game::va(p.serverPlayerCtor);
        if (!target || !mem::inMainModule(target) || !mem::isExecutable(target)) {
            log::warn("authplayer: ServerPlayer ctor ({:#x}) を検証できません",
                      p.serverPlayerCtor);
            return false;
        }
        auto& hm = hook::HookManager::get();
        auto& h = hm.addInline("ServerPlayer::ctor", target,
                               reinterpret_cast<void*>(&detourServerPlayerCtor));
        if (!h.installed()) {
            log::warn("authplayer: ServerPlayer ctor フックを設置できません");
            return false;
        }
        g_serverCtor = reinterpret_cast<ServerPlayerCtorFn>(h.original());
        log::info("authplayer: ServerPlayer ctor フックを設置しました ({:p})", target);
        return true;
    }

    namespace {
        // Injecting after world entry means the ServerPlayer ctor already
        // fired and nothing was captured, so give/nbt silently fell back to
        // display-only (observed 2026-12-19 17:40). Recover by scanning the
        // heap for the exact ServerPlayer vtable once; candidates must pass
        // the same structural check as a captured player, plus the exact
        // inventory vtable, and the result is cached in g_authPlayer.
        std::mutex g_authScanMutex;
        std::uint64_t g_authScanLastMs{};

        void* scanAuthoritativePlayer() {
            std::scoped_lock lock(g_authScanMutex);
            if (void* p = g_authPlayer.load(std::memory_order_acquire)) {
                return p;
            }
            const std::uint64_t now = GetTickCount64();
            if (g_authScanLastMs && now - g_authScanLastMs < kScanRetryMs) {
                return nullptr;
            }
            g_authScanLastMs = now;

            const auto& prof = game::P();
            void* vt = game::va(prof.serverPlayerVtable);
            if (!vt) return nullptr;
            mem::installGuard();
            mem::ScanBudget budget;
            budget.maxBytes = 0;
            budget.maxHits = 20000;
            const auto hits = mem::findObjectsWithVtable(
                reinterpret_cast<std::uintptr_t>(vt), budget);
            log::info("authplayer: 捕捉なしのためヒープスキャン (候補 {} 件)",
                      hits.size());

            StackBounds stack{thisStackRegion()};
            void* found = nullptr;
            std::size_t valid = 0;
            for (const auto& h : hits) {
                void* obj = h.object;
                if (!obj || stack.contains(obj)) continue;
                if (obj == instance::localPlayer()) continue;
                if (!validPlayer(obj)) continue;
                // Exact inventory vtable, on top of validPlayer's chain.
                void* proxy = nullptr;
                void* inventory = nullptr;
                const auto* b = static_cast<const std::uint8_t*>(obj);
                if (!mem::safeRead(b + prof.playerInventoryProxy, &proxy,
                                   sizeof(proxy)) ||
                    !proxy ||
                    !mem::safeRead(static_cast<const std::uint8_t*>(proxy) +
                                       prof.proxyInventory,
                                   &inventory, sizeof(inventory)) ||
                    !inventory) {
                    continue;
                }
                void* invVt = nullptr;
                if (!mem::safeRead(inventory, &invVt, sizeof(invVt)) ||
                    invVt != game::va(prof.inventoryVtable)) {
                    continue;
                }
                ++valid;
                log::info("authplayer: スキャン候補 {:p} (検証OK)", obj);
                if (!found) found = obj;
            }
            if (valid != 1) {
                log::warn("authplayer: スキャンで一意に特定できません "
                          "(検証OK {} 件)。ワールドに入り直してください",
                          valid);
                return nullptr;
            }
            g_authPlayer.store(found, std::memory_order_release);
            log::info("authplayer: ServerPlayer をスキャンで特定しました {:p}",
                      found);
            return found;
        }
    } // namespace

    void* authoritativePlayer() {
        if (!authoritativeAvailable()) return nullptr;
        void* p = g_authPlayer.load(std::memory_order_acquire);
        if (!p) p = scanAuthoritativePlayer();
        if (!p) return nullptr;
        const auto& prof = game::P();
        void* vt = nullptr;
        if (!mem::isReadable(p, 0x10) || !mem::safeRead(p, &vt, sizeof(vt)) ||
            vt != game::va(prof.serverPlayerVtable) || !validPlayer(p)) {
            // Freed, reused, or demoted (SimulatedPlayer): forget it.
            log::warn("authplayer: 捕捉済み ServerPlayer {:p} が検証を通らないため破棄します (vt={:p})",
                      p, vt);
            g_authPlayer.store(nullptr, std::memory_order_release);
            return nullptr;
        }
        if (p == instance::localPlayer()) return nullptr;   // display copy
        return p;
    }

    void* authoritativeInventoryItem(int slot) {
        if (slot < 0 || slot > 63) return nullptr;
        void* p = authoritativePlayer();
        if (!p) return nullptr;
        const auto& prof = game::P();
        const auto* b = static_cast<const std::uint8_t*>(p);
        void* proxy = nullptr;
        if (!mem::safeRead(b + prof.playerInventoryProxy, &proxy, sizeof(proxy)) ||
            !proxy) {
            return nullptr;
        }
        void* inventory = nullptr;
        if (!mem::safeRead(static_cast<std::uint8_t*>(proxy) + prof.proxyInventory,
                           &inventory, sizeof(inventory)) ||
            !inventory) {
            return nullptr;
        }
        void* vt = nullptr;
        if (!mem::safeRead(inventory, &vt, sizeof(vt)) ||
            vt != game::va(prof.inventoryVtable)) {
            static bool s_badInventory = false;
            if (!s_badInventory) {
                s_badInventory = true;
                log::warn("authplayer: Inventory vtable が一致しません ({:p}, 期待 {:p})",
                          vt, game::va(prof.inventoryVtable));
            }
            return nullptr;
        }
        void* getItem = nullptr;
        if (!mem::safeRead(static_cast<void**>(vt) + 7, &getItem, sizeof(getItem)) ||
            !getItem || !mem::inMainModule(getItem) || !mem::isExecutable(getItem)) {
            return nullptr;
        }
        auto fn = reinterpret_cast<void* (*)(void*, int)>(getItem);
        void* stack = fn(inventory, slot);
        return (looksLikeItemStack(stack) && !mem::inMainModule(stack)) ? stack
                                                                        : nullptr;
    }

    void* authoritativeSelectedItem() {
        void* p = authoritativePlayer();
        if (!p) return nullptr;
        const auto& prof = game::P();
        void* proxy = nullptr;
        int slot = -1;
        if (!mem::safeRead(static_cast<std::uint8_t*>(p) + prof.playerInventoryProxy,
                           &proxy, sizeof(proxy)) ||
            !proxy) {
            return nullptr;
        }
        if (!mem::safeRead(static_cast<std::uint8_t*>(proxy) + prof.proxySelectedSlot,
                           &slot, sizeof(slot))) {
            return nullptr;
        }
        return authoritativeInventoryItem(slot);
    }

    bool isHeapItemStack(const void* p) {
        return looksLikeItemStack(p) && !mem::inMainModule(p);
    }

    bool worldPosition(float& x, float& y, float& z) {
        // TODO(player-position): the Actor position chain for 1.26.70.3 is not
        // identified yet. Returning false makes the HUD print "--"; guessing an
        // offset here would print wrong coordinates or crash.
        (void)x;
        (void)y;
        (void)z;
        return false;
    }

    std::vector<std::string> armorNames() {
        // TODO(armor-hud): the armour container chain for 1.26.70.3 is not
        // identified yet. The icon path (InventoryItemRenderer) is also unknown.
        // The HUD therefore draws names only once this is filled in; it never
        // loads its own textures.
        return {};
    }

    // ----------------------------------------------------------- inventory
    //
    // The chain is the one verified in offline analysis notes:
    //     LocalPlayer + playerInventoryProxy -> proxy
    //     proxy + proxyInventory              -> Inventory*
    //     Inventory vtable slot 7 (0x38)      -> ItemStack* getItem(Inventory*, int)
    //
    // `getItem` is a GAME virtual call, so this must run on the thread the rest of
    // the give path already uses (the worker). Every step is validated first, the
    // same way `selectedItem()` does.
    namespace {
        // Requires g_mutex (held by the public entry point). Resolves the
        // player on demand: a first `.give` must not fall through to the held
        // stack just because nothing had resolved the player yet -- that is the
        // bug that overwrote the held item on the first give (C-09).
        [[nodiscard]] void* inventoryContainerLocked(void** getItemOut) {
            void* p = resolveLocked();
            if (!p) return nullptr;
            const auto* b = static_cast<const std::uint8_t*>(p);
            void* proxy = nullptr;
            if (!mem::safeRead(b + game::P().playerInventoryProxy, &proxy, sizeof(proxy)) ||
                !proxy) {
                return nullptr;
            }
            std::uint8_t noItem = 0;
            if (!mem::safeRead(static_cast<std::uint8_t*>(proxy) + game::P().proxyHasInventory,
                               &noItem, 1)) {
                return nullptr;
            }
            void* inventory = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(proxy) + game::P().proxyInventory,
                               &inventory, sizeof(inventory)) ||
                !inventory) {
                return nullptr;
            }
            void* vt = nullptr;
            if (!mem::safeRead(inventory, &vt, sizeof(vt)) || !vt || !mem::inMainModule(vt)) {
                return nullptr;
            }
            void* raw = nullptr;
            if (!mem::safeRead(static_cast<void**>(vt) + 7, &raw, sizeof(raw)) || !raw ||
                !mem::inMainModule(raw) || !mem::isExecutable(raw)) {
                return nullptr;
            }
            if (getItemOut) *getItemOut = raw;
            return inventory;
        }
    } // namespace

    void* inventoryItem(int slot) {
        if (slot < 0 || slot > 63) return nullptr;
        std::scoped_lock lock(g_mutex);
        void* getItem = nullptr;
        void* inventory = inventoryContainerLocked(&getItem);
        if (!inventory || !getItem) return nullptr;
        auto fn = reinterpret_cast<void* (*)(void*, int)>(getItem);
        void* stack = fn(inventory, slot);
        return looksLikeItemStack(stack) ? stack : nullptr;
    }

    int findEmptyInventorySlot() {
        std::scoped_lock lock(g_mutex);
        void* getItem = nullptr;
        void* inventory = inventoryContainerLocked(&getItem);
        if (!inventory || !getItem) return -1;
        auto fn = reinterpret_cast<void* (*)(void*, int)>(getItem);
        // Main inventory: 0..35 (9 hotbar + 27 storage). The hotbar comes first so
        // a given item is immediately visible.
        for (int slot = 0; slot < 36; ++slot) {
            void* stack = fn(inventory, slot);
            if (!looksLikeItemStack(stack) || !isHeapItemStack(stack)) continue;
            void* holder = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(stack) + 0x08, &holder,
                               sizeof(holder))) {
                continue;
            }
            void* item = nullptr;
            if (holder && mem::safeRead(holder, &item, sizeof(item)) && item) continue;
            return slot;   // empty (no item in the stack)
        }
        return -1;
    }

    void observeClientInstancePlayer() {
        // Game thread only: instance::localPlayer() calls the CI slot.
        void* fromCi = instance::localPlayer();

        if (!fromCi) {
            // No CI-based player (1.26.63.01, or not in a world yet). The heap
            // scan remains the fallback; log the transition once.
            static bool s_reported = false;
            if (!s_reported) {
                s_reported = true;
                log::info("player: CI slot の LocalPlayer は未取得 "
                          "(ヒープ走査フォールバックを使用)");
            }
            return;
        }

        // No lock: the game thread must never wait for a running scan.
        const std::uint64_t generation =
            g_generation.load(std::memory_order_acquire);
        void* current = g_player.load(std::memory_order_acquire);


        if (fromCi == current) return;

        // Structural proof only: no game virtual is called beyond the CI slot
        // getter that produced this pointer.
        if (!validPlayer(fromCi)) {
            static void* s_lastBad = nullptr;
            if (fromCi != s_lastBad) {
                s_lastBad = fromCi;
                log::warn("player: CI slot の LocalPlayer {:p} を構造検証できません",
                          fromCi);
            }
            return;
        }

        if (current) {
            log::warn("player: CI slot={:p} と走査キャッシュ={:p} が不一致。"
                      "CI slot を採用します", fromCi, current);
        } else {
            log::info("player: CI slot から LocalPlayer={:p} を採用しました", fromCi);
        }
        // A reset between the CI read and this store belongs to the previous
        // world; publishing then would bring the stale object back.
        if (generation != g_generation.load(std::memory_order_acquire)) return;
        g_player.store(fromCi, std::memory_order_release);
    }

} // namespace mc::player
