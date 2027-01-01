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

    // Song ms a bit changed at, if the port's last read gave that change, else
    // NaN. Fixed at the read, so a replay can store it. Game thread.
    float changedMs(int port, uint16_t bit);

    // The song clock's ms (the latency shift in) a bit changed at in the
    // port's last read, else NaN. A replaying run gives the log's.
    float pressMs(int port, uint16_t bit);

    // The song clock's ms no press on `bits` still to be read comes before,
    // where that is earlier than the frame's `now`, else NaN. Game thread. A
    // replaying run gives the log's, for the frame's calls before its read.
    float pressesKnownMs(int port, uint16_t bits, float now);

    // Every seat's buttons held now, a scripted run's too.
    uint16_t buttonsDown();

    // The bit for an action by its name (host/bindings.h), or for up, down,
    // left or right; 0 for anything else.
    uint16_t padButton(const std::string &name);
}
