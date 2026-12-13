//
// instance_tests.cpp - the ClientInstance publication state machine (P1-1..3).
//
// Pure logic: no game process. The point of these tests is that the CI and its
// trust level are never observed in a mixed pair, that an invalidation is
// visible as a generation change, and that a trust change at the SAME address
// is a change too (that is what an address reuse looks like from here).
//
#include "client/instance_state.hpp"

#include <atomic>
#include <cstdio>
#include <thread>

namespace {

    int g_pass = 0, g_fail = 0;

    void check(bool ok, const char* what) {
        if (ok) { ++g_pass; std::printf("  ok    %s\n", what); }
        else    { ++g_fail; std::printf("  FAIL  %s\n", what); }
    }

    void testPublishAndGeneration() {
        std::printf("\n-- publish --\n");
        mc::instance::State s;
        auto snap = s.snapshot();
        check(snap.ci == nullptr && snap.trust == mc::instance::Trust::none &&
                  snap.generation == 0,
              "fresh state is empty at generation 0");

        int a = 1, b = 2;
        check(s.publish(&a, mc::instance::Trust::full), "first publish changes");
        snap = s.snapshot();
        check(snap.ci == &a && snap.trust == mc::instance::Trust::full &&
                  snap.generation == 1,
              "publish exposes the pair and bumps the generation");

        check(!s.publish(&a, mc::instance::Trust::full),
              "republishing the same pair is not a change");
        check(s.snapshot().generation == 1,
              "generation stays put for an unchanged pair");

        check(s.publish(&a, mc::instance::Trust::cursor),
              "same pointer at a different trust is a change (address reuse)");
        snap = s.snapshot();
        check(snap.ci == &a && snap.trust == mc::instance::Trust::cursor &&
                  snap.generation == 2,
              "the trust change is visible with a new generation");

        check(s.publish(&b, mc::instance::Trust::full),
              "a different pointer is a change");
        snap = s.snapshot();
        check(snap.ci == &b && snap.trust == mc::instance::Trust::full,
              "the new pair replaced the old one");
    }

    void testRejectInvalidates() {
        std::printf("\n-- reject --\n");
        mc::instance::State s;
        int a = 1, b = 2;
        check(!s.reject(&a), "reject with nothing published is a no-op");
        check(s.snapshot().generation == 0, "no-op reject does not bump");

        s.publish(&a, mc::instance::Trust::full);
        check(s.reject(&b), "rejecting a different candidate invalidates");
        auto snap = s.snapshot();
        check(snap.ci == nullptr && snap.trust == mc::instance::Trust::none,
              "rejection cleared the published pair");
        check(snap.generation == 2, "rejection bumped the generation");

        s.publish(&a, mc::instance::Trust::cursor);
        check(s.reject(&a), "rejecting the published pointer invalidates too");
        check(s.snapshot().ci == nullptr, "re-validation failure cleared it");
        check(!s.reject(&a), "a second reject with nothing published is a no-op");
    }

    void testReset() {
        std::printf("\n-- reset --\n");
        mc::instance::State s;
        int a = 1;
        check(!s.reset(), "reset with nothing published is a no-op");
        s.publish(&a, mc::instance::Trust::cursor);
        check(s.reset(), "reset drops the published instance");
        check(!s.reset(), "a second reset is a no-op");
        check(s.snapshot().generation == 2, "reset bumped the generation once");
    }

    // P1-8: an in-world flag is part of the published snapshot, so the data
    // accessors can refuse a menu-context instance.
    void testInWorldFlag() {
        std::printf("\n-- in-world flag --\n");
        mc::instance::State s;
        int a = 1;
        check(s.publish(&a, mc::instance::Trust::full, false),
              "first publish from a menu context is accepted");
        check(!s.snapshot().inWorld, "it is marked NOT in-world");
        check(s.publish(&a, mc::instance::Trust::full, true),
              "becoming in-world is a change");
        check(s.snapshot().inWorld, "the snapshot now reports in-world");
        check(s.snapshot().generation == 2,
              "the in-world transition bumped the generation");
    }

    // A reader must never see the old CI with the new trust (the P1-1 bug).
    void testSnapshotIsNeverMixed() {
        std::printf("\n-- snapshot pairing under contention --\n");
        mc::instance::State s;
        int a = 1, b = 2;
        std::atomic<bool> stop{false};
        std::atomic<int> mixed{0};
        std::thread reader([&] {
            while (!stop.load()) {
                const auto snap = s.snapshot();
                if (snap.ci == &a && snap.trust == mc::instance::Trust::full) ++mixed;
                if (snap.ci == &b && snap.trust == mc::instance::Trust::cursor) ++mixed;
            }
        });
        for (int i = 0; i < 20000; ++i) {
            s.publish(&a, mc::instance::Trust::cursor);
            s.publish(&b, mc::instance::Trust::full);
            s.reject(&a);
        }
        stop.store(true);
        reader.join();
        check(mixed.load() == 0,
              "20k publish/reject cycles never produced a mixed CI/trust pair");
    }

} // namespace

int main() {
    std::printf("instance_tests\n");
    testPublishAndGeneration();
    testRejectInvalidates();
    testReset();
    testInWorldFlag();
    testSnapshotIsNeverMixed();
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
