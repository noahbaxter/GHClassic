#pragma once

namespace gh2::update
{
    // Asks GitHub whether a newer release of this build's track is out, and
    // if one is offers it to the player in the system's own dialog: ignore
    // it, download this platform's file of it straight away, or open its
    // page on GitHub. True when they took either, the browser then opened on
    // it: the game should not start. A build that is no release (its version
    // is no tag) does not ask.
    bool offer();
}
