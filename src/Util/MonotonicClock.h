#pragma once
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <utility>

namespace OSF::Util {
    // Process-local monotonic nanoseconds. Exposed through services for cross-plugin deadlines.
    inline std::uint64_t MonotonicNs() {
        return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
    inline std::uint64_t MonotonicMs() { return MonotonicNs() / 1000000; }

    // Monotonic milliseconds in which any gap between two reads counts at most maxStepMs.
    // Deadlines checked on engine frames use it so a pause, focus loss or long hitch does not
    // consume them. It only advances when read, so read it on every frame that judges a deadline.
    class StallClampedClock {
    public:
        explicit StallClampedClock(std::uint64_t maxStepMs = 100, std::function<std::uint64_t()> source = MonotonicMs) :
            m_source(std::move(source)), m_maxStep(maxStepMs) {}
        std::uint64_t Now() {
            std::lock_guard lock{m_lock};
            return Advance();
        }
        // While paused (a save window), reads return the time the pause began; the span never counts.
        void SetPaused(bool paused) {
            std::lock_guard lock{m_lock};
            Advance();
            m_paused = paused;
        }
    private:
        std::uint64_t Advance() {
            const auto raw = m_source();
            if (!m_primed) {
                m_primed = true;
                m_value = raw;
            } else if (raw > m_last && !m_paused) {
                m_value += std::min(raw - m_last, m_maxStep);
            }
            m_last = std::max(m_last, raw);
            return m_value;
        }
        std::mutex m_lock;
        std::function<std::uint64_t()> m_source;
        std::uint64_t m_maxStep, m_last{}, m_value{};
        bool m_primed{}, m_paused{};
    };
}
