#pragma once
//
// Moonlit NBT Client - ClientInstance publication state (pure)
//
// WHY THIS IS SEPARATE
// --------------------
// instance.cpp needs game memory reads; the PUBLICATION rule (which pointer,
// at which trust level, which generation) is pure logic and is unit-tested
// (tests/test_instance.cpp). Keeping it here is what makes P1-1/P1-2/P1-3
// testable without a game process.
//
// THE RULE
// --------
//   * the ClientInstance and its trust level are published TOGETHER. A reader
//     can never observe the old object with the new trust or the reverse.
//   * every change (pointer, trust, invalidation) bumps `generation`. Consumers
//     (render bridge, player, chat, education SceneStack) keep the generation
//     they last acted on and drop their caches when it changes.
//   * a rejected candidate INVALIDATES the publication. A world switch rebuilds
//     the CI; if the new object fails validation, the old (freed) one must not
//     stay published.
//   * revalidating the SAME address after an address reuse is a change too:
//     publish(a, cursor) -> publish(a, full) bumps the generation even though
//     the pointer did not change.
//
#include <cstdint>
#include <mutex>

namespace mc::instance {

    enum class Trust {
        none,    // nothing published
        cursor,  // slot shape only (cursor grab/release)
        full,    // ClientInstance vtable matches the profile
    };

    [[nodiscard]] inline const char* trustName(Trust t) noexcept {
        switch (t) {
            case Trust::full:   return "full";
            case Trust::cursor: return "cursor";
            case Trust::none:   break;
        }
        return "none";
    }

    struct Snapshot {
        void*         ci{};
        Trust         trust{Trust::none};
        // True when the instance was observed from an IN-GAME UI context. A
        // menu-screen context (P1-8) may hand over another object; publishing it
        // for LocalPlayer/GuiData would be wrong, so data accessors require it.
        bool          inWorld{false};
        std::uint64_t generation{0};
    };

    class State {
    public:
        State() = default;
        State(const State&)            = delete;
        State& operator=(const State&) = delete;

        [[nodiscard]] Snapshot snapshot() const {
            std::lock_guard<std::mutex> lock(mutex_);
            return Snapshot{ci_, trust_, inWorld_, generation_};
        }

        // Publishes a validated candidate. Returns true when the published pair
        // changed (and the generation advanced).
        bool publish(void* ci, Trust trust, bool inWorld = true) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (ci == ci_ && trust == trust_ && inWorld == inWorld_) return false;
            ci_ = ci;
            trust_ = trust;
            inWorld_ = inWorld;
            ++generation_;
            return true;
        }

        // A candidate failed validation. Whatever was published is invalidated:
        // after a world switch the previous CI belongs to a destroyed instance.
        // Returns true when something was published before.
        bool reject(void* /*candidate*/) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!ci_ && trust_ == Trust::none) return false;
            ci_ = nullptr;
            trust_ = Trust::none;
            inWorld_ = false;
            ++generation_;
            return true;
        }

        // Forgets the instance (eject). Same effect as a rejection.
        bool reset() {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!ci_ && trust_ == Trust::none) return false;
            ci_ = nullptr;
            trust_ = Trust::none;
            inWorld_ = false;
            ++generation_;
            return true;
        }

    private:
        mutable std::mutex mutex_;
        void*              ci_{};
        Trust              trust_{Trust::none};
        bool               inWorld_{false};
        std::uint64_t      generation_{0};
    };

} // namespace mc::instance
