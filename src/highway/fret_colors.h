#pragma once

// A profile's colors: which of nine each of the five frets, its open notes
// and its star power are drawn in, kept by name in [profile N prefs] as
// colors = violet green red yellow blue orange stock (open, the frets, star
// power), so the menu's order can change and a save's colors stay. Looks
// alone: nothing here reaches judging or which board a score files under.

#include "addresses.h"
#include "render/frame.h"
#include "render/scene.h"

#include <array>
#include <cstdint>
#include <string>

class PS2Runtime;

namespace gh2
{
    // The colors to pick from, as the menu lists them: paint, never a fret.
    namespace palette
    {
        enum : int
        {
            kStock = -1, // star power's own cyan, in place of one of the nine
            kRed,
            kOrange,
            kYellow,
            kGreen,
            kBlue,
            kIndigo,
            kViolet,
            kWhite,
            kBlack,
            kCount,
        };
    }

    // What a piece of the track is part of: a fret's note, one across every
    // lane (an open), or neither. `index` is which, the first fret 0.
    struct NotePiece
    {
        enum Kind
        {
            kNone,
            kFret,
            kOpen,
        };
        Kind kind = kNone;
        int index = 0;

        explicit operator bool() const { return kind != kNone; }
    };

    // The palette color of each.
    struct NoteColors
    {
        std::array<int, 5> frets;
        std::array<int, 1> opens;
        int starPower; // its meter, notes and effects

        int of(NotePiece piece) const
        {
            const auto at = static_cast<size_t>(piece.index);
            return piece.kind == NotePiece::kOpen ? opens[at] : frets[at];
        }
        bool operator==(const NoteColors &) const = default;
    };

    // Seat `seat`'s color on a row of the menu (the open, the frets, star
    // power): its profile's, the stock one for a guest or a profile with
    // none kept.
    int seatColor(int seat, int row);
    void keepSeatColor(int seat, int row, int color);
    // A whole set at once, as the save words it.
    void applySeatColors(int seat, const std::string &set);
    // Whether notes change for star power, in its color (cyan for
    // stock). Off, they keep their frets' colors through it. On unless kept.
    bool seatStarNotes(int seat);
    void keepSeatStarNotes(int seat, bool on);

    // A color's hue in degrees, and how much of a texel's value it keeps.
    struct ColorLook
    {
        float hue, value;
    };
    ColorLook colorLook(int color);
    // `rgb` in `color`, its greys and white lips left, its value lifted as a
    // lit gem's shading would.
    void liftToColor(float *rgb, int color);
    // What a piece's color says it is: grey, an open's purple, star power's
    // cyan, or a lane's own.
    enum class Tint
    {
        kGrey,
        kOpen,
        kStar,
        kLane,
    };
    Tint tintOf(const float *rgb);

    // The menu's preview (content/preview_song.h), its track drawn in this
    // seat's colors; -1 once it goes.
    void previewFretColors(uint8_t *rdram, int seat);
    // The seat whose track is being drawn, -1 outside one.
    int drawingTrackSeat();
    // The seat whose profile a player's track goes by: under the menu's
    // preview, its one track is the previewing seat's.
    int trackSeat(int player);

    // A pass of `mesh` on `mat` in the color its fret has on the track being
    // drawn, or its star meter's. Its geometry is replaced only where its
    // vertices carry the color; the caller puts `draw.mesh` back.
    void tintFretDraw(uint8_t *rdram, uint32_t mesh, uint32_t mat, DrawCall &draw);
    // A pass of a particle system on `mat`, its color in its vertices: the
    // star meter's, or a track's star power flames.
    void tintMeterParticles(uint8_t *rdram, uint32_t mat, DrawCall &draw);
    // The 360's board lights (wood_track_surface.env) on the track being
    // drawn: their star power cyan, as it swings while on, its color.
    void tintBoardLight(Environ &board);
    // The color of a note's lane band for the player.
    void tintBandColor(int player, NotePiece note, float *rgb);
    // How an open's flames on the track being drawn differ from stock: false
    // for not at all, else the turn, saturation and value for setDrawHue.
    bool openFlameTurn(float &degrees, float &saturation, float &value);
    // And under star power, star power's: its color, or stock's cyan; false
    // while it is off.
    bool starFlameTurn(float &degrees, float &saturation, float &value);

    void installFretColors(PS2Runtime &runtime, const Addresses &addresses);
}
