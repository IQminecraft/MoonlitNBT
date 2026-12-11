//
// hook_tests.cpp - prove the inline/vtable hook engine actually works.
//
// This matters because chat interception and ItemStack capture both depend on
// it. A hook that silently mis-relocates a prologue would corrupt the game, so
// each property below is tested on real compiled functions.
//
#include "core/hooks.hpp"
#include "core/x64len.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {
    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    // ------------------------------------------------------------ targets
    // A small out-of-line function with a realistic MSVC-style prologue so the
    // trampoline has to copy more than a trivial amount.
    volatile int g_sink = 0;

    extern "C" __declspec(noinline) int target_add(int a, int b) {
        g_sink = a + b;
        return a + b;
    }

    extern "C" __declspec(noinline) int target_mul(int a, int b) {
        // Enough work that the prologue is not a single instruction.
        int r = 0;
        for (int i = 0; i < 3; ++i) r += a * b + i;
        g_sink = r;
        return r;
    }

    // ------------------------------------------------------------- detours
    int g_addCalls = 0;
    int g_addLastA = 0, g_addLastB = 0;
    using AddFn = int (*)(int, int);
    AddFn g_origAdd = nullptr;

    extern "C" __declspec(noinline) int detour_add(int a, int b) {
        ++g_addCalls;
        g_addLastA = a;
        g_addLastB = b;
        return g_origAdd(a, b) + 1000;
    }

    using MulFn = int (*)(int, int);
    MulFn g_origMul = nullptr;
    int g_mulCalls = 0;

    extern "C" __declspec(noinline) int detour_mul(int a, int b) {
        ++g_mulCalls;
        return g_origMul(a, b);
    }

    // A method for the vtable test.
    struct Widget {
        virtual ~Widget() = default;
        virtual int value() const { return 10; }
        virtual int doubled() const { return value() * 2; }
    };

    struct WidgetHook : Widget {
        int value() const override { return 99; }
    };

    int g_vtCalls = 0;
    int (*g_origValue)(const Widget*) = nullptr;

    int detour_value(const Widget* self) {
        ++g_vtCalls;
        return g_origValue(self) + 5;
    }

    // Dispatch through the object's ACTUAL vtable, with a runtime slot index.
    //
    // Two traps this avoids, both of which produced false failures earlier:
    //   1. `w.value()` on a concrete local is devirtualised by the optimiser,
    //      so the hook is never consulted.
    //   2. Caching the function pointer before installing the hook calls the
    //      ORIGINAL directly, again bypassing the hook.
    // Taking the slot as a runtime value forces a genuine virtual dispatch.
    __declspec(noinline) int callSlot(Widget& w, int slot) {
        void** vt = *reinterpret_cast<void***>(&w);
        using Fn = int (*)(const Widget*);
        // Read the slot through a volatile pointer so the optimiser cannot fold
        // the call back to a known function.
        void* volatile* pslot = &vt[slot];
        Fn fn = reinterpret_cast<Fn>(*pslot);
        return fn(reinterpret_cast<const Widget*>(&w));
    }

    constexpr int kSlotValue   = 2;   // Itanium ABI: [0][1] dtor, [2] value()
    constexpr int kSlotDoubled = 3;

    __declspec(noinline) int callValue(Widget& w)   { return callSlot(w, kSlotValue); }
    __declspec(noinline) int callDoubled(Widget& w) { return callSlot(w, kSlotDoubled); }
}

int main() {
    std::printf("== hook engine tests ==\n\n");

    // ---------------------------------------------------------------- 1
    std::printf("[1] x64 length decoder sanity\n");
    {
        // mov rax, rcx ; ret
        const std::uint8_t a[] = {0x48, 0x89, 0xC8, 0xC3};
        const auto d = mc::x64::decode(a, sizeof(a));
        check(d.valid && d.length == 3, "mov rax,rcx decoded as 3 bytes");

        // sub rsp, 0x28 ; ret
        const std::uint8_t b[] = {0x48, 0x83, 0xEC, 0x28, 0xC3};
        const auto e = mc::x64::decode(b, sizeof(b));
        check(e.valid && e.length == 4, "sub rsp,0x28 decoded as 4 bytes");

        // lea rax,[rip+disp32] : RIP-relative must be flagged
        const std::uint8_t c[] = {0x48, 0x8D, 0x05, 0x10, 0x00, 0x00, 0x00, 0xC3};
        const auto g = mc::x64::decode(c, sizeof(c));
        check(g.valid && g.length == 7, "lea rip-relative decoded as 7 bytes");
        check(g.ripRelative && g.dispOffset == 3, "rip-relative disp32 located at +3");

        // A relative jmp is not relocatable by us; measurePrologue must refuse.
        const std::uint8_t j[] = {0xE9, 0x00, 0x00, 0x00, 0x00};
        std::uint8_t lens[8]{};
        check(mc::x64::measurePrologue(j, sizeof(j), 5, lens, 8) == 0,
              "prologue containing rel32 jmp is refused");
    }

    // ---------------------------------------------------------------- 2
    std::printf("\n[2] real function is hookable and detour runs\n");
    {
        const int baseline = target_add(3, 4);
        check(baseline == 7, "unhooked call returns 7");

        mc::hook::InlineHook h;
        const bool ok = h.install(reinterpret_cast<void*>(&target_add),
                                  reinterpret_cast<void*>(&detour_add),
                                  "add");
        check(ok, "install succeeded");
        check(h.installed(), "hook reports installed");

        g_origAdd = reinterpret_cast<AddFn>(h.original());
        check(g_origAdd != nullptr, "trampoline address available");

        const int r = target_add(3, 4);
        check(g_addCalls == 1, "detour was entered exactly once");
        check(g_addLastA == 3 && g_addLastB == 4, "arguments passed through");
        check(r == 7 + 1000, "detour result is used (7+1000)");

        // The original must still work via the trampoline.
        const int o = g_origAdd(10, 20);
        check(o == 30, "trampoline calls the original correctly");

        check(h.remove(), "remove succeeded");
        check(!h.installed(), "hook reports not installed");

        const int after = target_add(5, 6);
        check(after == 11, "original behaviour restored");
        check(g_addCalls == 1, "detour no longer called after removal");
    }

    // ---------------------------------------------------------------- 3
    std::printf("\n[3] a loop-bearing function hooks correctly\n");
    {
        const int baseline = target_mul(3, 4);
        check(baseline == 3 * 4 + 0 + 3 * 4 + 1 + 3 * 4 + 2, "baseline correct");

        mc::hook::InlineHook h;
        check(h.install(reinterpret_cast<void*>(&target_mul),
                        reinterpret_cast<void*>(&detour_mul), "mul"),
              "install succeeded");
        g_origMul = reinterpret_cast<MulFn>(h.original());

        const int r = target_mul(3, 4);
        check(g_mulCalls == 1, "detour entered");
        check(r == baseline, "result unchanged through trampoline");

        h.remove();
        check(target_mul(2, 5) == 2 * 5 + 0 + 2 * 5 + 1 + 2 * 5 + 2,
              "restored after removal");
    }

    // ---------------------------------------------------------------- 4
    std::printf("\n[4] vtable hook swaps one slot only\n");
    {
        Widget w;
        Widget other;

        check(callValue(w) == 10, "baseline value() == 10");
        check(callDoubled(w) == 20, "baseline doubled() == 20 (uses value())");

        void** vt = *reinterpret_cast<void***>(&w);

        // ABI note: this TU is built with GCC (Itanium C++ ABI), where a virtual
        // destructor occupies TWO vtable slots (complete-object and
        // deleting-destructor). So the layout is
        //     [0] ~Widget (D1)   [1] ~Widget (D0)   [2] value()   [3] doubled()
        // The engine itself is MSVC, but this test only exercises our own hook
        // code against a locally compiled object, so the local ABI applies.
        constexpr int kSlotValue = 2;

        mc::hook::VtableHook vh;
        check(vh.installOnTable(vt, kSlotValue,
                                reinterpret_cast<void*>(&detour_value), "value"),
              "vtable hook installed");
        g_origValue = reinterpret_cast<int (*)(const Widget*)>(vh.original());

        const int hooked = callValue(w);
        check(g_vtCalls == 1, "detour called");
        check(hooked == 15, "value() == 10 + 5 through detour");

        // Slot isolation: a DIFFERENT slot must be untouched by our hook.
        // (We deliberately do not assert that doubled() observes the hooked
        // value(): GCC devirtualises the internal value() call inside
        // Widget::doubled(), which is a compiler decision, not our concern.)
        check(callDoubled(w) == 20, "other slot unaffected by the hook");

        vh.remove();
        check(callValue(w) == 10, "restored");
        check(callDoubled(w) == 20, "doubled() restored");
        (void)other;
    }

    // ---------------------------------------------------------------- 5
    std::printf("\n[5] manager installs and removes everything\n");
    {
        auto& hm = mc::hook::HookManager::get();
        hm.addInline("t1", reinterpret_cast<void*>(&target_add),
                     reinterpret_cast<void*>(&detour_add));
        hm.addInline("t2", reinterpret_cast<void*>(&target_mul),
                     reinterpret_cast<void*>(&detour_mul));
        check(hm.count() == 2, "two hooks tracked");
        check(hm.installedCount() == 2, "both installed");

        check(target_add(1, 1) == 2 + 1000, "hook active");
        hm.removeAll();
        check(hm.count() == 0, "manager cleared");
        check(target_add(1, 1) == 2, "original restored after removeAll");
    }

    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
