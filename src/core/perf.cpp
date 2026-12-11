//
// Moonlit Client - performance counters (see perf.hpp)
//
#include "perf.hpp"

#include "log.hpp"

#include <windows.h>

#include <algorithm>
#include <format>
#include <string>

namespace mc::perf {

    namespace {
        constexpr std::uint64_t kDumpMs = 5000;
        std::uint64_t g_lastDumpMs{};
        std::uint64_t g_prevDumpMs{};   // for the interval length (log/s, input/s)

        // `exchange(0)` returns everything accumulated since the previous dump and
        // resets it, which is exactly the interval delta.
        [[nodiscard]] std::uint64_t take(std::atomic<std::uint64_t>& counter) {
            return counter.exchange(0, std::memory_order_relaxed);
        }
    } // namespace

    void setEnabled(bool on) {
        g_enabled.store(on, std::memory_order_relaxed);
        g_lastDumpMs = 0;
        g_prevDumpMs = 0;
    }

    void tick(const char* ui) {
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        ++g_frames;
        const std::uint64_t now = GetTickCount64();
        if (g_lastDumpMs == 0) g_lastDumpMs = now;
        if (now - g_lastDumpMs >= kDumpMs) {
            g_lastDumpMs = now;
            dump(ui);
        }
    }

    void dump(const char* ui) {
        if (!g_enabled.load(std::memory_order_relaxed)) return;
        const std::uint64_t nowMs = GetTickCount64();
        const std::uint64_t intervalMs =
            g_prevDumpMs == 0 ? kDumpMs : std::max<std::uint64_t>(nowMs - g_prevDumpMs, 1);
        g_prevDumpMs = nowMs;

        const std::uint64_t frames = take(g_frames);
        const std::uint64_t f = frames > 0 ? frames : 1;

        const std::uint64_t vq = take(g_vq);
        const std::uint64_t logs = take(g_logs);
        const std::uint64_t allocOwn = take(g_allocOwn);
        const std::uint64_t allocGame = take(g_allocGame);
        const std::uint64_t fill = take(g_fillCmd);
        const std::uint64_t text = take(g_textCmd);
        const std::uint64_t item = take(g_itemCmd);
        const std::uint64_t inputCalls = take(g_inputCalls);
        const std::uint64_t inputUs = take(g_inputUs);
        const std::uint64_t flushUs = take(g_flushUs);
        const std::uint64_t ownUs = take(g_ownUs);
        const std::uint64_t flushCalls = take(g_flushCalls);
        const std::uint64_t flushCtxUs = take(g_flushCtxUs);
        const std::uint64_t flushFillUs = take(g_flushFillUs);
        const std::uint64_t flushItemUs = take(g_flushItemUs);
        const std::uint64_t flushTextUs = take(g_flushTextUs);
        const std::uint64_t ownMax = g_ownMaxUs.exchange(0, std::memory_order_relaxed);

        const double perFrame = 1.0 / static_cast<double>(f);
        const double ms = perFrame / 1000.0;
        log::info(
            "perf[{}]: frames={} own={:.3f}/{:.3f}ms flush={:.3f}ms | "
            "cmd/f fill={:.1f} text={:.1f} item={:.1f} | alloc/f own={:.1f} game={:.1f} | "
            "vq/f={:.1f} log/s={:.1f} input/s={:.1f} ({:.3f}ms)",
            ui, frames, static_cast<double>(ownUs) * ms,
            static_cast<double>(ownMax) / 1000.0, static_cast<double>(flushUs) * ms,
            static_cast<double>(fill) * perFrame, static_cast<double>(text) * perFrame,
            static_cast<double>(item) * perFrame, static_cast<double>(allocOwn) * perFrame,
            static_cast<double>(allocGame) * perFrame, static_cast<double>(vq) * perFrame,
            static_cast<double>(logs) * 1000.0 / static_cast<double>(intervalMs),
            static_cast<double>(inputCalls) * 1000.0 / static_cast<double>(intervalMs),
            inputCalls != 0 ? static_cast<double>(inputUs) / static_cast<double>(inputCalls) /
                                  1000.0
                            : 0.0);
        // Second line: the flush breakdown, so "flush=8ms" can be attributed.
        log::info(
            "perf-sub[{}]: flush calls/f={:.1f} ctx={:.3f} fill={:.3f} item={:.3f} "
            "text={:.3f}ms", ui, static_cast<double>(flushCalls) * perFrame,
            static_cast<double>(flushCtxUs) * ms, static_cast<double>(flushFillUs) * ms,
            static_cast<double>(flushItemUs) * ms, static_cast<double>(flushTextUs) * ms);
    }

} // namespace mc::perf
