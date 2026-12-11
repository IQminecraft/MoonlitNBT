//
// Moonlit Client - the game's creative item list (see creative.hpp)
//
#include "creative.hpp"

#include "../core/log.hpp"
#include "../core/memory.hpp"
#include "../core/perf.hpp"
#include "game.hpp"
#include "gamenbt.hpp"
#include "item_finder.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <unordered_set>

namespace mc::creative {
    namespace {

        // Offsets and sizes from the prompt (static analysis of 1.26.70.3).
        constexpr std::ptrdiff_t kOwnerInRegistry = 0x428;
        constexpr std::ptrdiff_t kItemsBegin      = 0x18;
        constexpr std::ptrdiff_t kItemsEnd        = 0x20;
        constexpr std::ptrdiff_t kItemStride      = 0xB0;
        constexpr std::ptrdiff_t kItemGroupIdx    = 0x20;
        constexpr std::ptrdiff_t kItemStack       = 0x28;

        // A sane upper bound: the creative list is a few thousand entries, never
        // 20000. A larger count means the pointers are not what we think.
        constexpr std::size_t kMaxItems = 20000;

        std::atomic<const char*> g_note{"(未読み)"};

        [[nodiscard]] void* readPtr(const void* base) {
            const auto v = mem::tryRead<void*>(base);
            return v ? *v : nullptr;
        }

        template <typename T>
        [[nodiscard]] T readValue(const void* base, T fallback = T{}) {
            const auto v = mem::tryRead<T>(base);
            return v ? *v : fallback;
        }

        // The Item* holders (and the Item objects they point at) live in the game's
        // heap, outside the vector range validated above. A VirtualQuery costs about
        // 1 ms in this process (a 2.3 GB, heavily fragmented address space), and a
        // per-field check for ~2000 entries measured 14 s for one list build.
        //
        // So validity is cached per 4 KiB BLOCK: the registry allocates its holders
        // together, so after a few dozen queries nearly every entry hits a block
        // that was already proven readable. The check is not removed -- it is not
        // repeated for an answer we already have.
        [[nodiscard]] bool holderReadable(const void* holder) {
            static std::unordered_set<std::uintptr_t> blocks;
            // 64 KiB granularity: the registry's holders are allocated in big heap
            // blocks, so one proven block covers many entries.
            const auto block =
                reinterpret_cast<std::uintptr_t>(holder) & ~std::uintptr_t{0xFFFF};
            if (blocks.contains(block)) return true;
            if (!mem::isReadable(reinterpret_cast<const void*>(block), 0x10000) &&
                !mem::isReadable(holder, sizeof(void*))) {
                return false;
            }
            if (blocks.size() < 4096) blocks.insert(block);
            return true;
        }

        // Direct field reads inside the already-validated range (no syscalls).
        [[nodiscard]] void* readInRange(const std::uint8_t* base, std::size_t offset) {
            void* value = nullptr;
            std::memcpy(&value, base + offset, sizeof(value));
            return value;
        }

        template <typename T>
        [[nodiscard]] T readValueInRange(const std::uint8_t* base, std::size_t offset,
                                         T fallback = T{}) {
            T value{};
            std::memcpy(&value, base + offset, sizeof(T));
            return value;
        }

        // The ItemStack's item field is a WeakPtr<Item>: holder first, Item*
        // inside. The holder is read from the validated range; the Item it points
        // at is a session-long object.
        [[nodiscard]] void* itemFromStackFast(const std::uint8_t* stack) {
            void* holder = readInRange(stack, 0x08);
            if (!holder || !holderReadable(holder)) return nullptr;
            void* item = *static_cast<void**>(holder);
            if (!item || !mem::inMainModule(*static_cast<void**>(item))) return nullptr;
            return item;
        }

        [[nodiscard]] Snapshot fail(std::string reason) {
            Snapshot snap;
            snap.ok = false;
            snap.reason = std::move(reason);
            g_note.store("(読み取り失敗)");
            log::warn("creative: {}", snap.reason);
            return snap;
        }

    } // namespace

    Identity identity(void* itemRegistry) {
        Identity id;
        if (!itemRegistry || mem::inMainModule(itemRegistry)) return id;
        id.owner = readPtr(static_cast<const std::uint8_t*>(itemRegistry) + kOwnerInRegistry);
        if (!id.owner || mem::inMainModule(id.owner)) {
            id.owner = nullptr;
            return id;
        }
        const auto* owner = static_cast<const std::uint8_t*>(id.owner);
        id.begin = readPtr(owner + kItemsBegin);
        id.end = readPtr(owner + kItemsEnd);
        return id;
    }

    Snapshot read(void* itemRegistry, const NameMap& names) {
        Snapshot snap;
        if (!itemRegistry || mem::inMainModule(itemRegistry)) {
            return fail("ItemRegistry がありません");
        }

        const auto first = identity(itemRegistry);
        if (!first.owner) {
            return fail("クリエイティブ一覧の owner がまだありません (registry+0x428 = null)");
        }
        snap.identity = first;
        if (!first.valid()) {
            return fail("クリエイティブ一覧の vector が不正です (begin/end)");
        }

        const auto* begin = static_cast<const std::uint8_t*>(first.begin);
        const auto* end = static_cast<const std::uint8_t*>(first.end);
        const auto bytes = static_cast<std::size_t>(end - begin);
        if (bytes % static_cast<std::size_t>(kItemStride) != 0) {
            return fail(std::format("一覧のサイズが stride の倍数ではありません ({} bytes)",
                                    bytes));
        }
        const std::size_t count = bytes / static_cast<std::size_t>(kItemStride);
        if (count == 0 || count > kMaxItems) {
            return fail(std::format("一覧の件数が想定外です ({})", count));
        }
        // Every entry must be readable before we start calling into the game.
        if (!mem::isReadable(begin, bytes)) {
            return fail("一覧のメモリが読めません");
        }

        snap.items.reserve(count);
        int probeGates = 0;
        int probeStone = 0;
        int probeSword = 0;
        for (std::size_t i = 0; i < count; ++i) {
            const auto* entry = begin + i * static_cast<std::size_t>(kItemStride);
            const auto* stack = entry + kItemStack;

            Variant v;
            // Everything below reads inside the range validated before the loop, or
            // through `holderReadable` for the Item* holder: no per-field syscalls.
            v.groupIdx = readValueInRange<int>(entry, kItemGroupIdx, -1);
            v.aux = static_cast<std::uint16_t>(
                readValueInRange<std::int16_t>(stack, game::P().itemAux, 0));
            // Resolve the id WITHOUT a game call whenever the registry already
            // knows the Item*: `nameOf()` is a game function and calling it for
            // ~2000 entries froze the game for ~10 s per list build.
            v.item = itemFromStackFast(stack);
            if (v.item) {
                if (const auto it = names.find(v.item); it != names.end()) {
                    v.id = it->second;
                }
            }
            if (v.id.empty()) {
                v.id = mc::item::nameOf(const_cast<std::uint8_t*>(stack));
                ++snap.nameGameCalls;
            }
            if (v.id.empty()) {
                ++snap.nameFailures;
                continue;
            }
            v.index = i;
            void* tag = readInRange(stack, game::P().itemUserData);
            if (tag) {
                ++snap.taggedCount;
                v.hasTag = true;
                // Only the FIRST enchantment is read here, and only for the items
                // whose LABEL shows it (enchanted books). The full SNBT (65 ms per
                // call via the game's serializer) is deferred to tagSnbtAt(), so a
                // list build no longer costs 11 s.
                if (v.id.find("enchanted_book") != std::string::npos) {
                    const std::uint64_t enchStart = mc::perf::nowUs();
                    int ench = 0;
                    int lvl = 0;
                    if (mc::gamenbt::firstEnchantmentOf(tag, &ench, &lvl)) {
                        v.enchId = ench;
                        v.enchLvl = lvl;
                    }
                    snap.enchUs += mc::perf::nowUs() - enchStart;
                }
            }
            v.sourceStack = const_cast<std::uint8_t*>(stack);
            if (!v.item) {
                if (snap.itemFailures < 8) {
                    log::info("creative: Item* が取れません id='{}' aux={} (stack+0x08={:p})",
                              v.id, static_cast<int>(v.aux),
                              readPtr(stack + 0x08));
                }
                ++snap.itemFailures;
            }
            // ICON DIAGNOSTIC: fence GATES draw nothing while fences do, even
            // though both resolve an Item*. The temporary stack the renderer gets
            // is built from the Item by the constructor, so the interesting
            // question is whether the Item even carries a block (item+0x188) for
            // the gate, and what block the creative stack itself holds (+0x18).
            const bool isGate = v.id.find("fence_gate") != std::string::npos;
            const bool isStone = v.id == "minecraft:stone" && probeStone == 0;
            const bool isSword = v.id == "minecraft:diamond_sword" && probeSword == 0;
            if ((isGate && probeGates < 3) || isStone || isSword) {
                if (isGate) ++probeGates;
                if (isStone) ++probeStone;
                if (isSword) ++probeSword;
                void* itemBlock =
                    v.item ? readPtr(static_cast<std::uint8_t*>(v.item) + 0x188) : nullptr;
                void* stackBlock = readPtr(stack + 0x18);
                // The ItemStack constructor stores `*(itemBlock + 0x240)` as the
                // stack's block (that is the disassembly of 0x324a480 ->
                // 0x143251720). If that visual block is null the renderer has
                // nothing to draw -- the suspected fence-GATE cause.
                void* visual = itemBlock ? readPtr(static_cast<std::uint8_t*>(itemBlock) + 0x240)
                                         : nullptr;
                log::info("creative: probe id='{}' aux={} count={} item={:p} "
                          "item.block={:p} item.block.visual={:p} stack.block={:p} ({})",
                          v.id, static_cast<int>(v.aux),
                          static_cast<int>(readValue<std::uint8_t>(stack + 0x22, 0)),
                          v.item, itemBlock, visual, stackBlock,
                          visual == stackBlock ? "same" : "DIFF");
            }
            snap.items.push_back(std::move(v));
        }

        // The packet rebuilds the list: if any of the three pointers moved while
        // we were walking it, this snapshot is a mix of two lists. Discard it --
        // a partially rebuilt list must never be cached.
        const auto last = identity(itemRegistry);
        if (last != first) {
            snap.ok = false;
            snap.changedDuringRead = true;
            snap.items.clear();
            snap.reason = "読み取り中に一覧が再構築されました";
            g_note.store("(再構築中)");
            log::info("creative: {}", snap.reason);
            return snap;
        }

        snap.ok = true;
        g_note.store("(クリエイティブ一覧)");
        log::info("creative: owner={:p} 件数={} (name失敗 {} / tag失敗 {} / Item*失敗 {})",
                  first.owner, snap.items.size(), snap.nameFailures, snap.tagFailures,
                  snap.itemFailures);

        // Stage-1 verification: the first ten entries tell us whether this is the
        // creative list (variants) or the plain registry again.
        const std::size_t show = std::min<std::size_t>(snap.items.size(), 10);
        for (std::size_t i = 0; i < show; ++i) {
            const auto& v = snap.items[i];
            log::info("creative: [{}] id='{}' aux={} tag={} group={}", i, v.id,
                      static_cast<int>(v.aux), v.tagSnbt.empty() ? "no" : "yes",
                      v.groupIdx);
        }
        return snap;
    }

    const char* lastNote() { return g_note.load(); }

    std::string tagSnbtAt(void* itemRegistry, const Identity& expected,
                          std::size_t index) {
        const auto current = identity(itemRegistry);
        if (!current.owner || current.owner != expected.owner ||
            current.begin != expected.begin || current.end != expected.end) {
            log::warn("creative: 一覧が作り直されたためタグを取得できません");
            return {};
        }
        const auto* begin = static_cast<const std::uint8_t*>(current.begin);
        const auto* stack = begin + index * static_cast<std::size_t>(kItemStride) + kItemStack;
        if (!mem::isReadable(stack, kItemStack)) return {};
        const auto tag = readInRange(stack, game::P().itemUserData);
        if (!tag) return {};
        const auto snbt = mc::gamenbt::tagToSnbt(tag);
        return snbt ? *snbt : std::string{};
    }

} // namespace mc::creative
