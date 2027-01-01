#pragma once

// A line along a custom song's run of taps, from each to the next, as later
// games draw it (highway/extended/guitar/tap_line.cpp).

#include "addresses.h"

class PS2Runtime;

namespace gh2::guitar
{
    void installTapLine(PS2Runtime &runtime, const Addresses &addresses);

    // Seat `seat`'s line (settings.h's kRope*): its profile's own, else the
    // tap_rope setting.
    int seatTapRope(int seat);
}
