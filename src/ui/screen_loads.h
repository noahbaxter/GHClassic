#pragma once

// What a menu screen change loads, kept and quick.
//
// A screen loads its panels as it comes (UIScreen::LoadPanels, 0x2134a0) and
// the one it left lets its own go (UnloadPanels, 0x213508), each panel freed
// once no screen holds it (UIPanel::CheckUnload, 0x20e0d0): every change into
// a picker loaded it again, its models read as the screen faded out. Here a
// menu panel no screen holds stays loaded while the menus are up (the meta
// panel, which every menu screen has and no song's does), and all are let go
// with meta, as a song loads. One kept whose (file ...) names another scene
// by the time a screen loads it again (the song list's, by setlist) is let go
// first and loads that.
//
// And the game's own work in a change and in loading is charged the host's
// time, not a PS2's (EeScheduler::setHostPaced): its code runs some three
// times faster than its cycles count for, and the scheduler slept the
// difference away after, the frame late. GHScreen's Enter and Exit and
// LoadMgr::Poll run unpaced as well, for a recording, whose clock stands
// still while the game works.

#include "addresses.h"

#include <cstdint>

class PS2Runtime;

namespace gh2::screen_loads
{
    void install(PS2Runtime &runtime, const Addresses &addresses);

    // Whether a screen of the menus is up, or being left: meta loaded.
    bool menusUp(uint8_t *rdram);
}
