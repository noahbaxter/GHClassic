#pragma once

// The game judging runs: GHC_JUDGE with a replay (dev/run_log.h), or run
// after run with GHC_JUDGE_SERVE (scenarios/judge_serve.dta). ghc-server's
// tools make its judge's snapshots with it and check its verdicts against it.
// Not in player builds.
//
// Once the song's first poll is in, the rest of the log goes in one
// GamePanel::Poll, frame by frame, with only what plays a song run: each pad
// read through JoypadPoll (0x2a9a50), the real input path, each poll through
// GamePanel::Poll (0x106e30) with PlayerMatcher::GetSongMs answering the
// logged time. No venue, no drawing, no sound, no clock. Then the result
// printed.

#include "addresses.h"

class PS2Runtime;

namespace gh2::judge
{
    // After run_log's, which reads the replay it judges.
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
