#pragma once

#include "addresses.h"

class PS2Runtime;

namespace gh2
{
    // On while {track_remake} makes a song's tracks again where the song has
    // got to: a TrackPanel::Reset that is no new song or restart.
    inline bool remakingTracks = false;

    void installRetrack(PS2Runtime &runtime, const Addresses &addresses);
}
