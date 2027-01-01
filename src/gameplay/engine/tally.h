#pragma once

// Each player's song tallied by timing (tiers.h): every hit, every note gone
// by, every sustain held to its end or let go early. Counted here alone, for
// the game and for ghc-server's judge, which compiles this as it is.

#include "addresses.h"
#include "gameplay/engine/tiers.h"

#include <cstdint>

class PS2Runtime;

namespace gh2::tally
{
    // Player's song so far, or as it ended.
    tiers::Tally of(int player);
    // A song starting, or starting over.
    void start();
    void hit(int player, float offsetMs);
    // The player whose presses this TrackWatcherImpl takes, -1 for none: a disc
    // song's bass is watched beside its guitar, which goes unplayed.
    int playerOf(uint8_t *rdram, uint32_t watcher);
    // A label that is no hit's: a miss or a sustain's end.
    void count(int player, tiers::Label label);
    // Told of each label counted, on the game thread, with a hit's offset.
    inline void (*onLabel)(int player, tiers::Label label, float offsetMs) = nullptr;
    // Its hits come from hit_offset's, installed too.
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
