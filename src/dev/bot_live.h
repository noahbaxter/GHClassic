#pragma once

// bot_live: a guitarist on the computer's clock, to measure how a press's
// real moment and the song time it is judged at differ.
//
//   {ghc_bot_live <device>}   from the gems a second on, a thread plays player
//                         0's guitar track on that scripted device (input.h):
//                         each gem's frets and a strum at the moment its
//                         music is mixed, read off the audio's played
//                         position (song_time.h), not off any frame.
//   {ghc_bot_live report}     the hits so far, as the song's end prints them
//   {ghc_bot_live frame_judge}  presses judged on the frame's time, as GH2 did
//                         (press_time.h), to measure against
//   {ghc_bot_live keep_stalls}  presses near a frame over 100 ms measured, not set
//                         aside, and each such frame's printed: a scenario's
//                         own (stall)s
//   {ghc_bot_live sound_probe}, {ghc_bot_live sound_report}  macOS, the game's sound
//                         on --audio-device "BlackHole 2ch": clicks on the
//                         song's timeline heard back on its input, each one's
//                         arrival against the song clock, beside the host's
//                         own figure (host/audio.h). 50.1 ms heard to 53.3
//                         figured, 2026-12-15.
//
// Each hit is logged with the song time it was judged at and the song time
// its press really had (the heard positions around it, fitted to a line),
// and at the song's end their difference as count, mean, spread and range:
// 0 everywhere is a judge on the computer's clock.

#include "addresses.h"

class PS2Runtime;

namespace gh2::bot_live
{
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
