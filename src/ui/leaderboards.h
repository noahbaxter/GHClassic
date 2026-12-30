#pragma once

#include <cstdint>
#include <string>
#include <vector>

class PS2Runtime;

namespace gh2
{
    // The 360's leaderboard screen (ui/dta/leaderboards.dta) on the PS2
    // engine: its scenes converted (gh2x/models.h), its list type from the
    // 360's ui_objects, and {leaderboards ...} in place of the 360's
    // Xbox Live object.
    void installLeaderboards(PS2Runtime &runtime);

    namespace leaderboards
    {
        struct Run
        {
            std::string name;
            uint32_t score;
            int failedAt; // percent through the song, 0 for a passed run, -1 for a failed one with no percent
            bool fullCombo;
            bool mine = false; // your saved best on it
            std::string difficulty; // "expert" to "easy"
            std::string controller; // "guitar", "gamepad" or "keyboard"
        };
        // The passed runs on a song's board as you'd play it now, best
        // first, every difficulty's: on your controller, engine and speed,
        // and of the song's `parts` ("guitar bass"), on `part`. `difficulty`
        // (the game's symbol) is yours, for the stand-in board.
        std::vector<Run> passed(const std::string &song, const std::string &difficulty, const std::string &parts,
                                const std::string &part);
        // Whether that board is still on its way from the service, and its
        // runs again once it is not.
        bool reading();
        std::vector<Run> passed();
        // Your name on the boards.
        const std::string &youName();
        // A name as a board has room for it: the 360's list was laid out
        // for gamertags, 15 characters, longer names cut to that.
        std::string shortName(const std::string &name);
    }
}
