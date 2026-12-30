#pragma once

// judgements: a label popping up at each player's highway for every hit by
// its timing, for every note passed unplayed, and for every sustain held
// to its end or let go early, while the judgements setting is on.
// Counted either way (gameplay/engine/tally.h), for
// {ghc_judgements count <label> [player]}.

#include "addresses.h"

class PS2Runtime;

namespace gh2::judgements
{
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
