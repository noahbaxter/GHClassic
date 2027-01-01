#pragma once

// The custom songs as the game has them now: the catalog every list, file
// and command reads (custom/catalog.h), the instrument quickplay plays, and
// so the part each song plays.

#include "custom/catalog.h"

#include <cstdint>
#include <string>

namespace gh2::custom
{
    // Never destroyed: the scan outlives main's statics.
    Catalog &catalog();

    // The instrument the list is of, guitar, bass or rhythm: on bass or
    // rhythm only the songs with it. And the one played, the list's until
    // play() has a song on another (its menu's, ui/dta/quickplay.dta), and
    // again once the list is back: a song without it plays the part it has.
    void setInstrument(Part part);
    const char *listedName();
    void play(Part part);
    const char *instrumentName();
    // Guitar for any name but those of bass and rhythm.
    Part instrumentNamed(const std::string &name);
    void sortBy(Sort sort);
    // Face-Off's list: every song, by its lead part, whatever the list's instrument.
    void listLeads(bool leads);
    // The list's instrument and sort, kept from run to run in state.ini, [custom].
    void keepListing();

    // A song's lead guitar part, else its bass.
    Part playedPart(uint8_t parts);
    // The part it plays now, as the instrument picked says.
    Part played(const Song &song);
    // A part's stem's name.
    std::string playedStem(Part part);
    // Whether the part it plays has a stem of its own: with none for the song
    // or drums beside it, a guitar.ogg is the whole mix (custom/audio.h).
    bool ownStem(const Song &song);
    // A custom song's id with none, whose track is not to be muted.
    bool wholeMix(const std::string &id);
    // A song's files for that part, songs/<id>/<id>: its own part's there,
    // the bass or rhythm in place of another part's at <id>_bass, _rhythm.
    std::string base(const std::string &id, uint8_t parts, Part part);
}
