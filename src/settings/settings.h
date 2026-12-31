#pragma once

// The player's settings. config/settings.template.ini, compiled in, holds
// each one's default, section and words, and settings.ini is written from it;
// a table entry here holds its kind and what the PS2 did, for the overlay row
// and the "PS2 mode" preset later.

#include <functional>
#include <string>

namespace gh2::settings
{
    enum Key
    {
        kWidescreen,
        kFullscreen,   // as the window last was: kept as it goes in or out, by key or the OS
        kFrameRateCap, // game frames per second, 0 for no cap; never above the display's rate with kVsync
        kVsync,        // presents wait for the display's refresh (FIFO); off, they show at once and may tear
        kMipmaps,   // smaller copies for textures the game shipped without
        kMsaa,      // samples per pixel
        kRenderScale, // drawn at this percent of the window's size each way, then brought to it
        kFrustumCull, // nothing drawn for what its sphere puts off the picture
        kVideoLagMs, // how late the picture reaches the player
        kAudioLagMs, // how late the sound does
        kBandVolume, // the game's own volumes, 0 to 11
        kGuitarVolume,
        kFxVolume,
        kStereo,
        kMaintainPitch, // a song at another speed keeps its pitch (content/song_speed.h)
        kLefty,      // player 1's frets mirrored
        kLeftyP2,
        kTrueLeftyFlip, // a lefty player's guitarist plays left-handed too
        kExportCard, // each save also written to GHClassic.ps2, a PCSX2 card
        kTrackOnAtStart, // the player's track heard before its first hit
        kSustainReleaseMs, // a sustain let go this close to its end stays heard
        kMissMute,   // when a miss or a sustain let go early cuts the played part's track
        kWhammyHold, // a whammy bar held down bends every sustain
        kStrumLimit, // a strum within 52 ms of the last taken is dropped, as retail
        kStarPowerOverlap, // a star phrase finished during star power adds to it
        kHud,         // minimal, normal or extended (ui/hud_mode.h), a profile's own over it
        kJudgements,  // each hit's timing label at the player's highway (ui/judgements.h)
        kJudgementMs, // the last hit's offset and the song's average in ms, on their own
        kTapRope,      // the line joining a run of taps on the track
        kUnlockAll,    // outside a career, every song, venue, guitarist and guitar open
        kNoteSpeedEasy, // Clone Hero's note speed in tenths, on easy and medium
        kNoteSpeedHard, // and on hard and expert
        kHighwayLength, // how far up the track a gem first shows: the game's 110
        kDiscPrefer, // kChd or kIso: the image taken when the disc folder has both
        kCheckUpdates, // a newer release offered when the game starts
        kDiscordStatus, // the song played as the player's status on Discord (online/discord_status.h)
        kBand,       // whose backing band plays: the venue's game's, or one game's everywhere
        kDepthOfField, // the PS2's blur behind what a camera shot looks at
        kBandShadows,  // the band's shadows in GH1's venues: none, the room's as GH1 drew them, or GH2's own
        kSongDefaults, // quickplay plays a song as its own game's guitarist, guitar and venue, unpicked
        kInSongUi,     // outside a career, whose loading, pause, fail, results, tips and highway a song has
        kMenuMusic,    // outside a career, whose menu loops: the theme's, one game's, or every game's
        kMenuMusicOrder, // the loops one after another in order, one over and over, or shuffled
        kVenues,     // outside a career, kSd or kHd: GH2's venues as the PS2 has them, or the 360's
        kCharacters, // its guitarists and band
        kGuitars,
        kHighway,    // its track and fretboards: the venues' choice, or one of its own
        kTemporalAa, // with the 360's lighting, each frame joined to the ones before it: steadier thin edges and highlights
        kHighDetail, // every character drawn as its nearest model, however far off
        kFrameLog,   // frametimes.csv: each presented frame's times and what it did
        kLighting,   // kLastGen: the PS2's lighting wherever the 360's would be
        kPerfOverlay, // host/perf.h's Level: frame times in the picture's corner
        kVectorFonts, // text in the traced fonts drawn from their outlines (render/vector_fonts.h)
        kSongFolders, // text: chart folders custom songs are read from, ';' between (custom/install.h)
        kShowDuplicates, // every copy of a custom chart listed, not just the first by folder
        kDiscSongGuitars, // song defaults give a disc song a guitar by how far into its career it is, not its own (no menu has it)
        kPracticeMetronome, // practice clicks each beat, its bar's first another click (content/practice_sounds.h)
        kPracticeNoteClick, // practice clicks each note as it reaches the strikeline
        kPracticeSoloStems, // practice plays the part alone with drum clicks where it can, else the whole song
        kLoading,     // kLoadingFast or kLoadingAuthentic: what the three below follow on auto
        kBoot,        // a PartLoading: the logos and the intro movie (ui/fast_boot.h)
        kSongLoading, // posters into songs and back to the menus (ui/loading.h)
        kSaving,      // GH2's saving screen, or the card icon in the corner (ui/background_save.h)
        kLadderPinBest, // the in-song ladder's top row your saved best until you pass it (HUD)
        kLadder, // Ladder: the in-song leaderboard ladder while signed in (HUD)
        kKeyCount,
    };

    enum Loading
    {
        kLoadingFast,
        kLoadingAuthentic,
    };

    // kBoot's, kSongLoading's and kSaving's: as kLoading, the PS2's, or ours.
    enum PartLoading
    {
        kPartAuto,
        kPartAuthentic,
        kPartFast,
    };

    enum MenuMusic
    {
        kMusicTheme,
        kMusicGh1,
        kMusicGh2,
        kMusicGh80s,
        kMusicAll,
    };

    enum MenuMusicOrder
    {
        kOrderPlaylist,
        kOrderLoop,
        kOrderShuffle,
    };

    enum InSongUi
    {
        kInSongVenue,
        kInSongGh1,
        kInSongGh2,
        kInSongGh80s,
    };

    enum BandShadows
    {
        kShadowsOff,
        kShadowsClassic,
        kShadowsGh2,
    };

    // kLadder's: the in-song leaderboard ladder.
    enum Ladder
    {
        kLadderOff,
        kLadderMinimal, // the top 5, then your row alone, your place rising
        kLadderFull,    // the runs above you and yours
    };

    // kTapRope's: the line joining a run of taps.
    enum MissMute
    {
        kMissMuteOff,
        kMissMuteStems, // the played part's own track, never a song's only one
        kMissMuteOn,    // and a song's only one, the whole song
    };

    // kTapRope's: the line joining a run of taps.
    enum TapRope
    {
        kRopeOff,
        kRopeLine,  // one line
        kRopeRails, // two white rails with a gap between
    };

    enum Lighting
    {
        kLastGen,
        kNextGen,
    };

    enum DiscFormat
    {
        kChd,
        kIso,
    };

    enum Band
    {
        kBandVenue,
        kBandGh2,
        kBandGh1,
        kBandGh2x, // GH2's members as the 360 has them, whatever the graphics
    };

    // A pick of the pickers', kept here: the PS2's, or the 360 disc's.
    enum Models
    {
        kSd,
        kHd,
    };

    enum Highway
    {
        kHighwayAuto, // as kVenues, where the venue is one of GH2's
        kHighwayClassic,
        kHighwayHd,
    };

    // What the 360 disc has its own of.
    enum Look
    {
        kLookVenue,      // GH2's venues and their crowd
        kLookCharacters, // its guitarists and band
        kLookGuitars,
        kLookHighway,    // its track and fretboards
        kLookUiArt,      // its HUD and menu pictures
        kLookLighting,   // its shading, shadows, bloom, colour and focus blur
    };

    // What is played now, for hd.
    struct Playing
    {
        bool mounted = false;  // the 360 disc is
        bool career = false;   // in a career, which is all its own game's
        bool nextGen = false;  // that career is the 360's
        bool gh2Venue = false; // the venue a song plays in is one of GH2's
        bool inVenue = false;  // a venue is drawn
        bool nextGenSong = false; // a 360 song is up, played with song defaults: its venue (one of GH2's) and guitars are the 360's
    };

    int get(Key key);
    // A text setting's words as written, empty when unset.
    std::string text(Key key);
    // Whether that is the 360's now. A career is its own game's all through.
    // Outside one the models are the pickers' three, the lighting is the
    // venue's (the guitarist's or guitar's on a screen with no venue), and
    // the HUD's and menus' pictures, the same ones drawn larger, are the
    // 360's wherever its disc is mounted; a 360 song played with song
    // defaults has the 360's venue and guitars whatever the pickers say. It
    // can change from one song to the next.
    bool hd(Look look);
    // Whether kBoot, kSongLoading or kSaving is as the PS2 had it, its
    // screens up as long, rather than skipped or cut short.
    bool authentic(Key part);
    // Who says what is played. Until one is given, nothing is the 360's.
    void setPlaying(std::function<Playing()> now);
    // Whether settings.ini holds the key, rather than it taking its default.
    bool isSet(Key key);
    // Snapped to the entry's step and range; written to settings.ini at once.
    void set(Key key, int value);
    // Every setting as `name=value`, space separated, for the log. With
    // `withText` false the words settings (folders, which hold paths) are left
    // out, as in a run sent to the service.
    std::string describe(bool withText = true);
    // The pickers' three, kHighway and kBand taken again from settings.ini
    // when it has been written since last asked: one edited while the game
    // runs counts from the next thing loaded.
    void rereadGraphics();

    // Read and write `path` in place of the user data directory's
    // settings.ini. Before the first get or set.
    void usePath(const std::string &path);

    // Keep everything in `dir` in place of the user data directory: saves,
    // settings, bindings, cards and the log. "stable" is the stable track's
    // own, which a development build of either track can share. Before the
    // first userDataPath.
    void useDataDir(const std::string &dir);

    // `file` in the user data directory, which is made if missing.
    std::string userDataPath(const std::string &file);

    // `file` beside settings.ini, wherever usePath put that.
    std::string besideSettings(const std::string &file);
}
