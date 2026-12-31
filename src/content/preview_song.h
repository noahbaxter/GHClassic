#pragma once

// The song the HIGHWAY menu plays under its list (ui/dta/fret_colors.dta):
// a chart made here, silent, served as songs/ghc_preview/ghc_preview.mid and
// .vgs, and listed nowhere. One section, a three bar pattern played sixteen
// times over: sweeps up the frets and back, each from an open, strummed,
// hammered on, tapped, then a star power phrase. While the tap rope is set the menu has
// its notes come in as one endless tap run instead, and it puts star power
// on and off itself.

#include "addresses.h"

class PS2Runtime;

namespace gh2::preview_song
{
    constexpr const char *kId = "ghc_preview";

    // Whether the menu has it playing, {ghc_preview_song on} to off: the one
    // song a player build lets autoplay (gameplay/engine/no_autoplay.h).
    bool playing();

    // Before songs::install.
    void install();
    // While it plays, the guitar's frets and strums (BeatMatcher's Swing,
    // NonStrumSwing, FretButtonDown and FretButtonUp) go to the menu alone,
    // never to its player, which autoplay plays; a section is played from
    // its start, its notes already on the track, its clock the UI's, never
    // waiting on the audio; and star power, while the menu has it on,
    // neither drains nor gains.
    void installInput(PS2Runtime &runtime, const Addresses &addresses);
}
