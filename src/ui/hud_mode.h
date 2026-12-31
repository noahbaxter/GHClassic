// How much a player's HUD shows (the hud setting, a profile's own over it):
// minimal, the highway alone; normal, the game's; extended, with the note
// streak and the song progress bar. The hit labels and offsets show in any,
// each on its own. {ghc_hud mode <seat>} and {ghc_hud ms <seat>} read a seat's,
// {ghc_hud extended} whether any playing seat's is, and {ghc_hud_apply} puts
// a change up at once.

#pragma once

#include "addresses.h"
#include "ps2_runtime.h"

namespace gh2::hud_mode
{
    constexpr int kMinimal = 0, kNormal = 1, kExtended = 2;

    int of(int seat);
    bool anyExtended();
    bool ms(int seat); // the seat's offsets asked for

    void install(PS2Runtime &runtime, const Addresses &addresses);
}
