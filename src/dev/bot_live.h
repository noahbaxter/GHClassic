#pragma once

// A bot guitarist on the computer's clock: strums each gem as its music is
// mixed, then reports judged minus true song time per hit.
//
//   {ghc_bot_live <device> [player]}  play that player's guitar track on a scripted device
//   {ghc_bot_live report}             the hits so far
//   {ghc_bot_live stop}               stop playing, the gems left go by
//   {ghc_bot_live jitter <ms>}        strum each gem off its time by a normal spread of that sd
//   {ghc_bot_live late_frets <ms>}    the frets that long after each strum or up to 10 ms
//                                 less, a gamepad's chords' after their first, and only at
//                                 the first of two gems under 200 ms apart
//   {ghc_bot_live wait hit|miss}      the longest of those that hit, or the shortest that did not
//   {ghc_bot_live even <ms> <seed>}  strum up to that far off instead, half of them evenly
//                                 and half by the window's edges, and only at the first of
//                                 two gems under 200 ms apart (a pair)
//   {ghc_bot_live edge lone|pair early|late hit|miss}  of those strums on that side, how far
//                                 off the furthest hit was, or the nearest miss
//   {ghc_bot_live frame_judge}       judge on the frame's time, as GH2 did
//   {ghc_bot_live keep_stalls}        measure presses near a frame over 100 ms too
//   {ghc_bot_live sound_probe}, {ghc_bot_live sound_report}  macOS: timeline clicks heard
//                                 back on BlackHole against the figured delay

#include "addresses.h"

class PS2Runtime;

namespace gh2::bot_live
{
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
