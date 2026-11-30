#pragma once

// How a seat's gems are drawn, a profile pref kept by name: Venue is the art
// the highway loaded with (stock), Engine the art of the note engine judging,
// GH2's or GH1's art whichever highway it is (GH1's needs its disc), Flat one
// solid color, Eyeball GH2's unused gem_eyeball.tex, Wire each gem's edges as
// thin bars. Each is drawn in the seat's colors (highway/fret_colors.h).

#include "highway/fret_colors.h"
#include "render/frame.h"

#include <string_view>

namespace gh2
{
    enum NoteStyle : int
    {
        kNoteVenue,
        kNoteEngine,
        kNoteGh2,
        kNoteGh1,
        kNoteFlat,
        kNoteEyeball,
        kNoteWire,
        kNoteStyles,
    };
    int seatNoteStyle(int seat);
    void keepSeatNoteStyle(int seat, int style);
    bool hasGh1Gems();
    // A seat's style as drawn: Engine as the judging engine's art.
    int drawnNoteStyle(int seat);
    // Whether a style draws gems other than as the highway loaded them.
    bool restyles(int style);

    // How the track being drawn looks.
    struct TrackLook
    {
        int style;
        NoteColors colors;
    };
    // A pass of a gem or sustain as `look`'s style draws it, true if that is
    // all of it; `meshOf` and `matOf` what its mesh and material are pieces
    // of. Its art may be swapped with false returned, for its colors to go
    // on as ever.
    bool drawStyled(const TrackLook &look, std::string_view mesh, std::string_view mat, NotePiece meshOf,
                    NotePiece matOf, DrawCall &draw);
}
