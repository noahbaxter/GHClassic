#include "ui/leaderboards.h"
#include "content/song_speed.h"
#include "custom/song_files.h"
#include "custom/songs.h"
#include "custom/text.h"
#include "gameplay/engine/note_engine.h"
#include "online/board_client.h"
#include "save/profiles.h"
#include "save/results.h"

#include "disc/ark.h"
#include "dta.h"
#include "formats/dtb.h"
#include "formats/midi.h"
#include "gh1/scene.h"
#include "gh2x/models.h"
#include "guest.h"
#include "hook.h"
#include "milo/milo.h"
#include "script.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace gh2
{
    namespace
    {
        constexpr uint32_t kProviderText = 0x3773d0u;
        constexpr uint32_t kListDraw = 0x208ca8u; // UIList::DrawShowing(DrawType)
        constexpr uint32_t kProviderData = 4u; // DataProvider's DataArray

        // The 360's two scenes the board is drawn from, shipped apart from
        // the game (mods/ghc/leaderboards), so no 360 disc is needed.
        constexpr const char *kBoardScene = "ghc/leaderboards/leaderboards.milo_xbox";
        constexpr const char *kListScene = "ghc/leaderboards/list_leaderboard.milo_xbox";

        // The 360's UIList type for its rows (ui_objects.dta), its ink the
        // page's whatever the row's state: the bar marks the row.
        constexpr const char *kInk =
            "((normal (normal 0.1 0.1 0.1) (focused 0.1 0.1 0.1) (disabled 0.5 0.5 0.5) (selecting 0.1 0.1 0.1))"
            " (highlight (normal 0.1 0.1 0.1) (focused 0.1 0.1 0.1) (disabled 0.5 0.5 0.5) (selecting 1 0 0)))";

        PS2Runtime::RecompiledFunction s_text = nullptr;
        PS2Runtime::RecompiledFunction s_drawList = nullptr;

        // The list's rows: a DataArray as long as the list, which is how
        // DataProvider counts them, and each row's columns as Symbols.
        constexpr uint32_t kColumns = 4u; // rank, name, score, difficulty
        uint32_t s_array = 0u;
        std::vector<uint32_t> s_cells;

        constexpr int kFailedAtUnknown = -1;

        using leaderboards::Run;

        // Best first, failed runs below every passed one.
        void sort(std::vector<Run> &runs)
        {
            std::stable_sort(runs.begin(), runs.end(), [](const Run &a, const Run &b)
                             { return (a.failedAt == 0) != (b.failedAt == 0) ? a.failedAt == 0 : a.score > b.score; });
        }

        // You on the stand-in board, and how far your run got if it failed.
        std::string s_youName = "DICHOTIC";
        int s_youFailedAt = 0;
        // The stand-in board's scores at this percent of what the chart
        // can score, for a scenario to see autoplay climb all of it.
        uint32_t s_standInPercent = 100u;
        uint32_t s_standInRuns = 0u; // all of them
        uint32_t s_standInBest = 0u; // your run's place on it, 0 where its seed says
        // The stand-in board, for scenarios: a player only reaches a board
        // signed in, on the service's runs. Its names are everyone in GH1's,
        // GH2's and the 80s' credits (config/gen/credits.dta, before the
        // music credits), a last initial where two share a first name, and
        // the games' own stand-ins (highscore_dummy_0 to 4) at the end.
        const char *const kNames[] = {
            "Greg L.", "Daniel S.", "Philip", "Ryan L.", "Rob K.", "Eric B.", "Luke J.", "Dan S.", "Jeff S.",
            "Eric M.", "James F.", "Ethan", "Mike F.", "Eran", "Marc F.", "Christine", "Izzy", "Ross",
            "Matt G.", "Chris H.", "Scott S.", "Matt M.", "Jason B.", "Jason C.", "Jason W.", "Brian G.", "Joe K.",
            "Elliot", "Jason K.", "Adolph", "Dare", "Jason A.", "Kevin M.", "Michael S.", "Leeanne", "Antonio",
            "Aaron", "Jennifer L.", "Shepard", "Tara", "Jeremy F.", "Bill C.", "Keith S.", "Rob S.", "Dan M.",
            "Andy", "Justin", "Robynn", "Reuben", "Tim C.", "Alex R.", "Mike D.", "Kasson", "Kris",
            "Joe M.", "Greg R.", "Keith E.", "Terri", "Christian", "Stoney", "Tim F.", "Virginia", "Hernan",
            "John T.", "Ted", "Chris L.", "Kyle R.", "Daniyel", "Jordan", "Andrew H.", "Mark J.", "Raul",
            "Adam", "Jamie", "Scott Y.", "Kai", "Charles", "Dean", "Corey", "James G.", "Tina",
            "Mike N.", "Harris", "Michael D.", "Maly", "Andrew K.", "Doug K.", "Tracie", "Valerie", "Matt K.",
            "Will L.", "Darryl", "Scott D.", "Lance", "Lyle", "Ken", "Marcus", "Tish", "Gregg",
            "Gavin", "Melecio", "Leslie", "Moorea", "Rich", "Kid", "Mark L.", "Brooks", "Becca",
            "Chris P.", "David U.", "Austin", "Tyson", "Bill F.", "Sue", "Safar", "Chris S.", "Tom",
            "Scott G.", "Greta", "Matt L.", "Chris B.", "Jennifer B.", "Scott W.", "Steve O.", "Conor", "Mike J.",
            "Amy", "Kellee", "Eric C.", "Nikola", "Chris K.", "Judita", "Daniel F.", "Elena", "Tracy",
            "Helen", "Dan O.", "Yang", "Dan B.", "Matthew", "Jeff A.", "Devon", "Peter M.", "Sachi",
            "Chris C.", "Matt P.", "Paul L.", "Steven K.", "Reiko", "Christopher H.", "Kelly", "Jeff C.", "Gayle",
            "David B.", "Noah", "Todd", "Steve W.", "Arv", "Sean", "Will M.", "Heather", "Boston",
            "James Q.", "Brian R.", "Jeremy W.", "Jen", "Jay", "John D.", "Jesse", "Shawn", "Mark D.",
            "Joe B.", "Chris W.", "Adrian", "Kevin C.", "Melonie", "Amanda", "Cas", "Barry", "James H.",
            "Stacey", "Bryan", "Dusty", "Richard", "Candy", "Kathryn", "Mike Z.", "Nick", "Joel",
            "Mike U.", "Lindsay B.", "Brad", "Dunning", "Kimberly", "Andrew R.", "Casey", "Danny", "Ray",
            "Gary", "Andre", "Laura", "Vince", "Josephine", "Matt W.", "Pete", "Arthur", "Andrew B.",
            "Catherine", "Jeremy P.", "Martin", "Marc B.", "Tristram", "Ramon", "Rob L.", "Tony", "Joseph",
            "Maria", "Grace", "Bernie", "Kurt", "Spencer", "Dan C.", "Michael V.", "Doug D.", "Ric",
            "Stuart", "Stefan", "Luke P.", "Brandon B.", "Dirk", "Mark E.", "John H.", "Steven S.", "Susan",
            "Paul B.", "Bob", "Jeff M.", "Casimero", "Pat", "Doug M.", "Minna", "Lee", "Jack",
            "Jared", "Cody", "Zach", "Tim R.", "Brandon Y.", "Christopher W.", "Dan N.", "Kyle C.", "Jason H.",
            "Tomo", "Jon", "Brian B.", "Colin", "Kirt", "Robert", "Scott B.", "Ryan M.", "Mark R.",
            "Keith K.", "Marc V.", "Sasan", "Kendall", "Marc", "Sinc", "Keith", "Matt", "Hank",
            "Gil", "Kampas", "Perly", "Finn", "Alex D.", "Owen", "Kayley", "Liana"};
        // Runs on a stand-in board: a slice of the names, from where its seed says.
        constexpr size_t kStandInRuns = 40u;

        const char *const kDifficulties[] = {"EXPERT", "HARD", "MEDIUM", "EASY"};
        // What a board is kept apart by, past its part.
        const char *const kControllers[] = {"GUITAR", "GAMEPAD", "KEYBOARD", "ALL"};
        constexpr int kAnyController = 3;
        const char *const kEngines[] = {"GH2", "GH1"};
        // The stand-in boards have nobody on them from this speed up.
        constexpr int kEmptySpeed = 150;
        const std::vector<std::string> kStandInOthers{"gh2.guitar", "gh2.guitar.s125", "gh2.bass", "gh1.guitar"};

        std::string s_song;
        std::vector<std::string> s_parts{"GUITAR"}; // the song's parts that have a board
        int s_part = 0, s_difficulty = 0, s_controller = 0, s_engine = 0, s_speed = 100;
        bool s_hideFailed = false;
        std::vector<Run> s_runs; // the board, best first
        int s_you = -1;          // your place in s_runs
        std::chrono::steady_clock::time_point s_readDone{};
        constexpr std::chrono::milliseconds kRead{700};

        uint32_t hashOf(const std::string &text)
        {
            uint32_t hash = 2166136261u;
            for (const unsigned char c : text)
                hash = (hash ^ c) * 16777619u;
            return hash;
        }

        const std::string &partName(int part) { return s_parts[static_cast<size_t>(part)]; }

        std::string s_key; // the online board picked
        std::vector<std::string> s_others; // what the song has runs on (board_client::others)
        bool s_waiting = false;
        void fill();
        // The board of runs that played No Fail and ran the meter out (the
        // service files them there), read too while failed runs are shown.
        constexpr const char *kFailedBoard = ".failed";
        bool loadingBoards()
        {
            return board_client::loading(s_key) || (!s_hideFailed && board_client::loading(s_key + kFailedBoard));
        }
        // Read once its moment is up and the service has answered.
        bool done()
        {
            if (std::chrono::steady_clock::now() < s_readDone || (s_waiting && loadingBoards()))
                return false;
            if (s_waiting)
            {
                s_waiting = false;
                fill();
            }
            return true;
        }

        // What a chart can score by GH2's scoring.dta: a gem's head 50 a
        // note, its tail (from 161 ticks at 480 a beat) 25 a beat a note,
        // rounded down, as its coop_max_scores have it; 2x from the streak's
        // 10th gem, 3x its 20th, 4x its 30th. A full combo without star
        // power, and with it deployed at the first gem outside a phrase once
        // half the bar is full: a phrase a quarter, whammy on its sustains
        // 0.034 a beat, an eighth drained a bar of 4 beats, doubling, and a
        // phrase played under it missed (retail's, star_power_overlap.cpp).
        // None for a song without the part's MIDI.
        struct Reach
        {
            uint32_t fullCombo = 0u, starPower = 0u;
        };
        std::optional<Reach> reach(const std::string &song, const std::string &part, int difficulty)
        {
            static std::map<std::string, std::optional<Reach>> known;
            const std::string key = song + " " + part + " " + std::to_string(difficulty);
            if (const auto it = known.find(key); it != known.end())
                return it->second;
            std::optional<Reach> &out = known[key];
            const auto bytes = ark::readFile("songs/" + song + "/" + song + ".mid");
            const auto file = bytes ? midi::parse(*bytes) : std::nullopt;
            if (!file || file->division == 0u)
                return out;
            const auto track = std::find_if(file->tracks.begin(), file->tracks.end(),
                                            [&](const midi::Track &t) { return t.name == "PART " + part; });
            if (track == file->tracks.end())
                return out;
            // Expert's frets from 96, each easier difficulty's 12 lower; star
            // power on the note past orange.
            const uint8_t low = static_cast<uint8_t>(96 - 12 * difficulty), star = low + 7u;
            std::map<uint32_t, std::vector<uint32_t>> gems; // a tick's notes' lengths
            std::vector<std::pair<uint32_t, uint32_t>> phrases;
            std::map<uint8_t, uint32_t> held;
            for (const midi::Event &e : track->events)
            {
                if (e.status == midi::kMeta || e.status >= midi::kSysex || e.data.size() < 2u)
                    continue;
                const uint8_t pitch = e.data[0];
                if (midi::kind(e) == midi::kNoteOn && e.data[1] != 0u)
                    held[pitch] = e.tick;
                else if ((midi::kind(e) == midi::kNoteOff || midi::kind(e) == midi::kNoteOn) && held.count(pitch))
                {
                    const uint32_t from = held[pitch];
                    held.erase(pitch);
                    if (pitch >= low && pitch <= low + 4u)
                        gems[from].push_back(e.tick - from);
                    else if (pitch == star)
                        phrases.push_back({from, e.tick});
                }
            }
            if (gems.empty())
                return out;
            const double beat = file->division;
            std::vector<uint32_t> lastOf(phrases.size(), 0u);
            for (const auto &[tick, notes] : gems)
                for (size_t p = 0; p < phrases.size(); ++p)
                    if (tick >= phrases[p].first && tick < phrases[p].second)
                        lastOf[p] = tick;
            std::vector<bool> missed(phrases.size(), false);
            double fullCombo = 0.0, starPower = 0.0, bar = 0.0, until = -1.0;
            int streak = 0;
            for (const auto &[tick, notes] : gems)
            {
                const int multiplier = std::min(4, 1 + ++streak / 10);
                const uint32_t longest = *std::max_element(notes.begin(), notes.end());
                const double beats = longest * 480.0 / beat >= 161.0 ? longest / beat : 0.0;
                const double points =
                    static_cast<double>(notes.size()) * (50.0 + std::floor(25.0 * beats));
                fullCombo += points * multiplier;
                const double at = tick / beat;
                const auto phrase = std::find_if(phrases.begin(), phrases.end(), [tick](const auto &p)
                                                 { return tick >= p.first && tick < p.second; });
                if (at >= until && bar >= 0.5 && phrase == phrases.end())
                {
                    until = at + bar * 32.0;
                    bar = 0.0;
                }
                const bool on = at < until;
                starPower += points * multiplier * (on ? 2.0 : 1.0);
                if (phrase != phrases.end())
                {
                    const size_t p = static_cast<size_t>(phrase - phrases.begin());
                    if (on)
                        missed[p] = true;
                    else if (!missed[p])
                        bar = std::min(1.0, bar + 0.034 * beats + (tick == lastOf[p] ? 0.25 : 0.0));
                }
            }
            out = Reach{static_cast<uint32_t>(fullCombo), static_cast<uint32_t>(starPower)};
            return out;
        }

        // The board of a song as you'd play it now: on your controller, engine
        // and speed, and of the song's `parts`, words, on the one that is
        // `part`, else the first. Every difficulty is on it: yours (the
        // game's symbol) is the stand-in board's.
        void pick(const std::string &song, std::string difficulty, const std::string &parts, const std::string &part)
        {
            s_song = song;
            std::transform(difficulty.begin(), difficulty.end(), difficulty.begin(), ::toupper);
            for (int i = 0; i < 4; ++i)
                if (difficulty == kDifficulties[i])
                    s_difficulty = i;
            s_parts.clear();
            s_part = 0;
            std::istringstream words(parts);
            for (std::string word; words >> word;)
            {
                if (word == part)
                    s_part = static_cast<int>(s_parts.size());
                std::transform(word.begin(), word.end(), word.begin(), ::toupper);
                s_parts.push_back(word);
            }
            if (s_parts.empty())
                s_parts = {"GUITAR"};
            const std::string on = save::onlineController(0);
            for (int i = 0; i < kAnyController; ++i)
                if (on == custom::lower(kControllers[i]))
                    s_controller = i;
            s_engine = noteEngine() == NoteEngine::kGh1 ? 1 : 0;
            s_speed = song_speed::percent();
            s_others.clear();
        }

        // The key of what the screen has picked, not of what is played now.
        std::string pickedKey()
        {
            return save::boardKey(s_song, board_client::kAll, custom::lower(partName(s_part)),
                                  custom::lower(kControllers[s_controller]), s_engine == 1, s_speed);
        }

        // Whether anyone has a run of the picked part on that engine, at that
        // speed or, 0, at any.
        bool played(int engine, int speed)
        {
            // The key's own word for the part: a custom song's guitar may be its rhythm.
            const std::string key = pickedKey();
            size_t at = 0u;
            for (int dot = 0; dot < 3; ++dot)
                at = key.find('.', at) + 1u;
            const std::string board = custom::lower(kEngines[engine]) + "." +
                                      (board_client::on() ? key.substr(at, key.find('.', at) - at) : custom::lower(partName(s_part)));
            return std::any_of(s_others.begin(), s_others.end(), [&](const std::string &one)
                               { return speed == 0 ? one == board || one.starts_with(board + ".")
                                                   : one == board + (speed == 100 ? "" : ".s" + std::to_string(speed)); });
        }

        // The speeds to pick from: those with runs, full speed and yours.
        std::vector<int> speeds()
        {
            std::vector<int> out;
            for (int speed = 10; speed <= 500; ++speed)
                if (speed == 100 || speed == song_speed::percent() || played(s_engine, speed))
                    out.push_back(speed);
            return out;
        }

        // Whether an option has anything else to pick.
        bool offers(const std::string &option)
        {
            const int other = 1 - s_engine;
            return option == "board_part"     ? s_parts.size() > 1u
                   : option == "board_speed"  ? speeds().size() > 1u
                   : option == "board_engine" ? played(other, 0) || (noteEngine() == NoteEngine::kGh1) == (other == 1)
                                              : true;
        }

        // The stand-in board for what is picked.
        std::vector<Run> standIn()
        {
            if (s_speed >= kEmptySpeed)
                return {};
            uint32_t seed = hashOf(s_song + partName(s_part) + kDifficulties[s_difficulty] +
                                   kControllers[s_controller] + kEngines[s_engine] + std::to_string(s_speed));
            const auto next = [&seed](uint32_t below)
            {
                seed = seed * 1664525u + 1013904223u;
                return (seed >> 8u) % below;
            };
            const size_t names = sizeof kNames / sizeof *kNames, anywhere = 8u + next(14u), shift = next(names);
            const size_t you = s_standInBest != 0u ? s_standInBest - 1u : anywhere;
            // #1 and whoever ties it at the chart's star power path (reach),
            // many on an easy chart, one or two on expert; below them runs
            // down to a little over half a full combo, some tied with the
            // one above, more on an easier chart. A full combo only at or
            // above a full combo's score. A song without its MIDI has a
            // made-up top.
            const std::optional<Reach> chart = reach(s_song, partName(s_part), s_difficulty);
            const uint32_t top =
                (chart ? chart->starPower : (260000u - 45000u * s_difficulty) * (100u - 8u * s_part) / 100u) *
                s_standInPercent / 100u;
            const uint32_t fullCombo = chart ? chart->fullCombo * s_standInPercent / 100u : top * 4u / 5u;
            const size_t rolled = 1u + next(2u + 3u * static_cast<uint32_t>(s_difficulty));
            const size_t tied = s_standInBest != 0u ? 1u : rolled; // a placed best: no tie at #1
            constexpr uint32_t kTieOdds[] = {16u, 10u, 6u, 4u}; // 1 in this many, expert to easy
            const uint32_t step = (top - fullCombo * 11u / 20u) / static_cast<uint32_t>(kStandInRuns - tied);
            uint32_t score = top;
            std::vector<Run> runs;
            for (size_t i = 0u; i < kStandInRuns; ++i)
            {
                if (i >= tied && next(kTieOdds[s_difficulty]) != 0u)
                    score -= std::min(score, step / 2u + next(step * 3u / 2u + 1u));
                const bool mine = i == you;
                const bool failed = mine ? s_youFailedAt != 0 : next(6u) == 0u;
                const int failedAt = mine ? s_youFailedAt : failed ? static_cast<int>(35u + next(60u)) : 0;
                bool whole = !failed && score >= fullCombo && (i < tied || next(2u) == 0u);
                const std::string name = mine ? s_youName : kNames[(i + shift) % names];
                // Yours and a full combo on the picked difficulty, the rest on
                // any whose chart can score as much, half of those with a full
                // combo's score there being one.
                int on = s_difficulty;
                if (!mine && !whole)
                    for (on = static_cast<int>(hashOf(name + s_song) % 4u); on != s_difficulty; on = (on + 3) % 4)
                        if (const auto its = reach(s_song, partName(s_part), on); its && its->starPower >= score)
                        {
                            whole = !failed && score >= its->fullCombo && hashOf(s_song + name) % 2u == 0u;
                            break;
                        }
                // A failed run scored only as far as it got.
                runs.push_back({name, failed ? score * static_cast<uint32_t>(failedAt) / 100u : score, failedAt, whole, mine,
                                custom::lower(kDifficulties[on]),
                                custom::lower(kControllers[s_controller == kAnyController ? hashOf(name) % 3u : static_cast<size_t>(s_controller)])});
            }
            sort(runs);
            // A scenario's smaller board: the best few passed runs alone.
            if (s_standInRuns != 0u)
            {
                std::erase_if(runs, [](const Run &run) { return run.failedAt != 0; });
                runs.resize(std::min<size_t>(runs.size(), s_standInRuns));
            }
            return runs;
        }

        // The board as the service has it, you by your profile's name, as the
        // runs you send are named (dev/run_log.cpp). With nobody signed in, the
        // stand-in one in a local build, for scenarios; a player's, whose
        // session ended with the board up, is empty.
        std::vector<Run> boardRuns()
        {
#ifdef GHC_PLAYER_BUILD
            constexpr bool kStandIn = false;
#else
            constexpr bool kStandIn = true;
#endif
            if (!board_client::on())
                return kStandIn ? standIn() : std::vector<Run>{};
            const auto profile = save::seatProfile(0);
            s_youName = save::seatName(0);
            s_key = pickedKey();
            std::vector<Run> runs;
            if (const auto rows = board_client::board(s_key, profile))
                for (const board_client::Row &row : *rows)
                    runs.push_back({row.name, row.score, 0, row.fullCombo, row.mine, row.difficulty, row.controller});
            if (!s_hideFailed)
                if (const auto failed = board_client::board(s_key + kFailedBoard, profile))
                    for (const board_client::Row &row : *failed)
                        runs.push_back({row.name, row.score, kFailedAtUnknown, false, row.mine, row.difficulty, row.controller});
            if (profile && board_client::wantsChart(s_key))
                if (const auto song = custom::catalog().find(s_song))
                    board_client::giveChart(*profile, s_key, custom::sentChart(*song));
            sort(runs);
            return runs;
        }

        void fill()
        {
            s_runs = boardRuns();
            if (auto others = board_client::on() ? board_client::others(s_key) : kStandInOthers; !others.empty())
                s_others = std::move(others);
            if (s_hideFailed)
                std::erase_if(s_runs, [](const Run &run) { return run.failedAt != 0; });
            const auto you = std::find_if(s_runs.begin(), s_runs.end(), [](const Run &run) { return run.mine; });
            s_you = you == s_runs.end() ? -1 : static_cast<int>(you - s_runs.begin());
        }

        void read()
        {
            s_readDone = std::chrono::steady_clock::now() + kRead;
            fill();
            s_waiting = leaderboards::reading();
        }

        std::string runName(const Run &run)
        {
            const std::string name = leaderboards::shortName(run.name);
            return run.failedAt > 0 ? name + " " + std::to_string(run.failedAt) + "%" : name;
        }

        // {leaderboards reset <song> <difficulty> <its parts, words> <the one played>}
        //                                             a new read of that song's board, on what you play it with
        // {leaderboards cycle <option>}               the next of it, and a new read
        // {leaderboards speed}
        // {leaderboards label part_name|speed}
        // {leaderboards offers <option>}              whether it has anything else to pick
        // {leaderboards shows_failed|read_done|rows|size|empty|user_index|user_name|part|engine|controller}
        // {leaderboards row_controller <row>}         what it was played on, "" but with every controller shown
        // {leaderboards failed|full_combo <row>}
        // {leaderboards top_row <list> <ui_seconds>}  the row at the list's top, between two as it scrolls
        // {leaderboards picked_slot <list>}           the selected row's place down the page
        // For scenarios:
        // {leaderboards user_score}
        // {leaderboards reach full_combo|star_power}  what the picked chart can score, 0 unknown
        // {leaderboards stand_in <your name> <failed at %, 0 passed>}
        // {leaderboards stand_in_percent <percent>}   its scores scaled
        // {leaderboards stand_in_runs <runs>}         its best few passed runs alone, 0 all
        // {leaderboards stand_in_best <place>}        your run's place on it, 0 its own
        script::Node command(const script::Call &call)
        {
            const std::string op = call.symbol(1);
            if (op == "reset")
            {
                pick(call.text(2), call.symbol(3), call.text(4), call.text(5));
                read();
                return {};
            }
            if (op == "cycle")
            {
                const std::string what = call.symbol(2);
                if (what == "board_part")
                    s_part = (s_part + 1) % static_cast<int>(s_parts.size());
                else if (what == "board_controller")
                    s_controller = (s_controller + 1) % (kAnyController + 1);
                else if (what == "board_engine" && offers(what))
                    s_engine = 1 - s_engine;
                const std::vector<int> all = speeds();
                if (const auto next = std::upper_bound(all.begin(), all.end(), s_speed); what == "board_speed")
                    s_speed = next == all.end() ? all.front() : *next;
                // Nobody has played the new part or engine at this speed.
                else if (std::find(all.begin(), all.end(), s_speed) == all.end())
                    s_speed = 100;
                if (what == "board_failed")
                    s_hideFailed = !s_hideFailed;
                read();
                return {};
            }
            if (op == "speed")
                return {static_cast<uint32_t>(s_speed), script::kInt};
            if (op == "label")
            {
                const std::string part = partName(s_part);
                return call.word(call.symbol(2) == "speed" ? std::to_string(s_speed) + "%" : part);
            }
            if (op == "shows_failed")
                return {s_hideFailed ? 0u : 1u, script::kInt};
            if (op == "read_done")
                return {done() ? 1u : 0u, script::kInt};
            if (op == "rows")
            {
                s_cells.clear();
                const auto row = [&call](const std::string &rank, const std::string &name, const std::string &score,
                                         const std::string &difficulty)
                {
                    for (const std::string *text : {&rank, &name, &score, &difficulty})
                        s_cells.push_back(call.word(*text).value);
                };
                // Reading, one blank row; with nobody to show, it says why.
                if (!done())
                    row("", "", "", "");
                else if (s_runs.empty())
                    row("", board_client::failed(s_key) ? "Couldn't load scores!" : "No scores yet!", "", "");
                else
                    for (size_t i = 0u; i < s_runs.size(); ++i)
                        // Your name is written over its cell in your own ink.
                        row(std::to_string(i + 1u), static_cast<int>(i) == s_you ? "" : runName(s_runs[i]),
                            std::to_string(s_runs[i].score),
                            s_runs[i].difficulty == "expert" ? "X" : std::string(1u, static_cast<char>(::toupper(s_runs[i].difficulty[0]))));
                std::string zeros;
                for (size_t i = 0u; i < s_cells.size() / kColumns; ++i)
                    zeros += "0 ";
                // The reference parse gave it goes with the returned node.
                s_array = script::parse(call.rdram, call.ctx, call.runtime, zeros);
                return {s_array, script::kArray};
            }
            if (op == "size")
                return {static_cast<uint32_t>(s_runs.size()), script::kInt};
            if (op == "empty")
                return {!done() || s_runs.empty() ? 1u : 0u, script::kInt};
            if (op == "user_index")
                return {static_cast<uint32_t>(s_you), script::kInt};
            if (op == "user_score")
                return {s_you < 0 ? 0u : s_runs[static_cast<size_t>(s_you)].score, script::kInt};
            if (op == "failed" || op == "full_combo")
            {
                const size_t at = static_cast<size_t>(call.number(2));
                const bool on = done() && at < s_runs.size() &&
                                (op == "failed" ? s_runs[at].failedAt != 0 : s_runs[at].fullCombo);
                return {on ? 1u : 0u, script::kInt};
            }
            if (op == "reach")
            {
                const std::optional<Reach> chart = reach(s_song, partName(s_part), s_difficulty);
                return {chart ? (call.symbol(2) == "star_power" ? chart->starPower : chart->fullCombo) : 0u,
                        script::kInt};
            }
            if (op == "user_name")
                return call.word(s_you < 0 ? "" : runName(s_runs[static_cast<size_t>(s_you)]));
            if (op == "stand_in")
            {
                s_youName = call.text(2);
                s_youFailedAt = static_cast<int>(call.number(3));
                read();
                return {};
            }
            if (op == "stand_in_percent")
            {
                s_standInPercent = static_cast<uint32_t>(call.number(2));
                return {};
            }
            if (op == "stand_in_runs")
            {
                s_standInRuns = static_cast<uint32_t>(call.number(2));
                return {};
            }
            if (op == "stand_in_best")
            {
                s_standInBest = static_cast<uint32_t>(call.number(2));
                return {};
            }
            if (op == "part")
                return call.word(custom::lower(partName(s_part)));
            if (op == "engine")
                return call.word(s_engine ? "gh1" : "gh2");
            if (op == "controller")
                return call.word(custom::lower(kControllers[s_controller]));
            if (op == "row_controller")
            {
                const size_t at = static_cast<size_t>(call.number(2));
                return call.word(s_controller == kAnyController && done() && at < s_runs.size() ? s_runs[at].controller : "");
            }
            if (op == "offers")
                return {offers(call.symbol(2)) ? 1u : 0u, script::kInt};
            if (op == "top_row" || op == "picked_slot")
            {
                // A UIList's ListState (IsScrolling, 0x2088a8). Its class
                // starts where its Hmx::Object's vtable says.
                constexpr uint32_t kListState = 0x150u, kRowSeconds = 0x24u, kFirst = 0x3cu, kGoingTo = 0x40u,
                                   kPicked = 0x44u, kSince = 0x4cu;
                const uint32_t object = call.object(2);
                if (object == 0u)
                    return script::floatNode(0.0f);
                const int toWhole = load<int16_t>(call.rdram, load<uint32_t>(call.rdram, object));
                const uint32_t state = object + static_cast<uint32_t>(toWhole) + kListState;
                if (op == "picked_slot")
                    return {load<uint32_t>(call.rdram, state + kPicked), script::kInt};
                // Where ListState::Poll (0x20c2a8) is about to put it: a
                // panel's script runs before its list does.
                const float first = static_cast<float>(load<int32_t>(call.rdram, state + kFirst));
                const float left = static_cast<float>(load<int32_t>(call.rdram, state + kGoingTo)) - first;
                const float since = load<float>(call.rdram, state + kSince), row = load<float>(call.rdram, state + kRowSeconds);
                if (left == 0.0f || since < 0.0f || row <= 0.0f)
                    return script::floatNode(first);
                const float gone = std::clamp((call.number(3) - since) / row, 0.0f, std::fabs(left));
                return script::floatNode(first + std::copysign(gone, left));
            }
            return {};
        }

        // DataProvider::Text(slot, row, column): the board's cell.
        void text(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t data = load<uint32_t>(rdram, GPR_U32(ctx, 4) + kProviderData);
            if (data == 0u || data != s_array)
                return s_text(rdram, ctx, runtime);
            const size_t at = size_t(GPR_U32(ctx, 6)) * kColumns + std::min(GPR_U32(ctx, 7), kColumns - 1u);
            SET_GPR_U32(ctx, 2, at < s_cells.size() ? s_cells[at] : 0u);
            ctx->pc = GPR_U32(ctx, 31);
        }

        // UIList::DrawShowing: a row going by fades its columns' pens
        // (ListElement::Draw, 0x20b8e0), the ones the page's own labels are
        // written in, so the board's are left solid.
        void drawList(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            constexpr uint32_t kProvider = 0x178u, kRows = 0x204u, kSlots = 0xc0u, kSlotMat = 0x20u, kMatAlpha = 0x3cu,
                               kMatDirty = 0x11cu;
            const uint32_t list = GPR_U32(ctx, 4);
            callOriginal(rdram, ctx, runtime, kListDraw, s_drawList);
            const uint32_t provider = load<uint32_t>(rdram, list + kProvider);
            const uint32_t rows = load<uint32_t>(rdram, list + kRows);
            if (s_array == 0u || provider == 0u || load<uint32_t>(rdram, provider + kProviderData) != s_array ||
                rows == load<uint32_t>(rdram, list + kRows + 4u))
                return;
            const uint32_t back = GPR_U32(ctx, 31);
            // Every row's are the same pens: the first one's columns.
            const uint32_t row = load<uint32_t>(rdram, rows);
            for (uint32_t at = load<uint32_t>(rdram, row + kSlots); at != load<uint32_t>(rdram, row + kSlots + 4u); at += 4u)
            {
                const uint32_t slot = load<uint32_t>(rdram, at), entry = load<uint32_t>(rdram, slot) + kSlotMat;
                const uint32_t self = slot + static_cast<uint32_t>(int{load<int16_t>(rdram, entry)});
                const auto mat = static_cast<uint32_t>(
                    runtime->callGuestFunction(rdram, ctx, load<uint32_t>(rdram, entry + 4u), {self}));
                if (mat == 0u)
                    continue;
                store<float>(rdram, mat + kMatAlpha, 1.0f);
                store<uint32_t>(rdram, mat + kMatDirty, load<uint32_t>(rdram, mat + kMatDirty) | 1u);
            }
            SET_GPR_U32(ctx, 31, back);
            ctx->pc = back;
        }

        dtb::Node *listTypes(dtb::Node &root)
        {
            auto *list = const_cast<dtb::Node *>(dtb::find(root, "UIList"));
            return list ? const_cast<dtb::Node *>(dtb::find(*list, "types")) : nullptr;
        }

        // A list column's across, local and world: a Text has Hmx::Object's
        // header, its Draw, then its Trans 9.
        constexpr float kRankX = -205.0f, kScoreX = 118.0f, kDifficultyX = 123.0f;
        void moveText(milo::Dir &scene, const char *name, float x)
        {
            const auto at = milo::find(scene, name);
            const auto header = at ? gh1::headerEnd(scene.bodies[*at], 4u) : std::nullopt;
            if (!header || milo::u32(scene.bodies[*at], *header + 25u) != 9u)
                return;
            for (const size_t o : {*header + 65u, *header + 113u})
                std::memcpy(scene.bodies[*at].data() + o, &x, sizeof x);
        }
    }

    bool leaderboards::reading()
    {
        return board_client::on() && loadingBoards();
    }

    std::vector<Run> leaderboards::passed(const std::string &song, const std::string &difficulty,
                                          const std::string &parts, const std::string &part)
    {
        pick(song, difficulty, parts, part);
        return passed();
    }

    std::vector<Run> leaderboards::passed()
    {
        std::vector<Run> runs = boardRuns();
        std::erase_if(runs, [](const Run &run) { return run.failedAt != 0; });
        return runs;
    }

    const std::string &leaderboards::youName()
    {
        return s_youName;
    }

    std::string leaderboards::shortName(const std::string &name)
    {
        constexpr size_t kChars = 15u;
        if (name.size() <= kChars)
            return name;
        size_t end = kChars - 3u;
        while (end > 0u && (static_cast<uint8_t>(name[end]) & 0xc0u) == 0x80u) // not mid-letter
            --end;
        return name.substr(0u, end) + "...";
    }

    void installLeaderboards(PS2Runtime &runtime)
    {
        // Without its files the board is not offered.
        if (!ark::readFile(kBoardScene) || !ark::readFile(kListScene))
            return;
        ark::addFix(0u, "ui/gen/ui_objects.dtb", [](std::vector<uint8_t> &file)
                    {
                        const std::string ink = kInk;
                        const auto type = dtb::parse(
                            "(leaderboard (resource_file \"list_leaderboard.milo\") (vertical TRUE)"
                            " (element ((text \"rank.txt\") (text \"name.txt\") (text \"score.txt\")"
                            " (text \"diff.txt\"))) (back_arrow \"\") (next_arrow \"\")"
                            " (highlight \"highlight.mesh\") (colors (" + ink + ink + ink + ink + "))"
                            " (provider (\"rank\" \"name\" \"score\" \"diff\")))");
                        auto root = dtb::raw(file);
                        dtb::Node *mine = root ? listTypes(*root) : nullptr;
                        if (!mine || !type || type->nodes.empty())
                        {
                            std::cerr << "[leaderboards] no list types" << std::endl;
                            return;
                        }
                        mine->nodes.push_back(type->nodes[0]);
                        file = dtb::write(*root);
                    });
        // The 360's ragged highlighter gone (leaderboards.dta draws its own):
        // white and with no picture, multiplied over the page it shows
        // nothing. A Mat's header, its blend, colour and the rest to 84
        // bytes, then its diffuse's name.
        addGh2xSceneFix("ui/gen/list_leaderboard.milo_ps2", [](milo::Dir &scene)
                        {
                            // The rank clear of the page's red margin; the
                            // score and its difficulty in from the edge.
                            moveText(scene, "rank.txt", kRankX);
                            moveText(scene, "score.txt", kScoreX);
                            moveText(scene, "diff.txt", kDifficultyX);
                            const auto at = milo::find(scene, "highlight.mat");
                            const auto header = at ? gh1::headerEnd(scene.bodies[*at], 4u) : std::nullopt;
                            if (!header)
                                return;
                            milo::Bytes &mat = scene.bodies[*at];
                            constexpr float kWhite[3] = {1.0f, 1.0f, 1.0f};
                            std::memcpy(mat.data() + *header + 4u, kWhite, sizeof kWhite);
                            const size_t name = *header + 84u;
                            size_t end = name;
                            milo::str(mat, end);
                            mat.erase(mat.begin() + static_cast<std::ptrdiff_t>(name + 4u),
                                      mat.begin() + static_cast<std::ptrdiff_t>(end));
                            std::memset(mat.data() + name, 0, 4u);
                        });
        installGh2xLooseScenes({{kBoardScene, "ui/gen/leaderboards.milo_ps2"},
                                {kListScene, "ui/gen/list_leaderboard.milo_ps2"}});
        script::addCommand("leaderboards", command);
        script::patchUi(kLeaderboardsDta);
        s_text = runtime.lookupFunction(kProviderText);
        runtime.replaceFunction(kProviderText, &text);
        replaceKeeping(runtime, kListDraw, drawList, s_drawList);
    }
}
