#pragma once

#include "addresses.h"
#include "gameplay/engine/note_engine.h"
#include "save/best.h"
#include "save/store.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

class PS2Runtime;
struct R5900Context;

namespace gh2::save
{
    // A game's songs, which the high score table holds whichever game is
    // played: each starts on that game's five names (its locale's
    // highscore_dummy_0..4), and their scores go in [<game> scores ...].
    // Before the game boots.
    void addScoreSongs(const std::string &game, const std::vector<std::string> &songs,
                       const std::array<std::string, 5> &names);

    // Another game's own save folder on a PCSX2 card. An import takes its
    // songs' high scores from it, and an export writes them into it, keeping
    // the rest of a save already there or else starting one of no progress.
    struct CardGame
    {
        std::string game;     // its sections' name, as addScoreSongs's
        std::string dir;      // config/mc.dta's base_dir: BASLUS-21224
        bool gh1Layout;       // GH1's save (save/gh1_stream.h), else GH2's, as the 80s keeps
        uint32_t dataSize;    // its save file, written whole
        std::vector<uint8_t> iconSys;
        std::string iconFile; // gh.icn
        std::vector<uint8_t> icon;
    };
    void addCardGame(CardGame game);

    // Read and write `path` in place of the user data directory's save.bin.
    void usePath(const std::string &path);
    // `file` beside save.bin, or beside --save's file, so a test run keeps
    // its own.
    std::string besideSave(const std::string &file);
    // Saves succeed without writing the save file or a card: the run leaves
    // the player's save as it found it.
    void keepInMemory();
    // Load the saves on this PCSX2 card (.ps2) instead, making them save.bin:
    // GH2's whole, and every added game's high scores.
    void importCard(const std::string &path);
    // Write the saves to this PCSX2 card after the load and each save,
    // formatting a new card if there is none. settings.ini's export_card does
    // the same to GHClassic.ps2 beside save.bin.
    void exportCard(const std::string &path);

    // Any game's careers, as the save's sections hold them: the songs band
    // `slot` (from 0) has passed in `game`'s on each difficulty, easy first,
    // and the songs any band has unlocked there on any. A song is passed
    // once it has stars, and unlocked only as progress: a fresh campaign's
    // own open songs are in neither.
    // With an engine, its career alone (note_engine.h), else every engine's.
    std::array<std::set<std::string>, 4> passedSongs(const std::string &game, int slot,
                                                     std::optional<NoteEngine> engine = std::nullopt);
    // The same, those full combo'd: every gem hit and the streak never
    // broken, so no overstrum either (Player::Penalize, 0x1114c0, ends it),
    // which the game's gold (every gem hit, CampaignState::FinishSong
    // 0x131ee0) does not ask. Bonus songs too. GH Classic's own, as
    // fc.<song> in the band's section for the difficulty, which the game's
    // save keeps for it unread, and quickplay's (keepQuickplayFullCombo).
    // Guitar's alone, as a career is.
    std::array<std::set<std::string>, 4> fullComboSongs(const std::string &game, int slot,
                                                        std::optional<NoteEngine> engine = std::nullopt);
    // A full combo on `song` by band `slot` (from 0) on `difficulty` (easy
    // 0), in the career being played under the engine judging.
    void keepFullCombo(int slot, int difficulty, const std::string &song);
    // One in quickplay, which has no band: fc.<song> in [quickplay <game>
    // <difficulty>], the song's own game under the engine judging, or
    // [quickplay <game>+<part> <difficulty>] on another part than guitar.
    // Counted with every band's (fullComboSongs, hasFullCombo).
    void keepQuickplayFullCombo(int difficulty, const std::string &song, const std::string &part);
    // Whether `song`'s `part` has been full combo'd on `difficulty` under
    // the engine judging: by any band in its game's career, or in quickplay.
    bool hasFullCombo(const std::string &song, int difficulty, const std::string &part = "guitar");
    std::set<std::string> unlockedSongs(const std::string &game);
    // Whether any band has unlocked that item, of any kind, in `game`'s
    // career under any engine: an outfit or guitar bought.
    bool unlockedItem(const std::string &game, const std::string &item);

    // The note engine picked (note_engine.h), by name as state.ini keeps it:
    // empty for none.
    std::string keptEngine();
    void keepEngine(const std::string &engine);

    // A campaign switch (content/campaigns.h), either side of the Campaign
    // being rebuilt. leaveGame puts the career as it stands into the save's
    // sections, in memory, where the next save writes it and the two above
    // read it. enterGame takes the new Campaign as `game`'s fresh one and
    // loads that game's career from its own sections, and keeps `game` as
    // the last. reloadGame loads the same game's again, from the sections
    // of the note engine judging now: around a change of engine, after
    // leaveGame.
    // The game whose menus were last up, which the next boot opens with:
    // state.ini's, else the save's (read from disk before the boot loads
    // it); gh2 for neither. Kept in state.ini beside save.bin.
    std::string lastGame();
    void keepLastGame(const std::string &game);
    // Where the menus were left, kept in state.ini by section and key for
    // the next boot to open on: empty when it holds none.
    std::string state(const std::string &section, const std::string &key);
    std::map<std::string, std::string> stateSection(const std::string &section);
    void keepState(const std::string &section, const std::string &key, const std::string &value);

    // A section of the save's, as kept: the disk's where no save has loaded
    // yet. keepSection changes one of GH Classic's own, apart from the
    // careers, at once in the save on disk as well; where there is none yet,
    // the game's first save carries it.
    const Section *keptSection(const std::string &name);
    void keepSection(const std::string &name, const std::function<void(Section &)> &change);
    // Every one of GH Classic's own whose name starts with `prefix` gone, as
    // keepSection would.
    void dropSections(const std::string &prefix);

    // Every song's best (save/best.h), as profile `profile` (from 0) keeps
    // it, in solo or a multiplayer mode (bestSection). A best kept is the
    // better of it and the one there. Guests' go in [best], the computer's,
    // and a guest has none of their own.
    std::optional<Best> keptBest(const std::string &key, std::optional<int> profile, const std::string &mode = "");
    void keepBest(const std::string &key, std::optional<int> profile, const Best &best, const std::string &mode = "");
    // What the song lists show: `profile`'s own solo best, or with none the
    // best of everyone's here, guests' too. Every start begins signed out.
    std::optional<Best> localBest(const std::string &key, std::optional<int> profile);
    // Whether anyone here has full combo'd `song` (as playedKey takes it)
    // on `difficulty`, on either controller.
    bool anyFullCombo(const std::string &song, const std::string &difficulty);
    // The game a song is from, as addScoreSongs named it; the career's own
    // where none did.
    std::string gameOfSong(const std::string &song);

    void leaveGame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void enterGame(const std::string &game, uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);
    void reloadGame(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime);

    void install(PS2Runtime &runtime, const Addresses &addresses);
}
