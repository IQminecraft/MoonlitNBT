//
// synthetic_layout.cpp - proves the gamenbt reader against a hand-built
// CompoundTag / ListTag laid out exactly as docs/compound_layout.md specifies.
//
// This isolates the reader from Minecraft completely: if it can walk a fake
// object built to the documented layout, it will walk a real one too.
//
// The fake Tag objects need a vtable whose slot 25 is real executable code
// returning the TagType, because game::tagIdOf() actually calls it. We get that
// by compiling a set of tiny thunks and registering their vtable slots.
//
#include "client/gamenbt.hpp"
#include "client/game.hpp"

#include <cstdio>
#include <memory>
#include <cstring>
#include <string>
#include <vector>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    void checkEq(const std::string& got, const std::string& want, const char* what) {
        if (got == want) { ++g_pass; std::printf("  ok    %s  ->  %s\n", what, got.c_str()); }
        else {
            ++g_fail;
            std::printf("  FAIL  %s\n        got  = %s\n        want = %s\n",
                        what, got.c_str(), want.c_str());
        }
    }

    // ------------------------------------------------------------ thunks
    // game::tagIdOf() requires `mov al, imm8 ; ret`.
#define ML_THUNK(name, imm)                                  \
    extern "C" __attribute__((naked)) void name() {          \
        __asm__ volatile("mov $0x" #imm ", %al\n\tret");     \
    }
    ML_THUNK(thunk1,  01)
    ML_THUNK(thunk2,  02)
    ML_THUNK(thunk3,  03)
    ML_THUNK(thunk4,  04)
    ML_THUNK(thunk5,  05)
    ML_THUNK(thunk6,  06)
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
        case 2:  return reinterpret_cast<void*>(&thunk2);
        case 3:  return reinterpret_cast<void*>(&thunk3);
        case 4:  return reinterpret_cast<void*>(&thunk4);
        case 5:  return reinterpret_cast<void*>(&thunk5);
        case 6:  return reinterpret_cast<void*>(&thunk6);
        case 8:  return reinterpret_cast<void*>(&thunk8);
        case 9:  return reinterpret_cast<void*>(&thunk9);
        case 10: return reinterpret_cast<void*>(&thunk10);
        default: return nullptr;
        }
    }

    // ------------------------------------------------------------- arena
    // Allocates from fixed-size blocks so a returned pointer is NEVER
    // invalidated by later allocations (a growing std::vector would be).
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

    std::vector<std::vector<void*>> g_keepVtables;

    // Creates a fake Tag of the given type id.
    std::uint8_t* makeTag(Arena& a, int id) {
        std::vector<void*> vt(11, nullptr);   // kTagVtableSlots
        vt[kSlotGetId] = thunkFor(id);
        g_keepVtables.push_back(vt);
        void** vtbl = g_keepVtables.back().data();

        auto* obj = a.alloc(0x80);
        *reinterpret_cast<void**>(obj) = vtbl;
        return obj;
    }

    // Writes an MSVC std::string at `at`.
    void writeStdString(std::uint8_t* at, const std::string& s) {
        auto* p = at;
        std::memset(p, 0, 0x20);
        if (s.size() <= 15) {
            std::memcpy(p, s.data(), s.size());
            *reinterpret_cast<std::uint64_t*>(p + 0x10) = s.size();
            *reinterpret_cast<std::uint64_t*>(p + 0x18) = 15;
        } else {
            auto* heap = new std::uint8_t[s.size() + 1];
            std::memcpy(heap, s.data(), s.size());
            heap[s.size()] = 0;
            *reinterpret_cast<void**>(p) = heap;
            *reinterpret_cast<std::uint64_t*>(p + 0x10) = s.size();
            *reinterpret_cast<std::uint64_t*>(p + 0x18) = s.size();
        }
    }

    // -------------------------------------------------- compound builder
    // Node layout (stride 0x60): left@0, parent@8, right@0x10, color@0x19,
    //                            key@0x20, value@0x40
    struct NodeBuilder {
        std::uint8_t* key{};
        std::uint8_t* value{};
    };

    // Builds a simple balanced tree (insert in sorted order, keep it shallower
    // than a degenerate chain by choosing the middle as root).
    std::uint8_t* makeCompound(Arena& a,
                               const std::vector<std::pair<std::string, int>>& entries,
                               const std::vector<std::string>& stringValues = {}) {
        auto* compound = makeTag(a, 10);

        // Header at compound + 0x08.
        auto* header = a.alloc(0x20);
        *reinterpret_cast<void**>(compound + 0x08) = header;

        if (entries.empty()) {
            // root stays null -> empty
            return compound;
        }

        // Build nodes.
        struct N { std::uint8_t* p{}; };
        std::vector<N> nodes(entries.size());
        for (std::size_t i = 0; i < entries.size(); ++i) {
            auto* n = a.alloc(0x60);
            writeStdString(n + 0x20, entries[i].first);
            auto* v = makeTag(a, entries[i].second);
            if (entries[i].second == 8) {
                const std::string sv = (i < stringValues.size()) ? stringValues[i]
                                                                 : entries[i].first;
                writeStdString(v + 0x08, sv);
            } else if (entries[i].second == 3) {
                *reinterpret_cast<std::int32_t*>(v + 0x08) = static_cast<std::int32_t>(i);
            } else if (entries[i].second == 1) {
                *reinterpret_cast<std::int8_t*>(v + 0x08) = 1;
            }
            *reinterpret_cast<void**>(n + 0x40) = v;
            n[0x19] = 0;   // real node
            nodes[i].p = n;
        }

        // Link as a simple BST (sorted insert order already yields a valid BST
        // if entries are sorted; we link left/right explicitly in sorted order).
        // Build a balanced tree over the sorted node list.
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
        std::uint8_t* root = Rec::build(nodes, 0, static_cast<int>(nodes.size()) - 1,
                                        nullptr);
        // header+0x08 = root
        *reinterpret_cast<void**>(header + 0x08) = root;
        return compound;
    }

} // namespace

int main() {
    std::printf("== synthetic layout tests (docs/compound_layout.md) ==\n\n");

    // --------------------------------------------------------------- 1
    std::printf("[1] empty compound\n");
    {
        Arena a;
        auto* c = makeCompound(a, {});
        const auto snbt = mc::gamenbt::tagToSnbt(c);
        check(snbt.has_value(), "tagToSnbt returned a value");
        if (snbt) checkEq(*snbt, "{}", "empty compound");
    }

    // --------------------------------------------------------------- 2
    std::printf("\n[2] flat compound with mixed types\n");
    {
        Arena a;
        // Sorted keys, because the tree is built as a BST.
        auto* c = makeCompound(a, {
            {"Count", 1},
            {"Damage", 3},
            {"Name", 8},
        });
        const auto snbt = mc::gamenbt::tagToSnbt(c);
        check(snbt.has_value(), "converted");
        if (snbt) {
            std::printf("        %s\n", snbt->c_str());
            // Keys are emitted bare (Mojangson style); string values are quoted.
            check(snbt->find("Count:1b") != std::string::npos, "Count byte present");
            check(snbt->find("Damage:") != std::string::npos, "Damage int present");
            check(snbt->find("Name:\"Name\"") != std::string::npos, "Name string present");
        }
    }

    // --------------------------------------------------------------- 3
    std::printf("\n[3] nested compound\n");
    {
        Arena a;
        // Build the inner compound first.
        auto* inner = makeCompound(a, {{"Name", 8}});
        // Now an outer one whose value is that compound.
        auto* outer = makeTag(a, 10);
        auto* header = a.alloc(0x20);
        *reinterpret_cast<void**>(outer + 0x08) = header;

        auto* node = a.alloc(0x60);
        writeStdString(node + 0x20, "display");
        *reinterpret_cast<void**>(node + 0x40) = inner;
        node[0x19] = 0;
        *reinterpret_cast<void**>(header + 0x08) = node;

        const auto snbt = mc::gamenbt::tagToSnbt(outer);
        check(snbt.has_value(), "converted");
        if (snbt) {
            std::printf("        %s\n", snbt->c_str());
            check(snbt->find("display:") != std::string::npos, "display key present");
            check(snbt->find("Name") != std::string::npos, "nested Name present");
        }
    }

    // --------------------------------------------------------------- 4
    std::printf("\n[4] list of ints\n");
    {
        Arena a;
        auto* list = makeTag(a, 9);
        *reinterpret_cast<std::uint32_t*>(list + 0x20) = 3;   // element type Int

        constexpr std::size_t kN = 3;
        auto* elems = a.alloc(kN * 8);
        for (std::size_t i = 0; i < kN; ++i) {
            auto* e = makeTag(a, 3);
            *reinterpret_cast<std::int32_t*>(e + 0x08) = static_cast<std::int32_t>(i + 10);
            *reinterpret_cast<void**>(elems + i * 8) = e;
        }
        *reinterpret_cast<void**>(list + 0x28) = elems;              // first
        *reinterpret_cast<void**>(list + 0x30) = elems + kN * 8;     // end

        const auto snbt = mc::gamenbt::tagToSnbt(list);
        check(snbt.has_value(), "converted");
        if (snbt) checkEq(*snbt, "[10,11,12]", "list of ints");
    }

    // --------------------------------------------------------------- 5
    std::printf("\n[5] compound containing a list (the real item shape)\n");
    {
        Arena a;

        // Build the ListTag with two string elements.
        auto* list = makeTag(a, 9);
        *reinterpret_cast<std::uint32_t*>(list + 0x20) = 8;   // String

        constexpr std::size_t kN = 2;
        auto* elems = a.alloc(kN * 8);
        const char* values[kN] = {"line one", "line two"};
        for (std::size_t i = 0; i < kN; ++i) {
            auto* e = makeTag(a, 8);
            writeStdString(e + 0x08, values[i]);
            *reinterpret_cast<void**>(elems + i * 8) = e;
        }
        *reinterpret_cast<void**>(list + 0x28) = elems;
        *reinterpret_cast<void**>(list + 0x30) = elems + kN * 8;

        // Outer compound: {Lore:[...]}
        auto* outer = makeTag(a, 10);
        auto* header = a.alloc(0x20);
        *reinterpret_cast<void**>(outer + 0x08) = header;
        auto* node = a.alloc(0x60);
        writeStdString(node + 0x20, "Lore");
        *reinterpret_cast<void**>(node + 0x40) = list;
        node[0x19] = 0;
        *reinterpret_cast<void**>(header + 0x08) = node;

        const auto snbt = mc::gamenbt::tagToSnbt(outer);
        check(snbt.has_value(), "converted");
        if (snbt) {
            std::printf("        %s\n", snbt->c_str());
            checkEq(*snbt, R"({Lore:["line one","line two"]})", "compound with list");
        }
        const auto desc = mc::gamenbt::describeCompound(outer);
        std::printf("        describe: %s\n", desc.c_str());
    }

    // --------------------------------------------------------------- 6
    std::printf("\n[6] malformed input must not crash\n");
    {
        check(!mc::gamenbt::tagToSnbt(nullptr).has_value(), "null tag rejected");
        check(mc::gamenbt::describeCompound(nullptr) == "(null)", "null describe");

        Arena a;
        // A compound whose header pointer is garbage.
        auto* c = makeTag(a, 10);
        *reinterpret_cast<void**>(c + 0x08) = reinterpret_cast<void*>(0x1);
        const auto snbt = mc::gamenbt::tagToSnbt(c);
        check(!snbt.has_value(), "unreadable header rejected safely");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
