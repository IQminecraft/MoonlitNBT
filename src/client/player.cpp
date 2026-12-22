//
// Moonlit NBT Client - the authoritative held ItemStack (see player.hpp)
//
#include "player.hpp"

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
        // g_mutex only serialises cache validation / inventory reads.
        // No heap scan exists any more (v1.1.0): resolution is the CI slot
        // for LocalPlayer and ctor/event capture for ServerPlayer.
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

        // Bumped by reset(). A CI read that started before the reset must
        // not publish afterwards: that would resurrect the player of the
        // previous world right after the caches were dropped.
        std::atomic<std::uint64_t> g_generation{0};
        std::mutex g_mutex;
        bool       g_checked{false};
        bool       g_ok{false};

        // Calls a virtual on an object. `slot` is in qwords.
        using GetItemFn = void* (*)(void* self);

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
        // vtable must hold a real function inside the module. An unexpected
        // build is refused instead of calling a garbage address.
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

        // Runtime addresses of every known LocalPlayer vtable (base+RVA;
        // the profile stores file VAs, which no live object ever holds).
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
        // This is deliberately checked BEFORE any virtual call.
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

        // The CI-fed cache only. There is no heap-scan fallback: when the
        // ClientInstance slot has not published a player (menu, or a build
        // without a pinned CI vtable such as 1.26.63.01) resolution fails
        // fast instead of walking ~2.2 GB. Runs with g_mutex held; the
        // cached pointer itself is atomic so the game thread never waits.
        void* resolveLocked() {
            if (!g_checked) {
                g_ok = verifyChain();
                g_checked = true;
            }
            if (!g_ok) return nullptr;

            void* cached = g_player.load(std::memory_order_acquire);
            if (!cached) return nullptr;
            void* proxy = nullptr;
            void* inventory = nullptr;
            int slot = -1;
            std::string why;
            if (looksLikePlayer(cached, knownVtables(), &why, &proxy,
                                &inventory, &slot)) {
                return cached;
            }
            log::info("player: 保持していた LocalPlayer {:p} が無効になりました ({})",
                      cached, why);
            g_player.store(nullptr, std::memory_order_release);
            return nullptr;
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
        // switch.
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

    void observeAuthoritativeCandidate(void* candidate,
                                       const char* source) {
        if (!candidate || !authoritativeAvailable()) return;
        if (candidate == g_authPlayer.load(std::memory_order_acquire))
            return;
        if (candidate == instance::localPlayer()) return;
        const auto& prof = game::P();
        void* vt = nullptr;
        if (!mem::isReadable(candidate, 0x10) ||
            !mem::safeRead(candidate, &vt, sizeof(vt)) ||
            vt != game::va(prof.serverPlayerVtable)) {
            return;  // client-side player or something else: not ours
        }
        if (!validPlayer(candidate)) return;
        // Exact inventory vtable, on top of validPlayer's chain (the same
        // proof the old heap scan required of its unique candidate).
        void* proxy = nullptr;
        void* inventory = nullptr;
        const auto* b = static_cast<const std::uint8_t*>(candidate);
        if (!mem::safeRead(b + prof.playerInventoryProxy, &proxy,
                           sizeof(proxy)) ||
            !proxy ||
            !mem::safeRead(static_cast<const std::uint8_t*>(proxy) +
                               prof.proxyInventory,
                           &inventory, sizeof(inventory)) ||
            !inventory) {
            return;
        }
        void* invVt = nullptr;
        if (!mem::safeRead(inventory, &invVt, sizeof(invVt)) ||
            invVt != game::va(prof.inventoryVtable)) {
            return;
        }
        void* previous =
            g_authPlayer.exchange(candidate, std::memory_order_acq_rel);
        if (previous != candidate) {
            log::info("authplayer: ServerPlayer を捕捉しました {:p} ({})",
                      candidate, source ? source : "event");
        }
    }

    void observeAuthoritativeGameMode(void* gameMode,
                                      const char* source) {
        if (!gameMode) return;
        // GameMode+0x08 is the owning Player (the GameMode::attack
        // signature itself dereferences [rcx+8] then [rax+0x200]=Level).
        // Client GameModes yield the LocalPlayer, which the candidate
        // check rejects by vtable; server GameModes yield ServerPlayer.
        void* player = nullptr;
        if (!mem::safeRead(static_cast<const std::uint8_t*>(gameMode) + 8,
                           &player, sizeof(player)) ||
            !player) {
            return;
        }
        observeAuthoritativeCandidate(player, source);
    }

    void* authoritativePlayer() {
        if (!authoritativeAvailable()) return nullptr;
        void* p = g_authPlayer.load(std::memory_order_acquire);
        if (!p) {
            // No scan fallback (v1.1.0). Capture happens at the ctor
            // (inject before world entry) or on the first server-side
            // GameMode/dispatch event after entry (block placement,
            // entity attack/interact). Log the guidance at most once
            // per 30 s so per-frame callers cannot flood the log.
            static std::atomic<std::uint64_t> s_lastLogMs{0};
            const std::uint64_t now = GetTickCount64();
            std::uint64_t last = s_lastLogMs.load(std::memory_order_relaxed);
            if (now - last >= 30000 &&
                s_lastLogMs.compare_exchange_strong(
                    last, now, std::memory_order_relaxed)) {
                log::warn("authplayer: ServerPlayer 未捕捉です。ブロック設置/"
                          "エンティティ攻撃・右クリックで捕捉します"
                          "（入場前に注入すれば即時）");
            }
            return nullptr;
        }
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
            // No CI-based player (1.26.63.01, or not in a world yet).
            // There is no scan fallback; log the transition once.
            static bool s_reported = false;
            if (!s_reported) {
                s_reported = true;
                log::info("player: CI slot の LocalPlayer は未取得 "
                          "(走査フォールバックはありません)");
            }
            return;
        }

        // No lock: the game thread must not wait on the worker.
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
            log::warn("player: CI slot={:p} と保持中={:p} が不一致。"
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
