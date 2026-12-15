#pragma once

#include "addresses.h"

#include <cstdint>
#include <string>

class PS2Runtime;

namespace gh2
{
    void installPad(PS2Runtime &runtime, const Addresses &addresses);

    // Buttons a scripted run holds on P1's port (libpad bits, active high),
    // pressed on top of its seat's. Another seat's are a scenario's device
    // in it (input.h).
    void setScriptedPad(uint16_t pressed);

    // How far down a scripted run holds the whammy, 0 to 1 (0 lets go).
    void setScriptedWhammy(float down);

    // The song's ms (gameplay/engine/song_time.h) when a libpad bit last
    // went down or up on a port, as the game's read of that port found it:
    // worked out once, at the read that first saw the change, so a press is
    // judged at one value a run's log can keep and a replay put back. NaN
    // if never, or with no song's music to time it by. Game thread.
    float changedMs(int port, uint16_t bit);

    // Every seat's buttons held now, a scripted run's too.
    uint16_t buttonsDown();

    // The bit for an action by its name (host/bindings.h), or for up, down,
    // left or right; 0 for anything else.
    uint16_t padButton(const std::string &name);
}
