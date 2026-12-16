#include "gameplay/engine/song_time.h"

#include <deque>
#include <mutex>

namespace gh2::song_time
{
    namespace
    {
        constexpr uint64_t kSpanNs = 1000000000ull;  // the positions fitted
        constexpr uint64_t kLeastNs = 250000000ull;  // before any answer
        constexpr float kJumpMs = 50.0f;             // a position this far off the line: a seek, a restart

        struct Heard
        {
            uint64_t ns;
            float ms;
        };

        std::mutex s_mutex;
        uint32_t s_stream = 0u;
        std::deque<Heard> s_heard; // the song stream's, the last second

        bool fit(const std::deque<Heard> &heard, uint64_t ns, double &ms)
        {
            if (heard.size() < 2u || heard.back().ns - heard.front().ns < kLeastNs)
                return false;
            // x relative to `ns` keeps the sums small.
            double n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
            for (const Heard &h : heard)
            {
                const double x = (static_cast<double>(h.ns) - static_cast<double>(ns)) / 1.0e6;
                n += 1.0;
                sx += x;
                sy += h.ms;
                sxx += x * x;
                sxy += x * h.ms;
            }
            const double d = n * sxx - sx * sx;
            if (d <= 0.0)
                return false;
            ms = (sy - (n * sxy - sx * sy) / d * sx) / n;
            return true;
        }
    }

    void songStream(uint32_t streamEE)
    {
        std::lock_guard lock(s_mutex);
        if (streamEE == s_stream)
            return;
        s_stream = streamEE;
        s_heard.clear();
    }

    bool isSong(uint32_t streamEE)
    {
        std::lock_guard lock(s_mutex);
        return streamEE == s_stream;
    }

    void heard(uint32_t streamEE, uint64_t ns, float ms)
    {
        {
            std::lock_guard lock(s_mutex);
            if (streamEE != s_stream)
                return;
            double expected = 0.0;
            if (fit(s_heard, ns, expected) && (ms - expected > kJumpMs || expected - ms > kJumpMs))
                s_heard.clear();
            s_heard.push_back({ns, ms});
            while (ns - s_heard.front().ns > kSpanNs)
                s_heard.pop_front();
        }
        if (onHeard)
            onHeard(ns, ms);
    }

    std::optional<double> at(uint64_t ns)
    {
        std::lock_guard lock(s_mutex);
        double ms = 0.0;
        if (!fit(s_heard, ns, ms))
            return std::nullopt;
        return ms;
    }
}
