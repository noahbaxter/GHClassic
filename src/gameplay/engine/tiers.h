#pragma once

// A hit's timing tier and a song's tally of them: what the popups name
// (ui/judgements.h) and a best keeps (save/best.h).

#include <array>
#include <cmath>
#include <cstdint>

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

    struct Tally
    {
        std::array<int, kLabels> counts{};
        double offsets = 0.0; // their sum, ms, early below zero
        int hits = 0;
        // Sustains come to, and how much of each was held, 0 to 1, summed.
        int sustains = 0;
        double held = 0.0;

        void hit(float offsetMs)
        {
            ++counts[of(offsetMs)];
            offsets += offsetMs;
            ++hits;
        }
        void sustain(double share)
        {
            ++sustains;
            held += share;
        }

        // Hundredths of a percent: judgement 1 3, 2 2, 3 1, else 0 a note, and
        // 3 a sustain by how long it was held.
        uint32_t accuracy() const
        {
            const double earned = 3 * counts[kJudgement1] + 2 * counts[kJudgement2] + counts[kJudgement3] + 3.0 * held;
            const int possible = 3 * (hits + counts[kMissed] + sustains);
            return possible > 0 ? static_cast<uint32_t>(std::lround(10000.0 * earned / possible)) : 0u;
        }

        // How clean a full combo was: 3 every hit judgement 1, 2 every one 2
        // or better, else 1; 2 and 3 with every sustain held.
        uint32_t clear() const
        {
            if (counts[kJudgement3] + counts[kJudgement4] + counts[kJudgement5] + counts[kDropped] > 0)
                return 1u;
            return counts[kJudgement2] > 0 ? 2u : 3u;
        }
    };
}
