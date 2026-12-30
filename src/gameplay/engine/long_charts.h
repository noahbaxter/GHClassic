#pragma once

// Charts past 2^31 / 480 ticks (9,320 beats of a 480 file). GH2's MidiReader::
// ReadEvent (0x304328) makes a file tick a game tick as tick * 480 / division
// in 32 bits, which wraps negative there: the [end] lands before the song and
// it never starts. The ratio is reduced first: the same answer, and no wrap
// until 2^31 ticks for a 480 file.

#include "addresses.h"

class PS2Runtime;

namespace gh2
{
    void installLongCharts(PS2Runtime &runtime, const Addresses &addresses);
}
