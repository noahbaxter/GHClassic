#pragma once

#include "addresses.h"

#include <string>

class PS2Runtime;

namespace gh2
{
    // The HUD's messages one at a time in each place they show, each next
    // one waiting its turn; SONG FAILED first.
    void installHudMessages(PS2Runtime &runtime, const Addresses &addresses);

    // `token`'s message in this colour ("<r> <g> <b>", each 0 to 1), not the
    // messages' own.
    void setHudMessageColor(const std::string &token, const std::string &color);

    // The sfx `token`'s message plays as it comes up, where the HUD shows.
    void setHudMessageSound(const std::string &token, const std::string &sound);
}
