#pragma once
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <utility>

namespace OSF::Util {
    // Process-local monotonic nanoseconds. Exposed through services for cross-plugin deadlines.
    inline std::uint64_t MonotonicNs() {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    inline std::uint64_t MonotonicMs() { return MonotonicNs() / 1000000; }

    // Frame time in milliseconds, for deadlines judged on engine frames. The frame hook advances it
    // once per frame and each frame counts at most maxStepMs, so a pause, focus loss or long hitch
    // cannot consume a deadline. Active time also stands still while suspended (a save window).
    // Any thread may read; every read within one frame agrees.
    class FrameTime {
    public:
        explicit FrameTime(std::uint64_t maxStepMs = 100, std::function<std::uint64_t()> source = MonotonicMs) :
            m_source(std::move(source)), m_maxStep(maxStepMs) {}
        // The process clock, advanced by the frame hook.
        static FrameTime& Get() {
            static FrameTime clock;
            return clock;
        }
        // Frame hook only, once per frame.
        void Advance() {
            const auto raw = m_source();
            if (m_last && raw > m_last) {
                const auto step = std::min(raw - m_last, m_maxStep);
                m_now.fetch_add(step, std::memory_order_relaxed);
                if (!m_suspended.load(std::memory_order_relaxed)) m_active.fetch_add(step, std::memory_order_relaxed);
            }
            m_last = std::max(m_last, raw);
        }
        std::uint64_t Now() const { return m_now.load(std::memory_order_relaxed); }
        std::uint64_t ActiveNow() const { return m_active.load(std::memory_order_relaxed); }
        void SetSuspended(bool suspended) { m_suspended.store(suspended, std::memory_order_relaxed); }
    private:
        std::function<std::uint64_t()> m_source;
        std::uint64_t m_maxStep, m_last{};
        std::atomic<std::uint64_t> m_now{}, m_active{};
        std::atomic<bool> m_suspended{};
    };
}
