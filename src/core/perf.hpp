#pragma once
//
// Moonlit Client - lightweight performance counters (opt-in)
// ----------------------------------------------------------
// Everything here is behind the `perf` flag (MoonlitFlags.txt: `perf=1`), which
// defaults to OFF. When it is off each hook is a relaxed atomic load and a
// predictable branch, i.e. effectively free -- that is the point: the counters
// must not become the thing they measure.
//
// The counters are DELTAS per dump interval (5 s) divided by the frames in that
// interval, so the numbers are directly comparable between runs and conditions.
//
// What is counted (the brief's minimum set):
//   * own frame time (pre + post work) and the draw flush, average and max
//   * draw commands per frame, split Fill / Text / Item
//   * allocations per frame: our own (string copies in the command queue) vs the
//     GAME allocator (tagbuild::gameAllocate)
//   * log lines per second
//   * VirtualQuery-backed checks per frame (mem::isReadable / isWritable /
//     safeRead)
//   * input hook callbacks per second and their average cost
//
#include <atomic>
#include <chrono>
#include <cstdint>

namespace mc::perf {

    // Inline variables (C++17): the counters live in this header so a translation
    // unit that only calls an inline hook (log.cpp, memory.cpp, tagbuild.cpp) does
    // not have to link perf.cpp. The test executables link a subset of the sources
    // and must keep building.
    inline std::atomic<bool>          g_enabled{false};
    inline std::atomic<std::uint64_t> g_vq{0};
    inline std::atomic<std::uint64_t> g_logs{0};
    inline std::atomic<std::uint64_t> g_allocOwn{0};
    inline std::atomic<std::uint64_t> g_allocGame{0};
    inline std::atomic<std::uint64_t> g_fillCmd{0};
    inline std::atomic<std::uint64_t> g_textCmd{0};
    inline std::atomic<std::uint64_t> g_itemCmd{0};
    inline std::atomic<std::uint64_t> g_inputCalls{0};
    inline std::atomic<std::uint64_t> g_inputUs{0};
    inline std::atomic<std::uint64_t> g_frames{0};
    inline std::atomic<std::uint64_t> g_flushUs{0};
    inline std::atomic<std::uint64_t> g_ownUs{0};
    inline std::atomic<std::uint64_t> g_ownMaxUs{0};
    // Sub-sections of the flush (see the breakdown in the dump line).
    inline std::atomic<std::uint64_t> g_flushCalls{0};
    inline std::atomic<std::uint64_t> g_flushCtxUs{0};
    inline std::atomic<std::uint64_t> g_flushFillUs{0};
    inline std::atomic<std::uint64_t> g_flushItemUs{0};
    inline std::atomic<std::uint64_t> g_flushTextUs{0};

    void setEnabled(bool on);

    // Inline so that a translation unit which only samples a counter does not have
    // to link perf.cpp (the test executables link a subset of the sources).
    [[nodiscard]] inline bool enabled() noexcept {
        return g_enabled.load(std::memory_order_relaxed);
    }

    // Monotonic microseconds. std::chrono::steady_clock is QueryPerformanceCounter
    // on Windows, which is what the frame budget needs.
    [[nodiscard]] inline std::uint64_t nowUs() noexcept {
        using namespace std::chrono;
        return static_cast<std::uint64_t>(
            duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
    }

    inline void vq() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_vq.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void logLine() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_logs.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void allocOwn() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_allocOwn.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void allocGame() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_allocGame.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void fillCmd() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_fillCmd.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void textCmd() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_textCmd.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void itemCmd() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_itemCmd.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void inputHook(std::uint64_t us) noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_inputCalls.fetch_add(1, std::memory_order_relaxed);
            g_inputUs.fetch_add(us, std::memory_order_relaxed);
        }
    }
    inline void flushTime(std::uint64_t us) noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_flushUs.fetch_add(us, std::memory_order_relaxed);
        }
    }
    inline void ownTime(std::uint64_t us) noexcept {
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        g_ownUs.fetch_add(us, std::memory_order_relaxed);
        std::uint64_t previous = g_ownMaxUs.load(std::memory_order_relaxed);
        while (us > previous &&
               !g_ownMaxUs.compare_exchange_weak(previous, us,
                                                 std::memory_order_relaxed)) {
        }
    }

    // Flush breakdown: which call, and which section of it, costs the time.
    // `section`: 0 = context/vtable validation, 1 = fills, 2 = icons, 3 = text.
    inline void flushCall() noexcept {
        if (g_enabled.load(std::memory_order_relaxed)) {
            g_flushCalls.fetch_add(1, std::memory_order_relaxed);
        }
    }
    inline void flushSection(int section, std::uint64_t us) noexcept {
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        auto& counter = section == 0   ? g_flushCtxUs
                        : section == 1 ? g_flushFillUs
                        : section == 2 ? g_flushItemUs
                                       : g_flushTextUs;
        counter.fetch_add(us, std::memory_order_relaxed);
    }

    // Called once per rendered frame. Increments the frame counter and dumps one
    // line every DUMP_MS when enabled; a single relaxed load when disabled.
    // `ui` names the condition ("none" / "clickgui" / "items") so the logged
    // numbers can be compared between the three states the brief asks for.
    void tick(const char* ui = "auto");

    // Writes one summary line (also called from tick). `ui` names the condition
    // the numbers were taken in ("none" / "clickgui" / "items").
    void dump(const char* ui);

} // namespace mc::perf
