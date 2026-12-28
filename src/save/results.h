#pragma once

// Each song won, alone in quickplay or a career or in a multiplayer mode,
// kept as each player's best (save/best.h) under the note engine played, by
// its game and name or as another module names it, as the profile each seat
// plays as (save/profiles.h).

#include "addresses.h"

#include <functional>
#include <optional>
#include <string>

class PS2Runtime;

namespace gh2::save
{
    // Songs another module knows better: its name in [best] and the part
    // played (custom songs by their chart, played as guitar or bass); none
    // for any other song.
    struct NamedSong
    {
        // `lead` is the part the song's guitar side is, whatever instrument
        // is picked now: guitar, coop or rhythm, or bass of a song with
        // nothing else.
        std::string song, part, lead;
        // Its name on the online boards (custom/song_files.h, boardName).
        std::function<std::string()> online;
    };
    void nameSongs(std::function<std::optional<NamedSong>(const std::string &song)> namer);
    bool isNamed(const std::string &song);

    // [best]'s key for `song` played now on `difficulty` (easy .. expert),
    // as `part` where no namer says otherwise, on `controller`: gamepad for
    // a seat in pad mode (seatController), else guitar. At another speed than
    // 100% the key ends in it, ".s150", each speed's runs kept apart.
    std::string playedKey(const std::string &song, const std::string &difficulty, const std::string &part = "guitar",
                          const std::string &controller = "guitar");
    // The same for the online board a run of it is on.
    std::string onlineKey(const std::string &song, const std::string &difficulty, const std::string &part,
                          const std::string &controller);
    // The online board of `song` as a board screen picks it, not as it is
    // played now: `part` is "guitar" for the song's own (a named song's lead)
    // or its second part's name, on `controller`, the GH1 engine or GH2's,
    // at `speed` percent.
    std::string boardKey(const std::string &song, const std::string &difficulty, const std::string &part,
                         const std::string &controller, bool gh1, int speed);
    // The controller seat `seat` plays on, as playedKey takes it.
    std::string seatController(int seat);
    // The one its online board is kept by: a keyboard too, whose bests here
    // are with the guitar's.
    std::string onlineController(int seat);

    void installResults(PS2Runtime &runtime, const Addresses &addresses);
}
