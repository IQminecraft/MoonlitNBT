//
// Moonlit NBT Client - enumerate the game's item registry (see itemreg.hpp)
//
#include "itemreg.hpp"

#include "../core/heap.hpp"
#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "game.hpp"
#include "gamenbt.hpp"
#include "item_finder.hpp"

#include <algorithm>
#include <atomic>
#include <mutex>

namespace mc::itemreg {
    namespace {

        std::mutex   g_mutex;
        void*        g_registry{};
        std::atomic<const char*> g_resolution{"none"};
        std::atomic<std::size_t> g_lastCount{0};

        // One-shot diagnostics for the node -> Item resolution (see enumerate()).
        int          s_itemProbes{};

        // An Item* is a game object: big enough for the fields the ItemStack
        // constructor reads (+0x188/+0x17e) and starting with a vtable that lives
        // in the game module's read-only data.
        [[nodiscard]] bool looksLikeItem(void* p) {
            void* vt = nullptr;
            return p && mem::isReadable(p, 0x200) &&
                   mem::safeRead(p, &vt, sizeof(vt)) && vt && mem::inMainModule(vt) &&
                   mem::isReadable(vt, 0x20);
        }

        // Reads gs:[0x58], the per-thread TLS slot array.
        //
        // This is a plain TEB read: it does NOT touch game code, and the pointer
        // is valid on every thread (Windows allocates a slot array per thread).
        // Only the CONTENT of the game's slot is per-thread, which is why the
        // .data fallback below exists.
        void* tlsSlotArray() {
#if defined(_MSC_VER)
            return reinterpret_cast<void*>(__readgsqword(0x58));
#else
            void* p = nullptr;
            __asm__ volatile("movq %%gs:0x58, %0" : "=r"(p));
            return p;
#endif
        }

        bool saneRegistry(void* reg) {
            if (!reg || !mem::isReadable(reg, 0x110)) return false;
            const auto& p = game::P();
            std::uint64_t size = 0;
            if (!mem::safeRead(static_cast<std::uint8_t*>(reg) + p.itemMapSize, &size,
                               sizeof(size))) {
                return false;
            }
            if (size == 0 || size > 100000) return false;
            void* head = nullptr;
            if (!mem::safeRead(static_cast<std::uint8_t*>(reg) + p.itemMapHead, &head,
                               sizeof(head))) {
                return false;
            }
            return head != nullptr && mem::isReadable(head, 0x20);
        }

        // 1) the game thread's service context, 2) the .data fallback SharedPtr.
        //
        // Every step is logged once per attempt while debugging, because a wrong
        // step and a wrong offset both end as "0 items" and the log is the only
        // way to tell them apart from inside the process.
        void* resolve() {
            const auto& p = game::P();
            if (!p.itemMapHead) return nullptr;

            // (1) TLS: gs:[0x58][slot] -> context -> +tlsContextRegistry
            if (p.tlsRegistrySlot) {
                const auto* slotPtr = static_cast<const std::uint8_t*>(game::va(p.tlsRegistrySlot));
                std::uint32_t slot = 0;
                const bool slotOk =
                    slotPtr && mem::safeRead(slotPtr, &slot, sizeof(slot)) && slot < 4096;
                void* array = tlsSlotArray();
                void* context = nullptr;
                bool ctxOk = false;
                if (slotOk && array) {
                    ctxOk = mem::safeRead(static_cast<std::uint8_t*>(array) +
                                              static_cast<std::size_t>(slot) * 8,
                                          &context, sizeof(context)) &&
                            context != nullptr;
                }
                void* reg = nullptr;
                bool regOk = false;
                if (ctxOk) {
                    regOk = mem::safeRead(static_cast<std::uint8_t*>(context) +
                                              p.tlsContextRegistry,
                                          &reg, sizeof(reg));
                }
                log::info("itemreg: tls slot={} (read {}) array={:p} context={:p} "
                          "reg+{:x}={:p} sane={}",
                          slot, slotOk ? "ok" : "no", array, context,
                          static_cast<long long>(p.tlsContextRegistry),
                          reg, saneRegistry(reg));
                if (regOk && saneRegistry(reg)) {
                    g_resolution.store("tls");
                    return reg;
                }
            }

            // (2) the SharedPtr the game itself uses when the thread has none.
            if (p.defaultRegistry) {
                const auto* sharedPtr = static_cast<const std::uint8_t*>(game::va(p.defaultRegistry));
                void* reg = nullptr;
                void* ctl = nullptr;
                const bool ok = sharedPtr && mem::safeRead(sharedPtr, &reg, sizeof(reg));
                if (ok) mem::safeRead(sharedPtr + 8, &ctl, sizeof(ctl));
                log::info("itemreg: default shared obj={:p} ctl={:p} sane={}", reg, ctl,
                          saneRegistry(reg));
                if (ok && saneRegistry(reg)) {
                    g_resolution.store("default");
                    return reg;
                }
            }
            g_resolution.store("none");
            return nullptr;
        }

        bool readName(const void* node, std::string& out) {
            return gamenbt::readStdString(
                static_cast<const std::uint8_t*>(node) + game::P().itemNodeName, out, 200);
        }

    } // namespace

    bool available() {
        const auto& p = game::P();
        return p.itemMapHead != 0 && (p.tlsRegistrySlot != 0 || p.defaultRegistry != 0);
    }

    void* registry() {
        std::scoped_lock lock(g_mutex);
        if (g_registry && saneRegistry(g_registry)) return g_registry;
        g_registry = resolve();
        return g_registry;
    }

    bool primeFromGameThread() {
        {
            std::scoped_lock lock(g_mutex);
            if (g_registry && saneRegistry(g_registry)) return true;
        }

        // The registry hangs off the GAME's service context, which is
        // per-thread state: our worker thread sees an empty TLS block for it
        // (measured: context readable, +0x28F8 == 0), so the lookup has to run
        // on a game thread. `runOnGameThread` executes inside the ItemStack
        // hooks, which fire on the game thread.
        struct Job {
            void* registry{};
        };
        auto body = [](void* param) {
            auto* job = static_cast<Job*>(param);
            job->registry = resolve();
        };
        Job job;
        if (!item::runOnGameThread(body, &job, 8000) || !job.registry) {
            log::warn("itemreg: ゲームスレッドからもレジストリを解決できません");
            return false;
        }
        {
            std::scoped_lock lock(g_mutex);
            g_registry = job.registry;
        }
        log::info("itemreg: レジストリ {:p} をゲームスレッドで確定 ({})",
                  job.registry, lastResolution());
        return true;
    }

    void invalidate() {
        std::scoped_lock lock(g_mutex);
        g_registry = nullptr;
        g_resolution.store("none");
    }

    const char* lastResolution() { return g_resolution.load(); }

    std::size_t lastCount() { return g_lastCount.load(); }

    std::vector<Entry> enumerate() {
        std::vector<Entry> out;
        const auto& p = game::P();
        if (!p.itemMapHead) return out;

        void* reg = registry();
        if (!reg) {
            log::warn("itemreg: アイテムレジストリを解決できません (profile={})", p.id);
            return out;
        }

        const auto* regBytes = static_cast<const std::uint8_t*>(reg);
        void* head = nullptr;
        if (!mem::safeRead(regBytes + p.itemMapHead, &head, sizeof(head)) || !head) {
            log::warn("itemreg: マップの番兵を読めません (registry={:p})", reg);
            return out;
        }

        std::uint64_t size = 0;
        mem::safeRead(regBytes + p.itemMapSize, &size, sizeof(size));

        const auto* headBytes = static_cast<const std::uint8_t*>(head);
        const auto* node = headBytes;
        // One extra step past `size` protects against a corrupt ring; the cap
        // keeps a bogus `size` from turning into an endless walk.
        const std::size_t cap = static_cast<std::size_t>(
            std::min<std::uint64_t>(size + 16, 200000));

        for (std::size_t i = 0; i < cap; ++i) {
            void* next = nullptr;
            if (!mem::safeRead(node + p.itemNodeNext, &next, sizeof(next)) || !next) break;
            node = static_cast<const std::uint8_t*>(next);
            if (node == headBytes) break;

            std::string name;
            if (!readName(node, name) || name.empty()) continue;

            // `node + itemNodeItem` is a WeakPtr<Item>: the first qword is a
            // heap HOLDER, the holder's first qword is the real Item*, and the
            // Item's first qword is the game's vtable. Passing the holder where
            // `Item const&` is expected crashed the game (2026-12-11), so the
            // second level is resolved here and `Entry::item` is the Item*.
            // The one-level form is still accepted, so a layout change shows up
            // as a log line ("1段") instead of a crash.
            void* ref = nullptr;
            mem::safeRead(node + p.itemNodeItem, &ref, sizeof(ref));
            void* item = nullptr;
            int levels = 0;
            if (ref) {
                void* inner = nullptr;
                if (mem::safeRead(ref, &inner, sizeof(inner)) && looksLikeItem(inner)) {
                    item = inner;
                    levels = 2;
                } else if (looksLikeItem(ref)) {
                    item = ref;
                    levels = 1;
                }
            }
            if (s_itemProbes < 3) {
                ++s_itemProbes;
                void* vt = nullptr;
                if (item) mem::safeRead(item, &vt, sizeof(vt));
                log::info("itemreg: '{}' ref={:p} -> item={:p} vt={:p} ({}段)",
                          name, ref, item, vt, levels);
            }
            out.push_back(Entry{std::move(name), item});
        }

        std::sort(out.begin(), out.end(),
                  [](const Entry& a, const Entry& b) { return a.name < b.name; });

        g_lastCount.store(out.size());
        log::info("itemreg: {} 件のアイテムを列挙しました (registry={:p} via {})",
                  out.size(), reg, lastResolution());
        return out;
    }

} // namespace mc::itemreg
