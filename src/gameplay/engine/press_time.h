#pragma once

// Each press judged at the song time it happened, not its frame's. GH2 reads
// BeatMatcher's now (+0xa4, set by Poll 0x235340) through GetNow (0x38ccc0),
// so around BeatMatcher's press entries (Swing 0x2356b8, FretButtonDown
// 0x235568, FretButtonUp 0x235610, NonStrumSwing 0x2358f0) now is the press's,
// then put back so Poll's frame rules stay on the frame clock.
//
// Traps: TryToHopo (+0x94) and Swing (+0x90) compare to now with ==, so a
// value set this frame moves to the press's ms. A track's presses never go
// back in time (the strum limit and SendMiss's 50 ms assume it). The frame's
// checks (gems passed, a strum's wait for its fret, a chord's for the rest)
// run before presses are read, and its clock can be ahead of theirs, so they
// stop where every press is known. Each press then runs them to its own time.

#include "addresses.h"

class PS2Runtime;

namespace gh2::press_time
{
    // Off judges on the frame's time, for {ghc_bot_live frame_judge}; never a setting.
    inline bool on = true;

    // Install after every other hook on the four entries.
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
