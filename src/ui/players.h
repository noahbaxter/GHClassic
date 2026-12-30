#pragma once

#include <string>

class PS2Runtime;

namespace gh2
{
    // Who holds each seat, along the top of the menus, and Multiplayer's
    // screen as where players join (dta/players.dta): P2 with Start, yellow
    // moving a player up a seat, and no mode until two have. And who
    // each player is (dta/profiles.dta, save/profiles.h).
    void installPlayers(PS2Runtime &runtime);

    // A seat as a player is shown it ahead of what holds it: "P1  ".
    std::string seatTag(int seat);
}
