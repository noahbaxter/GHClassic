#pragma once

// A hit's timing tier, what the popups name (ui/judgements.h).

#include <cmath>

namespace gh2::tiers
{
    enum Label
    {
        kJudgement1, // a hit by its timing, the closest first
        kJudgement2,
        kJudgement3,
        kJudgement4,
        kJudgement5,
        kMissed,  // a note gone by
        kHeld,    // a sustain held to its end
        kDropped, // one let go early
        kLabels
    };

    // What each is called and the hits it takes, here alone: `key` is its name
    // in script and never shown, `name` the results' and `popup` the
    // highway's, whose letters are drawn from the word
    // (ui/judgement_labels.cpp). `withinMs` is the widest offset it takes,
    // either side.
    constexpr float kAnyHit = 1.0e9f, kNoHit = 0.0f;
    struct Judgement
    {
        const char *key, *name, *popup;
        float withinMs;
    };
    constexpr Judgement kJudgements[kLabels] = {
        {"judgement_1", "MARVELOUS", "MARVELOUS!!!", 20.0f},
        {"judgement_2", "PERFECT", "PERFECT!!", 35.0f},
        {"judgement_3", "GREAT", "GREAT!", 50.0f},
        {"judgement_4", "GOOD", "GOOD", 70.0f},
        {"judgement_5", "ALMOST", "ALMOST", kAnyHit},
        {"judgement_miss", "MISS", "MISS", kNoHit},
        {"judgement_held", "OK", "OK!", kNoHit},
        {"judgement_dropped", "NG", "NG", kNoHit},
    };

    inline Label of(float offsetMs)
    {
        int label = kJudgement1;
        while (label < kJudgement5 && std::fabs(offsetMs) > kJudgements[label].withinMs)
            ++label;
        return static_cast<Label>(label);
    }
}
