#pragma once

// Each hit's offset: the song ms it was judged at minus its gem's, negative
// early. Per player, this song's, in order. ui/judgements.h shows them.

#include "addresses.h"

#include <vector>

class PS2Runtime;

namespace gh2::hit_offset
{
    std::vector<float> offsets(int player);
    // Called with each hit's player and offset, on the game thread.
    inline void (*onOffset)(int player, float offsetMs) = nullptr;
    // A log line per player with hits: count, mean, median, SD, early, late.
    void report();
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
