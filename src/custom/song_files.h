#pragma once

// A custom song as the game reads it: its entry in the game's config while
// its row is near the list's window, and its files, songs/<id>/<id>.mid
// and the rest, and its album art, made from its folder when the game first
// reads them.

#include "custom/library.h"
#include "online/board_client.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class PS2Runtime;
struct R5900Context;

namespace gh2::custom
{
    // The window's songs into the config before the list reads them, and
    // the longest unlisted out where there are too many (setlists::Live's
    // ready).
    void readyEntries(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const std::vector<std::string> &ids);

    // The song being started, kept in the config and named by
    // playingSong() until the next: its files for `part` (custom/songs.h
    // base).
    std::string startSong(const std::string &id, std::shared_ptr<const Song> song, Part part);
    std::shared_ptr<const Song> playingSong();

    // Its chart file and song.ini as the online service's judge reads them, a
    // package's song.ini made from its tags.
    board_client::Chart sentChart(const Song &song);
    // Its name on the online boards: its chart's MD5, then what of its
    // song.ini changes how the chart plays, "-h<HOPO threshold>" where that is
    // not the engine's own and "-s103" for star power on note 103
    // (ghc-server's run.js, customSong, makes the same of what it judged).
    std::string boardName(const Song &song);

    // Its files served as the game asks for them (ark::addMaker).
    void installSongFiles();
}
