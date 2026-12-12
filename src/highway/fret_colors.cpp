// Each fret's color is drawn by name: GH2's lane pieces are green_, red_ and
// so on (gems, HOPO tops, stars), or their materials are (tails and their
// glows, smashers, now rings), the tap pieces are tap_ and the same, and an
// open's are open_ (its sustains on tail_white). A pass of one, while a track
// with colors of its own is drawn (Track::Draw, one a player), has its
// texture, material color and any vertex colors turned to that color, greys
// and white lips left; an open's only where it is purple, so its star power
// cyan stays. Star power's cyan pieces, and the blue HOPO top every lane
// wears under star power, stay.
//
// The star power meter is the materials below in a BandStarMeterDir, on the
// HUD a Dir for each meter: Face-Off's are star_meter_2p_1 and 2, and co-op's
// one shared meter is P1's on its left half and P2's on its right.

#include "highway/fret_colors.h"

#include "guest.h"
#include "highway/gem_looks.h"
#include "highway/note_styles.h"
#include "highway/preview_frame.h"
#include "hook.h"
#include "milo/layout.h"
#include "render/frame.h"
#include "render/hsv.h"
#include "render/recolored.h"
#include "save/profiles.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <sstream>
#include <string_view>
#include <tuple>
#include <unordered_map>

namespace gh2
{
    namespace
    {
        const Addresses *s_addresses = nullptr;

        using namespace palette;
        constexpr const char *kPref = "colors";
        constexpr const char *kStarNotesPref = "star_notes";
        constexpr NoteColors kStockColors = {{kGreen, kRed, kYellow, kBlue, kOrange}, {kViolet}, kStock};
        // What GH2's art calls each fret, whatever color it is drawn in.
        constexpr std::string_view kFretArt[kStockColors.frets.size()] = {"green", "red", "yellow", "blue", "orange"};
        struct Color
        {
            std::string_view name;
            ColorLook look; // the frets' hues (tap_pieces' own) and an open's
            float ring[3];  // its smasher ring's ink
        };
        // Indigo is darker as well as between blue and violet, so it reads
        // apart from both. The rings are the five stock lanes' own materials
        // (now_ring_*), and the rest as pale as green's and blue's are.
        constexpr Color kColors[kCount] = {
            {"red", {0.0f, 1.0f}, {1.0f, 0.0f, 0.0f}},
            {"orange", {30.0f, 1.0f}, {1.0f, 0.57f, 0.09f}},
            {"yellow", {55.0f, 1.0f}, {1.0f, 0.88f, 0.32f}},
            {"green", {120.0f, 1.0f}, {0.38f, 0.99f, 0.54f}},
            {"blue", {215.0f, 1.0f}, {0.38f, 0.71f, 0.99f}},
            {"indigo", {248.0f, 0.8f}, {0.45f, 0.34f, 0.8f}},
            {"violet", {kOpenHue, 1.0f}, {0.79f, 0.38f, 0.99f}},
            {"white", {0.0f, 1.0f}, {1.0f, 1.0f, 1.0f}},
            {"black", {0.0f, 0.2f}, {0.2f, 0.2f, 0.2f}},
        };
        constexpr std::string_view kStockWord = "stock";
        // The menu's rows, and the save's words: the open, the frets, star
        // power.
        constexpr int kStarRow = 6, kRows = 7;
        // Paler than this is a lip or a highlight, and stays. An open's
        // purple is within this many sixths of its hue.
        constexpr float kGrey = 0.12f, kOpenReach = 0.75f, kCyanReach = 0.35f;
        // Fire's middle (orange), which an open's flames turn from.
        constexpr float kFireHue = 30.0f;
        constexpr float kStarSaturation = 0.85f;
        // Star power's effects: within this many sixths of its cyan, short
        // of the blue lane's hue, and how far their value is lifted.
        constexpr float kFxReach = 0.55f, kLift = 0.6f;
        // An open's star power streak, which fades through blue into its
        // purple: as far as that blue, short of the purple.
        constexpr float kStreakReach = 1.17f;
        // A turned color's saturation raised to this, so one color reads the
        // same on every lane's art and an open's.
        constexpr float kEvenSaturation = 0.4f;
        constexpr uint32_t kTrackConfig = 0x28u;
        constexpr int kPlayers = 2;
        // What of a star meter's Dir carries its color: not its chrome, glass
        // or label.
        constexpr std::string_view kMeterMats[] = {"amp_inside", "amp_tube_glow", "amp_end_star", "amp_glass_black",
                                                   "coop_sp_",   "star_glow",     "lightning"};

        // The track being drawn (Track::Draw): how it looks, whether any of
        // it differs from stock, whether its star power is on, its seat and
        // its side rails (Track +0x84).
        TrackLook s_look{kNoteVenue, kStockColors};
        bool s_tinting = false, s_drawingBonus = false;
        int s_drawingSeat = -1;
        uint32_t s_drawingRails = 0u;
        int s_previewSeat = -1;
        std::array<bool, kPlayers> s_bonus{};
        std::array<int, kPlayers> s_meters{kStock, kStock};
        // What each mesh or material is a piece of, till the track goes; each
        // material's meter seat, -1 for none.
        std::unordered_map<uint32_t, NotePiece> s_pieces;
        std::unordered_map<uint32_t, int> s_meterSeats;
        // Each fret's own smasher ring art, as last drawn.
        std::array<std::shared_ptr<const TextureData>, kStockColors.frets.size()> s_ringArt;

        // A note's star power piece: its cyan star, or a gem or tail of
        // star power's. Not the rails, flames or lightning.
        bool starNote(std::string_view name)
        {
            return name.rfind("cyan_", 0u) == 0u ||
                   (name.find("bonus") != std::string_view::npos &&
                    (name.find("gem") != std::string_view::npos || name.rfind("tail_", 0u) == 0u));
        }

        // A star power phrase's effect, drawn with or without star power on:
        // star_base, star2, sparkle, smash_combo_lightning, and its sustains'
        // glow, tail_glow_tight until held, then tail_glow_star.
        bool starEffect(std::string_view name)
        {
            return name.find("star") != std::string_view::npos || name.find("sparkle") != std::string_view::npos ||
                   name.find("lightning") != std::string_view::npos || name == "tail_glow_tight.mat";
        }

        int colorNamed(std::string_view name)
        {
            for (int c = 0; c < kCount; ++c)
                if (kColors[c].name == name)
                    return c;
            return -1;
        }

        int &rowColor(NoteColors &colors, int row)
        {
            return row == 0 ? colors.opens[0] : row == kStarRow ? colors.starPower : colors.frets[static_cast<size_t>(row - 1)];
        }

        NoteColors parsed(const std::string &text)
        {
            NoteColors colors = kStockColors;
            std::istringstream words(text);
            std::string word;
            for (int row = 0; row < kRows && words >> word; ++row)
                if (const int color = colorNamed(word); color >= 0)
                    rowColor(colors, row) = color;
                else if (row == kStarRow && word == kStockWord)
                    colors.starPower = kStock;
            return colors;
        }

        NoteColors seatColors(int seat)
        {
            const auto profile = save::seatProfile(seat);
            const auto kept = profile ? save::profilePrefText(*profile, kPref) : std::nullopt;
            return kept ? parsed(*kept) : kStockColors;
        }

        // What of a pass turns: all of it, an open's purple, star power's
        // cyan, or that and the blue an open's streak fades through; the
        // last three kinds lifted, as cyan stays bright where the same value
        // of orange is brown.
        enum Only : int
        {
            kAll = 0,
            kPurple = 1,
            kCyanLifted = 2,
            kAllLifted = 3,
            kStreak = 4,
        };

        void turn(float *rgb, int color, int only)
        {
            const Hsv hsv = toHsv(rgb);
            if (hsv.s < kGrey || (only == kPurple && std::fabs(hsv.sixths - kOpenHue / 60.0f) > kOpenReach) ||
                (only == kCyanLifted && std::fabs(hsv.sixths - kStarPowerHue / 60.0f) > kFxReach) ||
                (only == kStreak && std::fabs(hsv.sixths - kStarPowerHue / 60.0f) > kStreakReach))
                return;
            const float v = (only >= kCyanLifted ? std::pow(hsv.v, kLift) : hsv.v) * kColors[color].look.value;
            if (color == kWhite || color == kBlack)
                rgb[0] = rgb[1] = rgb[2] = v;
            else // the blue lane's art and an open's are paler than the rest
                fromHsv(kColors[color].look.hue / 60.0f, std::pow(hsv.s, kEvenSaturation), v, rgb);
        }

        std::shared_ptr<const TextureData> turned(const std::shared_ptr<const TextureData> &texture, int color,
                                                  int only)
        {
            static Recolored<std::pair<int, int>> s_turned;
            return s_turned(texture, {color, only}, [&](float *rgb) { turn(rgb, color, only); });
        }

        void turnPass(DrawCall &draw, int color, bool vertices, int only)
        {
            turn(draw.material.color, color, only);
            if (draw.material.texture)
                draw.material.texture = turned(draw.material.texture, color, only);
            if (vertices && draw.mesh)
            {
                auto copy = std::make_shared<MeshData>(*draw.mesh);
                for (Vertex &v : copy->verts)
                    turn(v.color, color, only);
                draw.mesh = std::move(copy);
            }
        }

        // A star power piece: its color is mostly its material's, a pale
        // cyan over a near-grey texture, so a plain turn comes out muddy. A
        // tinted material takes the color full, at its brightness.
        void turnStar(DrawCall &draw, int color)
        {
            float *const rgb = draw.material.color;
            const bool tinted = toHsv(rgb).s >= kGrey;
            const float v = std::max({rgb[0], rgb[1], rgb[2]}) * kColors[color].look.value;
            turnPass(draw, color, true, kAllLifted);
            if (!tinted)
                return;
            if (color == kWhite || color == kBlack)
                rgb[0] = rgb[1] = rgb[2] = v;
            else
                fromHsv(kColors[color].look.hue / 60.0f, kStarSaturation, v, rgb);
        }

        // What a name is a piece of, star power's none.
        NotePiece pieceNamed(std::string_view name)
        {
            if (name == "tail_white.mat" || name == "tail_purple.mat")
                return {NotePiece::kOpen};
            NotePiece piece;
            for (size_t at = 0; at <= name.size();)
            {
                const size_t end = std::min(name.find_first_of("_.", at), name.size());
                const std::string_view word = name.substr(at, end - at);
                if (word == "cyan" || word == "bonus" || word == "on")
                    return {};
                if (word == "open")
                    piece = {NotePiece::kOpen};
                for (size_t f = 0; f < std::size(kFretArt) && !piece; ++f)
                    if (word == kFretArt[f])
                        piece = {NotePiece::kFret, static_cast<int>(f)};
                at = end + 1u;
            }
            return piece;
        }

        NotePiece pieceOf(uint8_t *rdram, uint32_t object)
        {
            const auto [it, fresh] = s_pieces.try_emplace(object);
            if (fresh)
                it->second = pieceNamed(objectName(rdram, object));
            return it->second;
        }

        // Whether the song is co-op's: GameConfig's mode Symbol, +0x3c
        // (SongProvider::GetHighScore, 0x117b38).
        bool coop(uint8_t *rdram)
        {
            const uint32_t config = load<uint32_t>(rdram, s_addresses->theGameConfig);
            const uint32_t mode = config ? load<uint32_t>(rdram, config + 0x3cu) : 0u;
            return mode != 0u && std::string_view(reinterpret_cast<const char *>(getMemPtr(rdram, mode))) == "multi_coop";
        }

        // The seat whose meter `mat` colors, -1 for none: a player's own,
        // by its Dir's last digit (BandStarMeterDir1, star_meter_2p_1 and 2
        // in Face-Off). Co-op has the band's one meter (in its Dir 2): each
        // side's engage light its player's (coop_sp_*_lft, _rgt), the rest
        // both's, kBandMeter (splitBandMeter). An ObjectDir's first word is
        // its Hmx::Object.
        constexpr int kBandMeter = 2;
        int meterSeat(uint8_t *rdram, uint32_t mat)
        {
            const auto [it, fresh] = s_meterSeats.try_emplace(mat, -1);
            if (!fresh)
                return it->second;
            const uint32_t dir = load<uint32_t>(rdram, mat + ::milo::object::kDir);
            const std::string_view name = dir ? objectName(rdram, load<uint32_t>(rdram, dir)) : "";
            const std::string_view own = objectName(rdram, mat);
            if ((name.find("StarMeter") == std::string_view::npos && name.rfind("star_meter_2p_", 0u) != 0u) ||
                std::none_of(std::begin(kMeterMats), std::end(kMeterMats),
                             [&](std::string_view from) { return own.rfind(from, 0u) == 0u; }))
                return it->second;
            if (own.find("_lft") != std::string_view::npos)
                it->second = 0;
            else if (own.find("_rgt") != std::string_view::npos)
                it->second = 1;
            else if (coop(rdram))
                it->second = kBandMeter;
            else
                it->second = name.back() == '2' ? 1 : 0;
            return it->second;
        }

        // The color `mat` is drawn in as a star meter's, kStock for its
        // own; the band's, P1's.
        int meterColor(uint8_t *rdram, uint32_t mat)
        {
            if (s_previewSeat < 0 && s_meters[0] == kStock && s_meters[1] == kStock)
                return kStock;
            const int seat = meterSeat(rdram, mat);
            if (seat < 0)
                return kStock;
            return s_previewSeat >= 0 ? seatColors(s_previewSeat).starPower
                                      : s_meters[static_cast<size_t>(seat == kBandMeter ? 0 : seat)];
        }

        // A piece of co-op's one meter, which stands in the middle of the
        // screen: P1's color left of the middle and P2's right of it, each
        // half drawn on its own, the right one added here.
        void splitBandMeter(DrawCall &draw)
        {
            if (draw.camera >= building().cameras.size())
                return;
            DrawCall right = draw;
            const auto half = [](DrawCall &d, float from, float to)
            {
                Camera camera = building().cameras[d.camera];
                camera.clip[0] = std::max(camera.clip[0], from);
                camera.clip[2] = std::min(camera.clip[2], to);
                d.camera = internCamera(camera);
            };
            half(draw, 0.0f, 0.5f);
            half(right, 0.5f, 1.0f);
            if (s_meters[0] != kStock)
                turnPass(draw, s_meters[0], false, false);
            if (s_meters[1] != kStock)
                turnPass(right, s_meters[1], false, false);
            building().draws.push_back(std::move(right));
        }

        // A smasher's ring is two passes: a shared texture in its material's
        // color, then art of its fret's own, red's and orange's darker than
        // the rest. So a color's ring is the fret's it is stock on, whichever
        // fret wears it; a color stock on none starts from green's.
        void tintRing(size_t fret, int color, DrawCall &draw)
        {
            const bool tinted = toHsv(draw.material.color).s >= kGrey;
            if (!tinted && draw.material.texture)
                s_ringArt[fret] = draw.material.texture;
            const auto &stock = kStockColors.frets;
            if (color == stock[fret])
                return;
            const auto own = std::find(stock.begin(), stock.end(), color);
            const bool stockColor = own != stock.end();
            if (tinted)
            {
                if (!stockColor && draw.material.texture)
                    draw.material.texture = turned(draw.material.texture, color, kAll);
                std::copy(kColors[color].ring, kColors[color].ring + 3, draw.material.color);
                return;
            }
            const auto &art = s_ringArt[stockColor ? static_cast<size_t>(own - stock.begin()) : 0u];
            const auto from = art ? art : draw.material.texture;
            if (from)
                draw.material.texture = stockColor ? from : turned(from, color, kAll);
        }

        // A tail or glow: an open's lends the middle lane's material, its
        // purple in its vertices, and star power's cyan is in them too.
        void tintTail(NotePiece piece, int color, DrawCall &draw)
        {
            const bool stock = color == kStockColors.of(piece);
            const int open = s_look.colors.opens[0];
            const bool openStock = open == kStockColors.opens[0];
            if (stock && openStock && s_look.colors.starPower == kStock)
                return;
            if (!stock)
                turnPass(draw, color, false, piece.kind == NotePiece::kOpen);
            if (!draw.mesh)
                return;
            auto copy = std::make_shared<MeshData>(*draw.mesh);
            for (Vertex &v : copy->verts)
            {
                const Tint tint = tintOf(v.color);
                if (tint == Tint::kOpen)
                {
                    if (!openStock)
                        turn(v.color, open, true);
                }
                else if (tint == Tint::kStar)
                {
                    if (s_look.colors.starPower != kStock)
                        turn(v.color, s_look.colors.starPower, false);
                }
                else if (!stock && piece.kind == NotePiece::kFret)
                    turn(v.color, color, false);
            }
            draw.mesh = std::move(copy);
        }

        // Track::Draw, each player's track in turn.
        PS2Runtime::RecompiledFunction s_trackDraw = nullptr;
        void trackDraw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            const int player = static_cast<int>(runtime->callGuestFunction(
                rdram, ctx, s_addresses->trackConfigPlayer, {args.a[0] + kTrackConfig}));
            args.restore(ctx);
            const int seat = trackSeat(player);
            if (s_previewSeat >= 0 && player == 0)
            {
                previewTrackDrawn(rdram, ctx, runtime, args.a[0]);
                args.restore(ctx);
            }
            s_look = {drawnNoteStyle(seat), seatColors(seat)};
            s_tinting = s_look.colors != kStockColors || restyles(s_look.style);
            const bool seated = player >= 0 && player < kPlayers;
            s_drawingBonus = seated && s_bonus[static_cast<size_t>(player)];
            if (seated)
                s_meters[static_cast<size_t>(player)] = s_look.colors.starPower;
            s_drawingSeat = seat;
            s_drawingRails = load<uint32_t>(rdram, args.a[0] + 0x84u);
            callOriginal(rdram, ctx, runtime, s_addresses->trackDraw, s_trackDraw);
            s_drawingSeat = -1;
            s_drawingRails = 0u;
            s_tinting = false;
        }

        // NowBar::SetBonus(bool), a player's star power on or off.
        struct BonusTag;
        void onBonus(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            const int player = static_cast<int>(runtime->callGuestFunction(
                rdram, ctx, s_addresses->trackConfigPlayer, {load<uint32_t>(rdram, args.a[0] + nowBar::kConfig)}));
            if (player >= 0 && player < kPlayers)
                s_bonus[static_cast<size_t>(player)] = args.a[1] != 0u;
            args.restore(ctx);
        }

        // NowBar::Hit(float, int gem, bool bonus, PhraseState): the bonus its
        // GemManager's (+0x2f4), which keeps it off where the notes keep
        // their colors (setBonusGems); its flames star power's while its own
        // star power is on.
        struct NowBarHitTag;
        void onNowBarHit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (GPR_U32(ctx, 6) != 0u)
                return;
            const EntryArgs args(ctx);
            const int player = static_cast<int>(runtime->callGuestFunction(
                rdram, ctx, s_addresses->trackConfigPlayer, {load<uint32_t>(rdram, args.a[0] + nowBar::kConfig)}));
            args.restore(ctx);
            if (player >= 0 && player < kPlayers && s_bonus[static_cast<size_t>(player)])
                SET_GPR_U32(ctx, 6, 1u);
        }

        // GemManager::SetBonusGems(bool, const PlayerState &), every gem on
        // the track star power's or not, then its now bar (+0x2ec), and the
        // sparkle it goes on with: for a seat whose notes keep their colors,
        // the gems left not, the now bar and sparkle as ever, so every other
        // effect is star power's. Scoring is the Player's, and never asks it.
        PS2Runtime::RecompiledFunction s_setBonusGems = nullptr;
        void setBonusGems(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t returnTo = GPR_U32(ctx, 31);
            const EntryArgs args(ctx);
            const int player = static_cast<int>(runtime->callGuestFunction(
                rdram, ctx, s_addresses->trackConfigPlayer, {load<uint32_t>(rdram, args.a[0] + gemManager::kConfig)}));
            args.restore(ctx);
            const bool keep = args.a[1] != 0u && !seatStarNotes(trackSeat(player));
            if (keep)
                SET_GPR_U32(ctx, 5, 0u);
            callOriginal(rdram, ctx, runtime, s_addresses->gemManagerSetBonusGems, s_setBonusGems);
            if (!keep)
                return;
            runtime->callGuestFunction(rdram, ctx, s_addresses->nowBarSetBonus, {load<uint32_t>(rdram, args.a[0] + 0x2ecu), 1u});
            runtime->callGuestFunction(rdram, ctx, s_addresses->gemManagerStartBonusSparkle, {args.a[0]});
            ctx->pc = returnTo;
        }

        void trackGone(uint8_t *, R5900Context *, PS2Runtime *, uint32_t)
        {
            s_pieces.clear();
            s_meterSeats.clear();
            s_bonus.fill(false);
            s_meters.fill(kStock);
            s_ringArt.fill(nullptr);
        }

        // Fire turned to a color, for setDrawHue.
        void flameTurn(int color, float &degrees, float &saturation, float &value)
        {
            const bool grey = color == kWhite || color == kBlack;
            degrees = grey ? 1.0f : std::fmod(kColors[color].look.hue - kFireHue + 360.0f, 360.0f);
            // A turn of 0 is none at all: red's, a hair off it.
            degrees = degrees == 0.0f ? 0.5f : degrees;
            saturation = grey ? 0.0f : 1.0f;
            value = kColors[color].look.value;
        }
    }

    int seatColor(int seat, int row)
    {
        NoteColors colors = seatColors(seat);
        return row >= 0 && row < kRows ? rowColor(colors, row) : kStock;
    }

    void keepSeatColor(int seat, int row, int color)
    {
        const auto profile = save::seatProfile(seat);
        if (!profile || row < 0 || row >= kRows || color < (row == kStarRow ? kStock : 0) || color >= kCount)
            return;
        NoteColors colors = seatColors(seat);
        rowColor(colors, row) = color;
        std::string text;
        for (int r = 0; r < kRows; ++r)
        {
            const int c = rowColor(colors, r);
            text += (text.empty() ? "" : " ") + std::string(c == kStock ? kStockWord : kColors[c].name);
        }
        save::keepProfilePrefText(*profile, kPref, text);
    }

    void applySeatColors(int seat, const std::string &set)
    {
        if (const auto profile = save::seatProfile(seat))
            save::keepProfilePrefText(*profile, kPref, set);
    }

    bool seatStarNotes(int seat)
    {
        const auto profile = save::seatProfile(seat);
        const auto kept = profile ? save::profilePref(*profile, kStarNotesPref) : std::nullopt;
        return !kept || *kept != 0;
    }

    void keepSeatStarNotes(int seat, bool on)
    {
        if (const auto profile = save::seatProfile(seat))
            save::keepProfilePref(*profile, kStarNotesPref, on ? 1 : 0);
    }

    ColorLook colorLook(int color)
    {
        return kColors[color].look;
    }

    void liftToColor(float *rgb, int color)
    {
        turn(rgb, color, kAllLifted);
    }

    Tint tintOf(const float *rgb)
    {
        const Hsv hsv = toHsv(rgb);
        if (hsv.s < kGrey)
            return Tint::kGrey;
        if (std::fabs(hsv.sixths - kOpenHue / 60.0f) <= kOpenReach)
            return Tint::kOpen;
        if (std::fabs(hsv.sixths - kStarPowerHue / 60.0f) <= kCyanReach)
            return Tint::kStar;
        return Tint::kLane;
    }

    void previewFretColors(uint8_t *rdram, int seat)
    {
        s_previewSeat = seat;
        startPreviewFrame(rdram, seat >= 0);
        s_pieces.clear();
        s_meterSeats.clear();
        s_ringArt.fill(nullptr);
    }

    int drawingTrackSeat()
    {
        return s_drawingSeat;
    }

    int trackSeat(int player)
    {
        return s_previewSeat >= 0 && player == 0 ? s_previewSeat : player;
    }

    void tintFretDraw(uint8_t *rdram, uint32_t mesh, uint32_t mat, DrawCall &draw)
    {
        const uint32_t meshObject = mesh + ::milo::mesh::kObjectBase;
        const std::string_view meshName = objectName(rdram, meshObject), matName = objectName(rdram, mat);
        framePreviewMeterDraw(meshName, rdram, draw);
        if (s_previewSeat < 0 && (s_meters[0] != kStock || s_meters[1] != kStock) &&
            meterSeat(rdram, mat) == kBandMeter)
            return splitBandMeter(draw);
        if (const int meter = meterColor(rdram, mat); meter != kStock)
            return turnPass(draw, meter, false, false);
        // The score's multiplier box, its glow and frame star power's color
        // while it is on.
        if (meshName == "score_mult_glow.mesh" || meshName == "score_mult_frame.mesh")
        {
            const uint32_t dir = load<uint32_t>(rdram, meshObject + ::milo::object::kDir);
            const std::string_view in = dir ? objectName(rdram, load<uint32_t>(rdram, dir)) : "";
            const size_t seat = !in.empty() && in.back() == '2' ? 1u : 0u;
            if (s_bonus[seat] && s_meters[seat] != kStock)
                turnStar(draw, s_meters[seat]);
            return;
        }
        if (!s_tinting || drawStyled(s_look, meshName, matName, pieceOf(rdram, meshObject), pieceOf(rdram, mat), draw))
            return;
        if (s_look.colors.starPower != kStock && (starNote(meshName) || starNote(matName)))
            return turnStar(draw, s_look.colors.starPower);
        // An open's star power pieces (open_pieces.cpp), whether or not it
        // is on: a phrase's streak, and its caps under star power. Their
        // cyan is star power's, beside the open's own purple, turned below.
        if (s_look.colors.starPower != kStock && matName.rfind("open_", 0u) == 0u &&
            (matName.find("streak") != std::string_view::npos || matName.rfind("open_on_", 0u) == 0u))
            turnPass(draw, s_look.colors.starPower, true, kStreak);
        // The track's side rails, a copy of no name (Track +0x84): their
        // glow as star power is ready, or on.
        if (mesh == s_drawingRails && s_look.colors.starPower != kStock)
            return turnPass(draw, s_look.colors.starPower, true, kCyanLifted);
        NotePiece piece = pieceOf(rdram, meshObject);
        // Every fret's HOPO top under star power is this one.
        if (s_drawingBonus && meshName == "blue_hopo.mesh")
        {
            if (s_look.colors.starPower != kStock)
                turnPass(draw, s_look.colors.starPower, false, false);
            return;
        }
        if (!piece)
            piece = pieceOf(rdram, mat);
        if (!piece)
        {
            // Anything else on the track under star power: its cyan, on
            // rails, glows, bolts and flames, but never the board's art.
            // A phrase's own, whether or not it is on: its stars, sparkle
            // and the bolt its last gem sends.
            if (s_look.colors.starPower != kStock && meshName.rfind("track_surface", 0u) != 0u &&
                (s_drawingBonus || starEffect(meshName) || starEffect(matName)))
                turnPass(draw, s_look.colors.starPower, true, kCyanLifted);
            return;
        }
        const int color = s_look.colors.of(piece);
        const bool open = piece.kind == NotePiece::kOpen;
        if (!open && matName.rfind("now_ring_", 0u) == 0u)
            return tintRing(static_cast<size_t>(piece.index), color, draw);
        if (matName.rfind("tail_", 0u) == 0u)
            return tintTail(piece, color, draw);
        if (color != kStockColors.of(piece))
            turnPass(draw, color, false, open);
    }

    void tintMeterParticles(uint8_t *rdram, uint32_t mat, DrawCall &draw)
    {
        if (const int meter = meterColor(rdram, mat); meter != kStock)
            turnPass(draw, meter, true, kAll);
        // A track's flames are one set of particles (flare_up, fuse_burn,
        // smash_ignition), cyan only as star power's or a phrase's, on or
        // off: that cyan turned, the rest left.
        else if (s_tinting && s_look.colors.starPower != kStock)
            turnPass(draw, s_look.colors.starPower, true, kCyanLifted);
    }

    void tintBoardLight(Environ &board)
    {
        if (!s_tinting || s_drawingSeat < 0 || s_look.colors.starPower == kStock)
            return;
        turn(board.ambient, s_look.colors.starPower, kCyanLifted);
        for (uint32_t i = 0; i < 3u; ++i)
        {
            turn(board.color[i], s_look.colors.starPower, kCyanLifted);
            turn(board.pointColor[i], s_look.colors.starPower, kCyanLifted);
        }
    }

    void tintBandColor(int player, NotePiece note, float *rgb)
    {
        const int color = seatColors(player).of(note);
        if (color != kStockColors.of(note))
            turn(rgb, color, false);
    }

    bool openFlameTurn(float &degrees, float &saturation, float &value)
    {
        const int color = s_look.colors.opens[0];
        if (!s_tinting || color == kStockColors.opens[0])
            return false;
        flameTurn(color, degrees, saturation, value);
        return true;
    }

    bool starFlameTurn(float &degrees, float &saturation, float &value)
    {
        if (s_drawingSeat < 0 || !s_drawingBonus)
            return false;
        if (s_look.colors.starPower != kStock)
            return flameTurn(s_look.colors.starPower, degrees, saturation, value), true;
        degrees = kStarPowerHue - kFireHue;
        saturation = value = 1.0f;
        return true;
    }

    void installFretColors(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        replaceKeeping(runtime, addresses.trackDraw, &trackDraw, s_trackDraw);
        EntryHook<BonusTag>::install(runtime, addresses.nowBarSetBonus, onBonus);
        replaceKeeping(runtime, addresses.gemManagerSetBonusGems, &setBonusGems, s_setBonusGems);
        EntryHook<NowBarHitTag>::install(runtime, addresses.nowBarHit, onNowBarHit);
        onTrackGone(trackGone);
    }
}
