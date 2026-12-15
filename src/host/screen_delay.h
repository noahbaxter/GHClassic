#pragma once

// A frame's time from its song clock read to the display showing it, as the
// driver reports it (VK_GOOGLE_display_timing on MoltenVK, VK_KHR_present_wait
// elsewhere). It changes per launch under FIFO (27 or 53 ms on the Mac), so it
// is measured live. A display's own lag and a windowless run read 0.

#include <atomic>
#include <cstdint>

namespace gh2::screen_delay
{
    // Render thread or its present waiter.
    void shown(uint64_t clockNs, uint64_t shownNs);

    // Median of recent frames in ms, 0 until there are enough. Any thread.
    float ms();

    // Used in place of the measured delay while not negative (hidden runs).
    inline std::atomic<float> forcedMs{-1.0f};
}
