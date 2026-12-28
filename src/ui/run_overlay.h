#pragma once

#include "addresses.h"

#include <cstdint>
#include <string>

class PS2Runtime;

namespace gh2::run_overlay
{
    // A solo quickplay song while signed in to the boards: the song's board as
    // a ladder on the score meter that you climb as you score, and each
    // input's count under it (ui/dta/run_overlay.dta). A pause from the first
    // note to the end of the last voids the run, as voidRun does.
    void install(PS2Runtime &runtime, const Addresses &addresses);
    // Whether going to this screen voids the run: a pause, by a player or by
    // a controller unplugged, while player 1's notes are on.
    bool pauseVoids(const std::string &screen);
    // The run void, and why, in your row of the ladder: the first reason stays.
    void voidRun(const std::string &why);
    // Port 0's buttons, each read.
    void pad(uint16_t pressed);
    // A screen gone to.
    void screen(const std::string &name);
}
