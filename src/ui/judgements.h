#pragma once

// judgements: a label popping up at each player's highway for every hit by
// its timing, for every note passed unplayed, and for every sustain held
// to its end or let go early, while the judgements setting is on.
// Counted either way, for {ghc_judgements count <label> [player]}.

#include "addresses.h"
#include "gameplay/engine/tiers.h"

class PS2Runtime;

namespace gh2::judgements
{
    void install(PS2Runtime &runtime, const Addresses &addresses);
    // Player's song so far, or as it ended.
    tiers::Tally tally(int player);
}
