#pragma once

// settings.ini's song_loading, the screens between the menus and a song, and
// {ghc_loading <part>} for the scripts: whether boot, song_loading or saving
// is authentic (settings::authentic).
//
// Authentic, a song's loading poster, and meta_loading_screen going back to
// the menus, are up long enough to be seen, what comes next loading behind
// them: each counts as still leaving until then (GHScreen::Exiting, which a
// screen change waits on, the poster drawn meanwhile). GH1's poster has its
// knobs to turn (gh1/menus.dta). A button pressed while one is up lets it go
// as soon as what follows has loaded.
//
// Fast, a change to a poster from the menus goes to the song's screen, a
// change to meta_loading_screen goes where it would have gone, and no change
// out of the menus waits for their music to fade (MetaPanel::Exiting, a
// second whatever else there is to wait for).

#include "addresses.h"

class PS2Runtime;

namespace gh2::loading
{
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
