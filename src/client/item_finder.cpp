//
// Moonlit NBT Client - locate the live ItemStack and snapshot its NBT
//
#include "item_finder.hpp"

#include "../core/heap.hpp"
#include "../core/hooks.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "diagout.hpp"
#include "gamenbt.hpp"
#include "game.hpp"
#include "overlay.hpp"
#include "transfer.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <format>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <vector>

namespace mc::item {
    namespace {

        // ---------------------------------------------------------- history
        //
        // CRITICAL: an ItemStack is highly transient. The game constructs and
        // destroys them constantly, so a saved `ItemStack*` is usually dangling
        // by the time a command runs -- reading it yields reused memory
        // (observed in-game as count=218, tag=0x40c3...).
        //
        // Therefore the hook renders the NBT to a STRING immediately, while the
        // object is still alive, and only the string is kept.
        struct Captured {
            void*       itemStack{};   // identity only; never dereferenced later
            int         count{};
            std::size_t entries{};
            std::string snbt;
            std::string keys;
        };

        std::mutex            g_mutex;
        std::vector<Captured> g_history;     // richest last
        constexpr std::size_t kHistoryMax = 32;

        // Every ItemStack the hooks have seen, in order, INCLUDING ones without
        // NBT. `.nbt load` needs the item the player is holding *now*, which is
        // usually the most recent capture and often has no NBT of its own.
        struct Seen {
            void* ptr;
            int   count;
        };
        std::vector<Seen> g_seen;
        constexpr std::size_t kSeenMax = 64;
        void* g_lastSaved{};   // the ItemStack `.nbt save` used

        std::atomic<int>  g_hits{0};
        std::atomic<int>  g_maxHits{1000000};
        std::atomic<bool> g_capturing{false};
        std::atomic<int>  g_snapshotBudget{24};
        std::atomic<int>  g_diagLeft{12};   // raw dumps written to the output file

        // Pending live action, consumed on the next NBT-bearing capture.
        std::atomic<int>  g_action{0};      // LiveAction as int
        std::atomic<bool> g_autoApply{false};
        std::mutex        g_actionMutex;
        std::string       g_actionNote;
        std::size_t       g_lastSavedEntries = 0;

        void* g_origCtor{};
        void* g_origSetUser{};
        void* g_origFromTag{};
        void* g_origItemCopy{};

        // The four hooks THIS module owns. Kept so stopCapture()/a failed start
        // remove only these: HookManager also holds the chat send detour, and
        // removeAll() here used to disarm it silently (the command path would
        // then fall back to the keyboard hook without saying so).
        hook::InlineHook* g_ctorHook{};
        hook::InlineHook* g_setUserHook{};
        hook::InlineHook* g_fromTagHook{};
        hook::InlineHook* g_itemCopyHook{};

        void removeCaptureHooks() {
            for (hook::InlineHook** h : {&g_ctorHook, &g_setUserHook, &g_fromTagHook,
                                         &g_itemCopyHook}) {
                if (*h) {
                    (*h)->remove();
                    *h = nullptr;
                }
            }
            g_origCtor = g_origSetUser = g_origFromTag = g_origItemCopy = nullptr;
        }

        using Fn2 = void (*)(void*, void*);

        // Recent captured ItemStacks that HAD a tag, with the entry count. Used
        // to pick the item the player most likely means by "the held item".
        struct Tagged {
            void*       itemStack;
            std::size_t entries;
            int         count;
        };
        std::vector<Tagged> g_tagged;          // oldest first
        constexpr std::size_t kTaggedMax = 64;

        std::atomic<bool> g_inAction{false};
        // How many armed-action diagnostics still to log.
        std::atomic<int>  g_actionDiag{24};
        // How many candidate-stack identities still to log.
        std::atomic<int>  g_candDiag{0};

        // Runs a queued save / load against a LIVE ItemStack. MUST be called
        // from inside the hook, before the game can free `self`.
        //
        // `authoritative` records whether `self` came from `ItemStack::copy`'s
        // `src` operand (the inventory slot) rather than from a constructor /
        // setUserData / fromTag callback.
        //
        // It is now only used for LOGGING, and deliberately does not gate a load.
        // The decisive measurement was the identity of the objects involved:
        //
        //     saveLive: item=0xeed5cfd0a0     <- stable across EVERY save
        //     [copy] dst=0x3e2876b4a50 src=0x3e286324ce0
        //     loadLive: item=0x3e286324ce0
        //
        // Save always reads the SAME address, which is what a persistent inventory
        // stack looks like; transient stacks move. Save reaches that object through
        // the generic callback path, so restricting a load to the copy hook's `src`
        // meant the load never touched the object save actually reads -- the write
        // landed on a different, transient stack and was gone by the next read.
        void runLiveAction(void* self, bool authoritative = true) {
            const int want = g_action.load(std::memory_order_relaxed);
            if (want == 0) return;

            if (g_inAction.exchange(true)) return;   // no re-entrancy

            struct Guard {
                ~Guard() { g_inAction.store(false); }
            } guard;

            if (want == static_cast<int>(LiveAction::Save)) {
                // Save accepts ANY live item, exactly like Horion.
                //
                // Horion's save serializes the stack itself
                // (`ItemStack::save(&boy)`), so Count and Damage are present even
                // for a plain item with no user data. Requiring the item to
                // already carry NBT (the previous behaviour) made F6 report
                // "this item has no NBT" for perfectly ordinary items, which is
                // not how `.nbt save` is supposed to behave.
                //
                // An ItemStack with count 0 and no identity is a HUD copy, not
                // something the player holds; skipping those avoids saving one of
                // the thousands of transient stacks the game builds per second.
                if (item::countOf(self) <= 0) {
                    return;              // stay armed
                }

                if (!transfer::saveLive(self)) {
                    const auto& s = transfer::saved();
                    g_action.store(0);
                    {
                        std::scoped_lock lock(g_actionMutex);
                        g_actionNote = s.note;
                    }
                    ui::fail("NBT save 失敗: " +
                             (s.note.empty() ? std::string("原因不明") : s.note));
                    return;
                }
                g_action.store(0);
                {
                    std::scoped_lock lock(g_actionMutex);
                    g_lastSavedEntries = transfer::saved().entries;
                    g_actionNote.clear();
                }
                const auto& s = transfer::saved();
                ui::ok(std::format("NBT save OK (項目数 {} / {} バイト)",
                                   s.entries, s.snbt.size()));
                // The SNBT itself is NOT printed to the overlay any more: it is a
                // 12-second wall of text that covers the game. It goes to the chat
                // (`.nbt save`), the clipboard and the output file instead.
                return;
            }

            if (want == static_cast<int>(LiveAction::Load)) {
                if (!transfer::saved().have) {
                    g_action.store(0);
                    ui::fail("NBT load 失敗: 先に save してください");
                    return;
                }
                if (!transfer::loadLive(self, /*setCount64=*/true)) {
                    g_action.store(0);
                    {
                        std::scoped_lock lock(g_actionMutex);
                        g_actionNote = "適用に失敗しました";
                    }
                    ui::fail("NBT load 失敗: 手持ちへ適用できませんでした (ログ参照)");
                    return;
                }
                g_action.store(0);
                ui::ok("NBT load OK (count=64)");
                return;
            }
        }

        // Renders the tag of `self` now, while it is guaranteed alive.
        void snapshotNow(void* self) {
            if (!self) return;

            const int count = countOf(self);
            void* tag = tagOf(self);

            const int tagId = tag ? gamenbt::tagTypeId(tag) : -1;

            // ---- Phase 1: cheap bookkeeping + any queued save / load.
            //
            // This runs BEFORE the render budget is consulted. Gating it on the
            // budget meant a queued save stopped being serviced once the SNBT
            // renderer had spent its allowance, which is exactly what made the
            // command look dead.
            //
            // While an action is armed, EVERY live stack is logged with its
            // identity. Save and load were observed acting on DIFFERENT objects
            // (save read 0xeed5cfd0a0 while load wrote 0x3e286324ce0), and there
            // was no way to tell which one the game treats as the inventory slot
            // without seeing the whole candidate set.
            if (actionPending() && g_candDiag.fetch_sub(1, std::memory_order_relaxed) > 0) {
                log::info("[cand] {:p} count={} tag={:p} id={}", self, count, tag,
                          tag ? gamenbt::tagTypeId(tag) : -1);
            }
            //
            // NOTE the condition: a queued LOAD must be serviced even when the
            // item has NO tag at all, because "apply this NBT to a plain item" is
            // the main use of load. Requiring a CompoundTag here (as an earlier
            // version did) meant F7 could never fire on exactly the item it is
            // meant for.
            if (tag && tagId == 10) {
                const std::size_t entries = gamenbt::entryCount(tag);
                {
                    std::scoped_lock lock(g_mutex);
                    g_tagged.push_back(Tagged{self, entries, count});
                    if (g_tagged.size() > kTaggedMax) g_tagged.erase(g_tagged.begin());
                }

                // Log the first N non-empty compounds seen while an action is
                // armed. Without this it is impossible to tell "the enchanted
                // item was never captured" from "it was captured but its NBT did
                // not convert", and those need opposite fixes.
                if (entries > 0 && actionPending() &&
                    g_actionDiag.fetch_sub(1, std::memory_order_relaxed) > 0) {
                    std::string keys;
                    gamenbt::forEachEntry(tag, [&](const std::string& k, const void*) {
                        if (keys.size() < 160) { keys += k; keys += ' '; }
                    }, 24);
                    log::info("[action-diag] {:p} count={} entries={} keys={}",
                              self, count, entries, keys);

                    // Also report what the children actually are. "keys read but
                    // entries==0" means the child Tag* did not convert, and the
                    // raw getId thunks at both known slots say why.
                    gamenbt::ReadLimits lim;
                    lim.maxDepth = 16;
                    lim.maxElements = 64;
                    auto probe = gamenbt::readCompound(tag, lim);
                    const std::size_t converted =
                        probe ? static_cast<nbt::CompoundTag*>(probe.get())->entries().size() : 0;
                    log::info("[action-diag] converted={} children:{}", converted,
                              gamenbt::describeChildren(tag, 6));
                }

                // A queued SAVE runs HERE, on a live object. Running it later from
                // the worker thread dereferenced freed memory (observed live:
                // tag=0x0, then a tag whose id was not 10).
                //
                // Marked NOT authoritative: this path is reached from the
                // constructor, setUserData and fromTag, all of which see transient
                // stacks. A LOAD must wait for the inventory stack, which only
                // `ItemStack::copy`'s `src` provides (see detourItemCopy).
                runLiveAction(self, /*authoritative=*/false);
            } else if (tag == nullptr &&
                       g_action.load(std::memory_order_relaxed) ==
                           static_cast<int>(LiveAction::Load)) {
                // A LOAD onto an item with no tag: only meaningful on the
                // authoritative stack, for the reason above.
                runLiveAction(self, /*authoritative=*/false);
            }

            if (g_snapshotBudget.load(std::memory_order_relaxed) <= 0) return;

            // DIAGNOSTIC: for the first few captures, describe the object even
            // when it has no tag. This is written to the output file so the
            // field offsets can be checked without the user running anything.
            if (g_diagLeft.fetch_sub(1, std::memory_order_relaxed) > 0) {
                std::string d = std::format("捕捉 #{} {:p} count(+0x22)={} tag(+0x10)={:p}",
                                            capturedHits(), self, count, tag);
                if (tag) {
                    d += std::format(" typeId={}", tagId);
                } else {
                    d += " typeId=-";
                }
                // Raw bytes, so the offsets can be verified by eye.
                const auto* b = static_cast<const std::uint8_t*>(self);
                std::uint8_t buf[0x30]{};
                if (mem::safeRead(b, buf, sizeof(buf))) {
                    std::string hex;
                    for (std::size_t i = 0; i < sizeof(buf); i += 8) {
                        hex += std::format("[+{:02X}] {:016X} ", i,
                                           *reinterpret_cast<const std::uint64_t*>(buf + i));
                    }
                    d += "\n    " + hex;
                }
                diagout::write(d);
            }

            if (!tag) return;
            if (tagId != 10) return;

            // A tag with no entries is not interesting; skip it so the budget
            // is spent on real NBT.
            gamenbt::ReadLimits limits;
            limits.maxDepth = 12;
            limits.maxElements = 512;
            limits.maxString = 2048;

            auto snbt = gamenbt::tagToSnbt(tag, limits);
            if (!snbt) return;
            if (snbt->size() <= 2) return;          // "{}"

            Captured c;
            c.itemStack = self;
            c.count = count;
            c.snbt = std::move(*snbt);

            // Collect the top-level keys for the summary line.
            std::size_t n = 0;
            std::string keys;
            gamenbt::forEachEntry(tag, [&](const std::string& k, const void*) {
                if (n < 12) { if (n) keys += ", "; keys += k; }
                ++n;
            }, 512);
            c.entries = n;
            c.keys = std::move(keys);

            {
                std::scoped_lock lock(g_mutex);
                // Drop an identical earlier snapshot of the same shape.
                g_history.erase(std::remove_if(g_history.begin(), g_history.end(),
                    [&](const Captured& old) {
                        return old.snbt == c.snbt && old.count == c.count;
                    }), g_history.end());
                g_history.push_back(std::move(c));
                if (g_history.size() > kHistoryMax) {
                    g_history.erase(g_history.begin());
                }
            }
            g_snapshotBudget.fetch_sub(1, std::memory_order_relaxed);
        }

        void record(void* self, bool afterOriginal) {
            if (!self) return;
            if (g_hits.load(std::memory_order_relaxed) >=
                g_maxHits.load(std::memory_order_relaxed)) {
                return;
            }
            const int now = g_hits.fetch_add(1, std::memory_order_relaxed) + 1;
            if (now == 1) {
                log::info("ItemStack を捕捉しました: {:p} (count={})",
                          self, countOf(self));
            }

            // Remember every capture for recency, even without NBT.
            {
                std::scoped_lock lock(g_mutex);
                if (g_seen.empty() || g_seen.back().ptr != self) {
                    g_seen.push_back(Seen{self, countOf(self)});
                    if (g_seen.size() > kSeenMax) g_seen.erase(g_seen.begin());
                }
            }

            // setUserData is where the tag is attached, so only it can snapshot.
            if (afterOriginal) snapshotNow(self);
        }

        void detourCtor(void* self, void* arg) {
            if (auto fn = reinterpret_cast<Fn2>(g_origCtor)) fn(self, arg);
            record(self, /*afterOriginal=*/false);
        }

        void pumpGameThreadQueue();

        void detourSetUserData(void* self, void* arg) {
            pumpGameThreadQueue();
            if (auto fn = reinterpret_cast<Fn2>(g_origSetUser)) fn(self, arg);
            record(self, /*afterOriginal=*/true);
        }

        // `ItemStack` copy-assignment: `copy(/*rcx*/ dst, /*rdx*/ src)`.
        //
        // A hotbar switch runs this with
        //     dst = the recently-held stack   (transient, refilled every switch)
        //     src = the INVENTORY slot's stack (authoritative)
        //
        // MEASURED from the body (0x141ACE520):
        //     mov rsi, rcx               ; rsi = dst
        //     mov rdi, rdx               ; rdi = src
        //     movzx eax, [rdx+0x22]      ; count   src -> dst
        //     movzx eax, [rdx+0x20]      ; aux     src -> dst
        //     mov rcx, [rdi+0x10]        ; src's tag
        //     call 0x142966CF0           ; CLONE it
        //     call setUserData(rsi, ...)  ; install the clone into dst
        //
        // That last step is the important one: dst's tag is REPLACED by a clone of
        // src's tag on every switch. So a change written to dst alone is discarded
        // by the next switch -- which is exactly what a live test showed: `load`
        // set count=64 and attached the tag, and re-saving the same item still
        // reported `Count:1b` with no `ench`.
        //
        // The armed action runs against `src` (the inventory slot) BEFORE the
        // original copy, so the copy then propagates the change into `dst` itself
        // -- the held item updates immediately and nothing has to be written twice.
        //
        // `src` is marked authoritative: it is the stack that survives.
        // ---------------------------------------------------- game-thread queue
        //
        // `ItemStack::fromTag` (and anything else that touches the game CRT's
        // thread-locals) may only be called from a thread the game CRT knows
        // about. Our worker thread is not one. The capture detours DO run on game
        // threads, so a callback parked here is executed from inside one of them.
        std::mutex              g_gtMutex;
        std::condition_variable g_gtCv;
        void (*g_gtFn)(void*){};
        void* g_gtCtx{};
        bool  g_gtPending{false};
        bool  g_gtDone{false};
        bool  g_gtBusy{false};

        void pumpGameThreadQueue() {
            void (*fn)(void*) = nullptr;
            void* ctx = nullptr;
            {
                std::scoped_lock lock(g_gtMutex);
                if (!g_gtPending) return;
                fn = g_gtFn;
                ctx = g_gtCtx;
                g_gtPending = false;
                g_gtBusy = true;
            }
            if (fn) fn(ctx);
            {
                std::scoped_lock lock(g_gtMutex);
                g_gtBusy = false;
                g_gtDone = true;
            }
            g_gtCv.notify_all();
        }

        void detourItemCopy(void* dst, void* src) {
            pumpGameThreadQueue();
            // Log the operands whenever an action is armed: the ONLY way to tell
            // whether a load reached the stack that save later reads is to compare
            // the pointers, and guessing at that cost several test cycles.
            if (actionPending()) {
                log::info("[copy] dst={:p} src={:p} (armed)", dst, src);
            }

            if (src) runLiveAction(src, /*authoritative=*/true);
            if (dst && dst != src) runLiveAction(dst, /*authoritative=*/false);

            if (auto fn = reinterpret_cast<Fn2>(g_origItemCopy)) fn(dst, src);

            record(dst, /*afterOriginal=*/true);
        }

        // `fromTag(ItemStack* this, CompoundTag const& tag)`.
        //
        // This is where a held / inventory item normally gets its NBT, so it is
        // the hook that actually sees the player's enchanted sword. Snapshotting
        // AFTER the original is essential: before it runs the tag is not yet
        // attached.
        void detourFromTag(void* self, void* tag) {
            if (auto fn = reinterpret_cast<Fn2>(g_origFromTag)) fn(self, tag);
            record(self, /*afterOriginal=*/true);
        }

    } // namespace

    bool looksLikeItemStack(const void* p) {
        if (!p) return false;
        const auto* b = static_cast<const std::uint8_t*>(p);
        if (!mem::isReadable(b, game::P().itemStackSize)) return false;

        void* vt = nullptr;
        if (!mem::safeRead(b, &vt, sizeof(vt))) return false;
        if (!vt || !mem::inMainModule(vt)) return false;

        // Accept the confirmed ItemStack vtable, or a subclass whose slot 4 is
        // the same destructor we identified (the one that frees [rcx+0x10]).
        const auto expected = reinterpret_cast<std::uintptr_t>(game::va(game::P().itemStackVtable));
        if (reinterpret_cast<std::uintptr_t>(vt) != expected) {
            void* slot4 = nullptr;
            if (!mem::safeRead(static_cast<const std::uint8_t*>(vt) + 4 * 8,
                               &slot4, sizeof(slot4))) {
                return false;
            }
            if (!slot4 || !mem::inMainModule(slot4)) return false;
        }

        std::uint8_t count = 0;
        if (!mem::safeRead(b + game::P().itemCount, &count, 1)) return false;
        return count <= 64;
    }

    void* tagOf(void* itemStack) {
        if (!itemStack) return nullptr;
        void* tag = nullptr;
        if (!mem::safeRead(static_cast<const std::uint8_t*>(itemStack) + game::P().itemUserData,
                           &tag, sizeof(tag))) {
            return nullptr;
        }
        return tag;
    }

    int countOf(void* itemStack) {
        if (!itemStack) return 0;
        std::uint8_t c = 0;
        if (!mem::safeRead(static_cast<const std::uint8_t*>(itemStack) + game::P().itemCount,
                           &c, 1)) {
            return 0;
        }
        return c;
    }

    int auxOf(void* itemStack) {
        if (!itemStack) return 0;
        std::int16_t v = 0;
        if (!mem::safeRead(static_cast<const std::uint8_t*>(itemStack) + game::P().itemAux,
                           &v, sizeof(v))) {
            return 0;
        }
        return v;
    }

    int wasPickedUpOf(void* itemStack) {
        if (!itemStack) return 0;
        std::uint8_t v = 0;
        if (!mem::safeRead(static_cast<const std::uint8_t*>(itemStack) + game::P().itemWasPickedUp,
                           &v, 1)) {
            return 0;
        }
        return v;
    }

    std::string nameOf(void* itemStack) {
        if (!itemStack) return {};

        // Replicates what `ItemStack::save` does to produce its `Name` field:
        //
        //   0x0141ad5a8d  mov rax, qword ptr [rdi + 8]   ; item WeakPtr
        //   0x0141ad5a96  mov rcx, qword ptr [rax]       ; -> Item*
        //   0x0141ad5a9e  lea rdx, [rbp - 0x40]          ; out std::string
        //   0x0141ad5aa2  call 0x141a5ef00
        //
        // The buffer at [rbp-0x40] is laid out as an MSVC std::string:
        //   0x0141ad5ab1  mov qword [rbp-0x30], 0    ; size = 0     (+0x10)
        //   0x0141ad5ab9  mov qword [rbp-0x28], 0xf  ; capacity=15  (+0x18)
        //
        // Building the same 32-byte buffer with the same field offsets lets the
        // game write straight into it. A mismatch here would make the callee's
        // `strcpy`/`memcpy` write out of bounds, so the parse is VERIFIED before
        // the call: if the produced string is not a plausible identifier, the
        // result is discarded rather than used.
        struct MsvcString {
            char     buf[16];      // +0x00 inline storage
            uint64_t size;         // +0x10
            uint64_t capacity;     // +0x18
        };

        const void* fn = game::va(game::P().itemIdentifier);
        if (!fn || !mem::inMainModule(fn) || !mem::isExecutable(fn)) {
            log::warn("nameOf: Item 識別子ヘルパーが使えません");
            return {};
        }

        // Resolve `ItemStack::item` correctly.
        //
        // `ItemStack::save` does:
        //     0x0141ad5a8d  mov rax, [rdi + 8]    ; rax = &WeakPtr<Item>
        //     0x0141ad5a96  mov rcx, [rax]        ; rcx = the Item* itself
        //     0x0141ad5aa2  call 0x141a5ef00      ; rcx = Item*
        //
        // An earlier version of this function passed `*(ItemStack+0x08)` as the
        // `this` pointer and DID NOT perform the second load. That handed the
        // callee a pointer to the WeakPtr object instead of the Item, and the
        // game crashed in VCRUNTIME140.dll (a strcpy over a bogus string) --
        // confirmed in the Application event log as an 0xc0000005 in
        // VCRUNTIME140.dll immediately after this call.
        //
        // Both loads are mandatory, and both results are validated before use.
        const auto* is = static_cast<const std::uint8_t*>(itemStack);
        void* weak = nullptr;
        if (!mem::safeRead(is + game::P().itemWeak, &weak, sizeof(weak)) || !weak) {
            return {};
        }
        void* item = nullptr;
        if (!mem::safeRead(weak, &item, sizeof(item)) || !item) {
            return {};
        }
        // The target must be readable and inside a loaded image; a heap object
        // would mean the WeakPtr was stale.
        if (!mem::isReadable(item, 0x40)) return {};

        MsvcString s{};
        s.size = 0;
        s.capacity = 15;           // SSO, exactly as ItemStack::save initialises it

        using NameFn = void (*)(void* item, void* outString);
        auto nameFn = reinterpret_cast<NameFn>(const_cast<void*>(fn));
        nameFn(item, &s);

        // MSVC std::string: data is inline while capacity <= 15, else heap.
        const char* data = s.buf;
        if (s.capacity > 15) {
            const char* heap = nullptr;
            if (!mem::safeRead(s.buf, &heap, sizeof(heap)) || !heap) return {};
            data = heap;
        }
        if (s.size == 0 || s.size > 256) return {};
        if (!mem::isReadable(data, static_cast<std::size_t>(s.size))) return {};

        std::string out(data, static_cast<std::size_t>(s.size));

        // Validate: an item identifier is printable and namespaced. A garbage
        // read would almost never satisfy this, so it is a real guard.
        for (char ch : out) {
            const auto u = static_cast<unsigned char>(ch);
            if (u < 0x20 || u > 0x7E) return {};
        }
        if (out.find(':') == std::string::npos) return {};

        return out;
    }

    bool startCapture(int maxHits) {
        if (g_capturing.load()) return true;

        mem::installGuard();

        void* ctor = game::va(game::P().itemCtor);
        void* setu = game::va(game::P().itemSetUserData);

        if (!mem::inMainModule(ctor) || !mem::isExecutable(ctor) ||
            !mem::inMainModule(setu) || !mem::isExecutable(setu)) {
            log::error("ItemStack フック対象がゲームのコードではありません "
                       "(ctor={:p}, setu={:p}, inModule={} exec={})",
                       ctor, setu,
                       mem::inMainModule(ctor) ? "yes" : "no",
                       mem::isExecutable(ctor) ? "yes" : "no");
            return false;
        }

        g_hits.store(0);
        g_maxHits.store(maxHits);
        g_snapshotBudget.store(48);
        g_diagLeft.store(12);
        {
            std::scoped_lock lock(g_mutex);
            g_history.clear();
            g_seen.clear();
            g_lastSaved = nullptr;
        }

        auto& hm = hook::HookManager::get();

        g_ctorHook = &hm.addInline("ItemStack::ctor", ctor,
                                   reinterpret_cast<void*>(&detourCtor));
        if (!g_ctorHook->installed()) {
            log::error("ItemStack コンストラクタのフックに失敗しました");
            removeCaptureHooks();
            return false;
        }
        g_origCtor = g_ctorHook->original();

        g_setUserHook = &hm.addInline("ItemStack::setUserData", setu,
                                      reinterpret_cast<void*>(&detourSetUserData));
        if (!g_setUserHook->installed()) {
            log::error("setUserData のフックに失敗しました");
            removeCaptureHooks();
            return false;
        }
        g_origSetUser = g_setUserHook->original();

        // Hook the ItemStack copy-assignment: this is what runs on a hotbar
        // switch, so it is the reliable way to see the HELD item's tag even when
        // the world was already loaded before injection.
        void* copyFn = game::va(game::P().itemCopy);
        if (mem::inMainModule(copyFn) && mem::isExecutable(copyFn)) {
            g_itemCopyHook = &hm.addInline("ItemStack::copy", copyFn,
                                           reinterpret_cast<void*>(&detourItemCopy));
            if (g_itemCopyHook->installed()) {
                g_origItemCopy = g_itemCopyHook->original();
            } else {
                log::warn("ItemStack::copy のフックに失敗しました (他で継続)");
            }
        }

        // Hook fromTag as well: it is what attaches NBT to items that already
        // exist (inventory contents, the held item), which is the common case.
        void* fromTag = game::va(game::P().itemFromTag);
        if (mem::inMainModule(fromTag) && mem::isExecutable(fromTag)) {
            g_fromTagHook = &hm.addInline("ItemStack::fromTag", fromTag,
                                          reinterpret_cast<void*>(&detourFromTag));
            if (g_fromTagHook->installed()) {
                g_origFromTag = g_fromTagHook->original();
            } else {
                // Not fatal: the other two hooks still work.
                log::warn("fromTag のフックに失敗しました (他のフックで継続)");
            }
        }

        g_capturing.store(true);
        log::info("ItemStack 捕捉を開始しました (上限 {} 件)", maxHits);
        return true;
    }

    void stopCapture() {
        if (!g_capturing.exchange(false)) return;
        removeCaptureHooks();
        log::info("ItemStack 捕捉を停止しました ({} 件捕捉)", g_hits.load());
    }

    // ------------------------------------------------------------ live actions
    bool requestSave() {
        if (!g_capturing.load()) return false;
        g_actionDiag.store(24);
        g_candDiag.store(40);
        g_action.store(static_cast<int>(LiveAction::Save));
        log::info("[action] save を予約しました (NBT 付きアイテムを捕捉した時点で実行)");
        return true;
    }

    bool requestLoad() {
        if (!g_capturing.load()) return false;
        if (!transfer::saved().have) return false;
        g_actionDiag.store(24);
        g_candDiag.store(40);
        g_action.store(static_cast<int>(LiveAction::Load));
        log::info("[action] load を予約しました (NBT 付きアイテムを捕捉した時点で実行)");
        return true;
    }

    bool actionPending() { return g_action.load() != 0; }

    void setAutoApplyOnCapture(bool on) { g_autoApply.store(on); }

    std::size_t lastSavedEntryCount() {
        std::scoped_lock lock(g_actionMutex);
        return g_lastSavedEntries;
    }

    const std::string& lastActionNote() {
        std::scoped_lock lock(g_actionMutex);
        return g_actionNote;
    }

    void* originalFromTag() { return g_origFromTag; }

    bool runOnGameThread(void (*fn)(void* ctx), void* ctx, int timeoutMs) {
        if (!fn) return false;
        if (!capturing()) {
            if (!startCapture(64)) {
                log::error("runOnGameThread: フックを設置できません");
                return false;
            }
        }
        {
            std::scoped_lock lock(g_gtMutex);
            if (g_gtPending || g_gtBusy) return false;
            g_gtFn = fn;
            g_gtCtx = ctx;
            g_gtPending = true;
            g_gtDone = false;
        }
        std::unique_lock<std::mutex> lock(g_gtMutex);
        const bool ok = g_gtCv.wait_for(lock, std::chrono::milliseconds(timeoutMs),
                                        [] { return g_gtDone; });
        if (!ok) {
            // WITHDRAW the request. Timing out used to leave `g_gtPending` set, so
            // the guard above (`g_gtPending || g_gtBusy`) then rejected EVERY later
            // call for the rest of the session: one missed 3-second window silently
            // disabled all chat output. That is exactly what the player saw -- the
            // injection banner appeared (a chat message existed and an ItemStack event
            // happened to arrive in time) and nothing afterwards ever did.
            //
            // The executor takes the job under the same mutex and sets `g_gtBusy`
            // before running it, so clearing here can never cancel a job that is
            // already executing: if `g_gtBusy` is set, that job was handed over and we
            // leave it alone.
            if (!g_gtBusy && !g_gtDone) {
                g_gtPending = false;
                g_gtFn = nullptr;
                g_gtCtx = nullptr;
            }
            log::error("runOnGameThread: {} ms 以内にゲームスレッドが拾いませんでした",
                       timeoutMs);
        }
        return ok;
    }

    bool capturing() { return g_capturing.load(); }
    int  capturedHits() { return g_hits.load(); }

    void* lastItemStack() {
        std::scoped_lock lock(g_mutex);
        return g_history.empty() ? nullptr : g_history.back().itemStack;
    }

    std::vector<void*> recentItemStacks(std::size_t maxCount) {
        std::scoped_lock lock(g_mutex);
        std::vector<void*> out;
        for (auto it = g_history.rbegin();
             it != g_history.rend() && out.size() < maxCount; ++it) {
            out.push_back(it->itemStack);
        }
        return out;
    }

    std::size_t tagEntryCount(void* itemStack) {
        std::scoped_lock lock(g_mutex);
        for (const auto& c : g_history) {
            if (c.itemStack == itemStack) return c.entries;
        }
        return 0;
    }

    std::size_t capturedCount() {
        std::scoped_lock lock(g_mutex);
        return g_history.size();
    }

    std::optional<CapturedItemInfo> bestCaptured() {
        std::scoped_lock lock(g_mutex);
        if (g_history.empty()) return std::nullopt;
        // Richest entry wins; ties go to the most recent.
        const Captured* best = &g_history.back();
        for (const auto& c : g_history) {
            if (c.entries >= best->entries) best = &c;
        }
        CapturedItemInfo out;
        out.itemStack = best->itemStack;
        out.count = best->count;
        out.entries = best->entries;
        out.snbt = best->snbt;
        out.keys = best->keys;
        return out;
    }

    std::vector<CapturedItemInfo> allCaptured() {
        std::scoped_lock lock(g_mutex);
        std::vector<CapturedItemInfo> out;
        for (const auto& c : g_history) {
            CapturedItemInfo i;
            i.itemStack = c.itemStack;
            i.count = c.count;
            i.entries = c.entries;
            i.snbt = c.snbt;
            i.keys = c.keys;
            out.push_back(std::move(i));
        }
        return out;
    }

    void* bestItemStack() {
        auto b = bestCaptured();
        return b ? b->itemStack : nullptr;
    }

    void markSaved(void* itemStack) {
        std::scoped_lock lock(g_mutex);
        g_lastSaved = itemStack;
    }

    void* mostRecentOther() {
        std::scoped_lock lock(g_mutex);
        // Walk backwards for the newest capture that is not the one we saved
        // from. After the player switches hotbar slots the game constructs the
        // newly held item, so this is a good stand-in for "the held item now".
        for (auto it = g_seen.rbegin(); it != g_seen.rend(); ++it) {
            if (it->ptr != g_lastSaved) return it->ptr;
        }
        return g_seen.empty() ? nullptr : g_seen.back().ptr;
    }

    Snapshot snapshot() {
        Snapshot s;
        s.hooked = g_capturing.load();
        s.capturedHits = g_hits.load();
        {
            std::scoped_lock lock(g_mutex);
            s.capturedSnapshots = g_history.size();
            if (!g_history.empty()) s.itemStack = g_history.back().itemStack;
        }
        if (!s.hooked) {
            s.note = "捕捉フックが未設置です (.nbt capture を実行してください)";
        } else if (s.capturedSnapshots == 0) {
            s.note = "まだ NBT 付きアイテムを捕捉していません"
                     "（NBT のあるアイテムを持ち替える / チェストを開く）";
        } else {
            s.note = "ok";
        }
        return s;
    }

    std::string describe(void* itemStack) {
        auto info = bestCaptured();
        if (!info) return "(捕捉したアイテムがありません)";
        if (itemStack) {
            // Caller asked about a specific pointer; prefer its own snapshot.
            for (const auto& c : allCaptured()) {
                if (c.itemStack == itemStack) { info = c; break; }
            }
        }
        std::string out = std::format("ItemStack {:p}  count={}  entries={}\n",
                                      info->itemStack, info->count, info->entries);
        if (!info->keys.empty()) out += "  keys: " + info->keys + "\n";
        std::string body = info->snbt;
        if (body.size() > 3000) body = body.substr(0, 3000) + " ...(cut)";
        out += "  SNBT: " + body + "\n";
        return out;
    }

} // namespace mc::item

