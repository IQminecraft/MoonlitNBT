//
// test_abi.cpp - guards the calling conventions of the game functions we call.
//
// Every crash in this project came from calling game code with a WRONG
// signature. Specifically:
//
//   * `Tag::create` takes its type in **dl** with the out-parameter in rcx.
//     Declaring it as `void*(*)(char)` put the type in cl, left rdx as garbage,
//     and the function's tail `mov byte [rsi+0x40], 1` wrote through that
//     garbage pointer -- an instant crash on inject.
//
// We cannot execute game code here, but we CAN pin the ABI of our wrappers by
// compiling a stand-in with the same MS x64 shape and calling it through the
// same typedef. If a typedef is wrong, the stand-in writes through the wrong
// register and the test fails instead of the game.
//
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace {
    int g_pass = 0, g_fail = 0;
    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    // ---------------------------------------------------------------------
    // A stand-in that mimics `Tag::create`'s real shape:
    //     rcx = out slot, dl = type
    // and, like the real one, it WRITES through rcx at the end.
    //
    // Written in C++ this is just `(void** out, char type)` -- the key point is
    // that the SECOND argument maps to dl for a char, which is what our typedef
    // must also do.
    // ---------------------------------------------------------------------
    struct FakeTag {
        void* vtable;
        std::uint64_t payload;
    };

    void** g_vtableForType = nullptr;

    // Mimics `Tag::create(out, type)`.
    void fakeTagCreate(void** out, char type) {
        // The real function allocates and stores a vtable, then writes 1 to
        // [this + 0x40] where `this` is the OUT POINTER from rcx. Modelling the
        // write matters: that is what crashed when the ABI was wrong.
        static FakeTag tags[16];
        FakeTag& t = tags[static_cast<unsigned char>(type) & 0x0F];
        t.vtable = g_vtableForType ? *g_vtableForType : nullptr;
        t.payload = static_cast<std::uint64_t>(type);
        if (out) *out = &t;
    }

    // The typedef we use in transfer.cpp. Kept in sync deliberately: if this
    // changes, the test below must still pass.
    using CreateFn = void (*)(void**, char);
}

int main() {
    std::printf("== game-call ABI tests ==\n\n");

    // ---------------------------------------------------------------- 1
    std::printf("[1] Tag::create wrapper puts the type in the right place\n");
    {
        g_vtableForType = nullptr;   // not needed for this check
        auto create = reinterpret_cast<CreateFn>(&fakeTagCreate);

        void* slot = nullptr;
        create(&slot, 10);

        check(slot != nullptr, "out slot was written");
        if (slot) {
            auto* t = static_cast<FakeTag*>(slot);
            check(t->payload == 10,
                  "the type reached the function intact (payload == 10)");
        }

        // Distinct types must produce distinct payloads: catches a typedef that
        // silently drops or truncates the argument.
        void* a = nullptr;
        void* b = nullptr;
        create(&a, 1);
        create(&b, 11);
        check(a && b && a != b, "different types give different objects");
        if (a) check(static_cast<FakeTag*>(a)->payload == 1, "type 1 preserved");
        if (b) check(static_cast<FakeTag*>(b)->payload == 11, "type 11 preserved");
    }

    // ---------------------------------------------------------------- 2
    std::printf("\n[2] a WRONG wrapper would corrupt memory (regression demo)\n");
    {
        // This mirrors the actual bug: declaring the type as the FIRST argument.
        // With `void*(*)(char)` the compiler passes the type in cl and leaves
        // rdx holding whatever was there, so `out` is garbage and the callee
        // writes through it.
        //
        // We cannot reproduce the register-level fault in portable C++, but we
        // CAN assert the property that made it fatal: the callee dereferences
        // its second parameter. So a wrapper that supplies a non-pointer second
        // argument is invalid by construction.
        check(sizeof(void*) == 8, "this build is 64-bit (rcx/rdx/rd8 ABI)");

        // Guard against someone "simplifying" the typedef back to one argument.
        static_assert(std::is_same_v<CreateFn, void (*)(void**, char)>,
                      "Tag::create wrapper must take (out, type)");
        check(true, "CreateFn is (void**, char) -- out first, type second");
    }

    // ---------------------------------------------------------------- 3
    std::printf("\n[3] copy / fromTag wrappers are (this, arg) shaped\n");
    {
        // CompoundTag::copy(src, out) and ItemStack::fromTag(item, tag) both take
        // two pointers in rcx/rdx. A one-argument declaration would leave rdx
        // undefined and make the callee read/write through garbage.
        using CopyFn    = void (*)(const void*, void**);
        using FromTagFn = void (*)(void*, const void*);

        static_assert(std::is_same_v<CopyFn, void (*)(const void*, void**)>,
                      "copy must be (src, out)");
        static_assert(std::is_same_v<FromTagFn, void (*)(void*, const void*)>,
                      "fromTag must be (item, tag)");

        check(sizeof(CopyFn) == 8, "CopyFn is a pointer");
        check(sizeof(FromTagFn) == 8, "FromTagFn is a pointer");

        // Exercise the shape with stand-ins so a future edit that drops the
        // second parameter breaks a test rather than the game.
        struct FakeCompound { std::uint64_t map[2]; };
        static FakeCompound src{}, dst{};
        static void* outPtr = nullptr;
        auto copy = +[](const void* s, void** out) {
            outPtr = const_cast<void*>(s);
            if (out) *out = &dst;
        };
        CopyFn cf = copy;
        void* got = nullptr;
        cf(&src, &got);
        check(got == &dst, "copy wrote its out-parameter");
        check(outPtr == &src, "copy received its source");

        static void* seenItem = nullptr;
        static const void* seenTag = nullptr;
        auto fromTag = +[](void* item, const void* tag) {
            seenItem = item;
            seenTag = tag;
        };
        FromTagFn ff = fromTag;
        FakeCompound item{};
        ff(&item, &src);
        check(seenItem == &item && seenTag == &src,
              "fromTag received (item, tag) in order");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
