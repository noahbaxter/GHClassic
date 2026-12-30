#pragma once

// The game's autosaves are made in one of two ways, by settings.ini's
// `saving`. Both write the same save.bin; what differs is what the player sees:
//
//   true    GH2's own: its full "autosave" screen (mem_card.dta), which the
//           player waits out before the next one
//   false   ours: the next screen at once, and a small icon turning in the
//           bottom right corner while the save is made
//
// campaigns.dta's autosave_goto picks between them. This file is ours alone:
// the icon, and the save's result passed on. It writes nothing itself.
//
// {ghc_save_start <theme>} as a save starts puts up the theme's game's own
// memory card icon (formats/ps2_icon.h, off its disc), for at least three
// seconds and as long as the write takes. The result goes to {ghc_saved
// <result>}: SaveData2 (0x14b5b8) hands it to the UI (UIManager::Handle),
// whose screen is whichever the player is on, so none would hear it. A save
// that failed does bring GH2's screen up, to retry it.
//
// The same icon waits on the board's answer to a run (dev/run_log.cpp):
// once it is in, the icon spins up and turns once, edge on, into GH2's menu
// checkbox, ticked green with a spark behind it and the store's till, or
// crossed red with a shake of the head and the menu's error.

#include "addresses.h"

#include <string>

class PS2Runtime;

namespace gh2::background_save
{
    void install(PS2Runtime &runtime, const Addresses &addresses);

    // On the game's thread. The theme's icon up for a seat's run until its
    // answer comes, then a tick or a cross. Two seats' are side by side.
    void awaitBoard(const std::string &theme, int seat = 0);
    void boardAnswer(bool accepted, int seat = 0);
    // Another song is up: the icons go, their answers no longer waited on.
    void dropBoards();
    // Whether seat 0's checkbox has landed with its answer, or it has no icon
    // waiting on one: what shows the answer in words waits for it.
    bool settled();
}
