//
// item_tests.cpp - end-to-end verification of the `.nbt read` path.
//
// This proves everything except "obtain the live ItemStack pointer", which can
// only happen inside the game. Specifically it verifies:
//
//     ItemStack + 0x10  ->  CompoundTag*  ->  SNBT text
//
// by building a fake ItemStack whose tag is laid out exactly as
// docs/compound_layout.md specifies. If this passes, then the moment
// `.nbt capture` hands us a real ItemStack, `.nbt item` will render its NBT.
//
#include "client/gamenbt.hpp"
#include "client/game.hpp"
#include "client/item_finder.hpp"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }


    // ------------------------------------------------------------- thunks
    // game::tagIdOf() requires `mov al, imm8 ; ret` and checks that the vtable
    // lies inside the "main module". In this test binary the globals below ARE
    // the main module, so the checks pass.
#define ML_THUNK(name, imm)                                  \
    extern "C" __attribute__((naked)) void name() {          \
        __asm__ volatile("mov $0x" #imm ", %al\n\tret");     \
    }
    ML_THUNK(thunk1,  01)
    ML_THUNK(thunk3,  03)
    ML_THUNK(thunk8,  08)
    ML_THUNK(thunk9,  09)
    ML_THUNK(thunk10, 0A)
#undef ML_THUNK

    // getId() lives at vtable slot 5 in this build (Horion's Tag order: dtor,
    // deleteChildren, write, load, toString, getId, ...).
    constexpr int kSlotGetId = 5;

    void* thunkFor(int id) {
        switch (id) {
        case 1:  return reinterpret_cast<void*>(&thunk1);
        case 3:  return reinterpret_cast<void*>(&thunk3);
        case 8:  return reinterpret_cast<void*>(&thunk8);
        case 9:  return reinterpret_cast<void*>(&thunk9);
        case 10: return reinterpret_cast<void*>(&thunk10);
        default: return nullptr;
        }
    }

    // -------------------------------------------------------------- arena
    class Arena {
    public:
        std::uint8_t* alloc(std::size_t n) {
            n = (n + 15) & ~std::size_t(15);
            if (blocks_.empty() || used_ + n > kBlock) {
                blocks_.emplace_back(new std::uint8_t[kBlock]);
                used_ = 0;
            }
            std::uint8_t* p = blocks_.back().get() + used_;
            std::memset(p, 0, n);
            used_ += n;
            return p;
        }
    private:
        static constexpr std::size_t kBlock = 1u << 20;
        std::vector<std::unique_ptr<std::uint8_t[]>> blocks_;
        std::size_t used_{0};
    };

    std::vector<std::vector<void*>> g_keep;

    std::uint8_t* makeTag(Arena& a, int id) {
        std::vector<void*> vt(11, nullptr);   // kTagVtableSlots
        vt[kSlotGetId] = thunkFor(id);
        g_keep.push_back(vt);
        void** vtbl = g_keep.back().data();

        auto* obj = a.alloc(0x80);
        *reinterpret_cast<void**>(obj) = vtbl;
        return obj;
    }

    void writeStdString(std::uint8_t* at, const std::string& s) {
        std::memset(at, 0, 0x20);
        std::memcpy(at, s.data(), s.size());
        *reinterpret_cast<std::uint64_t*>(at + 0x10) = s.size();
        *reinterpret_cast<std::uint64_t*>(at + 0x18) = 15;   // SSO
    }

    // Builds a CompoundTag from (key, intValue) pairs.
    std::uint8_t* makeCompound(Arena& a,
                               const std::vector<std::pair<std::string, int>>& entries) {
        auto* compound = makeTag(a, 10);
        auto* header = a.alloc(0x20);
        *reinterpret_cast<void**>(compound + 0x08) = header;
        if (entries.empty()) return compound;

        struct N { std::uint8_t* p{}; };
        std::vector<N> nodes(entries.size());
        for (std::size_t i = 0; i < entries.size(); ++i) {
            auto* n = a.alloc(0x60);
            writeStdString(n + 0x20, entries[i].first);
            auto* v = makeTag(a, entries[i].second);
            if (entries[i].second == 3) {
                *reinterpret_cast<std::int32_t*>(v + 0x08) = static_cast<std::int32_t>(i);
            } else if (entries[i].second == 1) {
                *reinterpret_cast<std::int8_t*>(v + 0x08) = 1;
            } else if (entries[i].second == 8) {
                writeStdString(v + 0x08, entries[i].first + "_value");
            }
            *reinterpret_cast<void**>(n + 0x40) = v;
            n[0x19] = 0;
            nodes[i].p = n;
        }

        struct Rec {
            static std::uint8_t* build(std::vector<N>& ns, int lo, int hi,
                                       std::uint8_t* parent) {
                if (lo > hi) return nullptr;
                const int mid = (lo + hi) / 2;
                auto* n = ns[mid].p;
                *reinterpret_cast<void**>(n + 0x08) = parent;
                *reinterpret_cast<void**>(n + 0x00) = build(ns, lo, mid - 1, n);
                *reinterpret_cast<void**>(n + 0x10) = build(ns, mid + 1, hi, n);
                return n;
            }
        };
        *reinterpret_cast<void**>(header + 0x08) =
            Rec::build(nodes, 0, static_cast<int>(nodes.size()) - 1, nullptr);
        return compound;
    }

    // Builds a fake ItemStack: +0x00 vtable, +0x10 tag, +0x22 count.
    //
    // The vtable must live inside the MODULE IMAGE, not on the heap, because
    // `looksLikeItemStack` verifies `inMainModule(vt)`. A function-local static
    // ARRAY is placed in .data, which satisfies that exactly like the real
    // game's .rdata vtable. (A std::vector would keep its storage on the heap.)
    void** itemVtablePtr() {
        static void* vt[16] = {};
        static bool init = false;
        if (!init) {
            for (auto& s : vt) s = reinterpret_cast<void*>(&thunk1);
            init = true;
        }
        return vt;
    }

    std::uint8_t* makeItemStack(Arena& a, std::uint8_t* tag, int count) {
        auto* item = a.alloc(0x80);
        *reinterpret_cast<void**>(item) = itemVtablePtr();
        *reinterpret_cast<void**>(item + 0x10) = tag;
        item[0x22] = static_cast<std::uint8_t>(count);
        return item;
    }

} // namespace

int main() {
    std::printf("== ItemStack / read-path tests ==\n\n");

    // ---------------------------------------------------------------- 1
    std::printf("[1] field accessors read the confirmed offsets\n");
    {
        Arena a;
        auto* tag = makeCompound(a, {{"Count", 1}});
        auto* item = makeItemStack(a, tag, 1);

        check(mc::item::tagOf(item) == tag, "tagOf returns +0x10");
        check(mc::item::countOf(item) == 1, "countOf returns +0x22");
        check(mc::item::tagOf(nullptr) == nullptr, "tagOf(null) is null");
        check(mc::item::countOf(nullptr) == 0, "countOf(null) is 0");
    }

    // ---------------------------------------------------------------- 2
    //
    // The SNBT is rendered INSIDE the hook, while the ItemStack is alive, and
    // only the string is kept. So what the reader must get right is
    // `gamenbt::tagToSnbt` on a live-shape tag -- which is what [3] checks.
    std::printf("\n[2] entry counting on a live-shape tag\n");
    {
        Arena a;
        auto* two = makeCompound(a, {{"A", 3}, {"B", 3}});
        std::size_t n = 0;
        mc::gamenbt::forEachEntry(two, [&](const std::string&, const void*) { ++n; }, 64);
        check(n == 2, "two entries counted");

        auto* empty = makeCompound(a, {});
        std::size_t m = 0;
        mc::gamenbt::forEachEntry(empty, [&](const std::string&, const void*) { ++m; }, 64);
        check(m == 0, "empty compound -> 0");

        // tagEntryCount is snapshot-based now, so an unknown pointer is 0.
        check(mc::item::tagEntryCount(reinterpret_cast<void*>(0x1234)) == 0,
              "unknown pointer -> 0");
    }

    // ---------------------------------------------------------------- 3
    std::printf("\n[3] the SNBT the hook would snapshot\n");
    {
        Arena a;
        auto* tag = makeCompound(a, {{"Count", 1}, {"Damage", 3}, {"Name", 8}});
        const auto snbt = mc::gamenbt::tagToSnbt(tag);
        check(snbt.has_value(), "tagToSnbt succeeded");
        if (snbt) {
            std::printf("        %s\n", snbt->c_str());
            check(snbt->find("Count:1b") != std::string::npos,
                  "Count rendered as a byte");
            check(snbt->find("Damage:") != std::string::npos, "Damage present");
            check(snbt->find("Name:") != std::string::npos, "Name present");
        }
    }

    // ---------------------------------------------------------------- 4
    std::printf("\n[4] with no captures, describe() says so plainly\n");
    {
        const std::string out = mc::item::describe(nullptr);
        check(out.find("捕捉したアイテムがありません") != std::string::npos,
              "empty history explained");
        check(mc::item::tagOf(nullptr) == nullptr, "tagOf(null) null");
    }

    // ---------------------------------------------------------------- 5
    std::printf("\n[5] looksLikeItemStack accepts a well-formed item\n");
    {
        Arena a;
        auto* tag = makeCompound(a, {{"X", 3}});
        auto* item = makeItemStack(a, tag, 16);
        check(mc::item::looksLikeItemStack(item), "valid item accepted");
        check(!mc::item::looksLikeItemStack(nullptr), "null rejected");

        // A count above 64 is not a legal stack size.
        auto* bad = makeItemStack(a, tag, 200);
        check(!mc::item::looksLikeItemStack(bad), "count>64 rejected");
    }

    // ---------------------------------------------------------------- 6
    std::printf("\n[6] capture state is clean before startCapture\n");
    {
        check(!mc::item::capturing(), "not capturing initially");
        check(mc::item::capturedHits() == 0, "no hits initially");
        check(mc::item::lastItemStack() == nullptr, "no last item");
        check(mc::item::recentItemStacks().empty(), "empty history");
        check(mc::item::bestItemStack() == nullptr, "no best item");
        check(!mc::item::bestCaptured().has_value(), "no best snapshot");
        check(mc::item::allCaptured().empty(), "no snapshots");
        check(mc::item::capturedCount() == 0, "capturedCount 0");

        const auto snap = mc::item::snapshot();
        check(!snap.hooked, "snapshot reports not hooked");
        check(!snap.note.empty(), "snapshot explains why");
    }

    // ---------------------------------------------------------------- 7
    std::printf("\n[7] startCapture refuses when the game is not loaded\n");
    {
        // The ItemStack constructor address belongs to Minecraft.Windows.exe,
        // which is not the main module here. startCapture must refuse rather
        // than write to a bogus address (this used to crash the test).
        const bool ok = mc::item::startCapture(4);
        check(!ok, "refused outside the game");
        check(!mc::item::capturing(), "still not capturing");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
