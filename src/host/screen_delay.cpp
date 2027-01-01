#include "host/screen_delay.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>

namespace gh2::screen_delay
{
    namespace
    {
        constexpr uint32_t kLeast = 15;      // frames before any answer
        constexpr float kStallMs = 250.0f;   // longer: a stall, not the pipeline

        std::mutex s_mutex;
        std::array<float, 61> s_ms{}; // the last frames shown
        uint32_t s_count = 0;
        std::atomic<float> s_median{0.0f};
    }

    void shown(uint64_t clockNs, uint64_t shownNs)
    {
        if (clockNs == 0u || shownNs <= clockNs)
            return;
        const float ms = static_cast<float>(shownNs - clockNs) / 1.0e6f;
        if (ms > kStallMs)
            return;
        std::lock_guard lock(s_mutex);
        s_ms[s_count++ % s_ms.size()] = ms;
        if (s_count < kLeast)
            return;
        std::array<float, 61> sorted = s_ms;
        const size_t n = std::min<size_t>(s_count, sorted.size());
        std::nth_element(sorted.begin(), sorted.begin() + n / 2u, sorted.begin() + n);
        s_median.store(sorted[n / 2u], std::memory_order_relaxed);
    }

    float ms()
    {
        const float forced = forcedMs.load(std::memory_order_relaxed);
        return forced >= 0.0f ? forced : s_median.load(std::memory_order_relaxed);
    }
}
