#pragma once

// Each hit's offset: the song ms it was judged at minus its gem's, negative
// early. Per player, this song's, in order. ui/judgements.h shows them.

#include "addresses.h"

#include <cstdint>
#include <vector>

class PS2Runtime;

namespace gh2::hit_offset
{
    std::vector<float> offsets(int player);
    // Whether a gem, by its tick, is played at all: in practice only the
    // sections picked are (content/practice_sounds.cpp). None set, all are.
    inline bool (*isPlayed)(int32_t tick) = nullptr;
    // Called with each hit's player and offset, on the game thread.
    inline void (*onOffset)(int player, float offsetMs) = nullptr;
    // A log line per player with hits: count, mean, median, SD, early, late.
    void report();
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
