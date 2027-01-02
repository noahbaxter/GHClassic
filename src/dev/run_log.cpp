#include "dev/run_log.h"

#include "build_info.h"
#include "content/song_speed.h"
#include "custom/library.h"
#include "custom/song_files.h"
#include "custom/songs.h"
#include "custom/text.h"
#include "gameplay/engine/no_fail.h"
#include "gameplay/engine/tally.h"
#include "guest/beatmatch.h"
#include "hook.h"
#include "online/board_client.h"
#include "online/run_file.h"
#include "online/run_pack.h"
#include "save/profiles.h"
#include "save/results.h"
#include "save/save.h"
#include "script.h"
#include "settings/ini.h"
#include "settings/settings.h"
#include "ui/background_save.h"
#include "ui/run_overlay.h"

#include "ps2_runtime_macros.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <utility>
#include <vector>

namespace gh2::run_log
{
    namespace
    {
        using run_pack::Entry;

        constexpr float kNone = std::numeric_limits<float>::quiet_NaN();
        // Why a run is on no board (s_place's, kWords): its session over, the
        // service saying it is wrong, a pause, no time from the service, a
        // song that took longer than it should, or anything else, no answer too.
        constexpr int kSignedOut = -4, kRejected = -8, kPaused = -9, kLost = -10, kLate = -11, kUnsent = -12;
        // How much longer it may take: the service's own (clock.js, LATE_MS).
        constexpr float kLateMs = 4000.0f;

        // Recording, a player each: the song's log so far, from their
        // matcher's first poll.
        struct Recorder
        {
            std::string buf;
            uint32_t matcher = 0u;
            bool recording = false;
            float lastMs = 0.0f; // the last poll's song time, for a run started over
            // The song timed by the online service, from the first note's hit
            // window to the last's end: whether each has come.
            std::shared_ptr<board_client::SongClock> clock;
            std::string controller; // what it was played on as that began
            bool notesOn = false, clockAsked = false, notesOver = false;
            float notesOnMs = 0.0f;
            std::chrono::steady_clock::time_point notesOnAt{};
            int untimed = 0; // kSignedOut, kLost or kLate once the service will not take its time
            // The press waiting to be read when the frame's passes were first
            // checked, held for the frame's read to write.
            bool unreadSeen = false;
            float unreadMs = kNone;
        };
        std::array<Recorder, 2> s_seats;
        bool s_paused = false; // the song's, both players'

        bool recording() { return s_seats[0].recording || s_seats[1].recording; }

        // A port's, while its song is recorded.
        Recorder *recorder(int port)
        {
            return port >= 0 && port < int(s_seats.size()) && s_seats[size_t(port)].recording ? &s_seats[size_t(port)] : nullptr;
        }

        template <typename... Args>
        void write(Recorder &seat, const char *format, Args... args)
        {
            char line[48];
            std::snprintf(line, sizeof line, format, args...);
            seat.buf += line;
        }

        // Replaying, one player's log, as player 0.
        Replay s_replay;
        Entry s_last{};
        uint32_t s_polls = 0, s_skipped = 0, s_reused = 0;
        // What the frame's passes and its read saw: the unread press until
        // the read, then each bit's change.
        float s_fedUnread = kNone;
        bool s_readDone = false;
        std::array<float, 16> s_fedPress = [] {
            std::array<float, 16> none;
            none.fill(kNone);
            return none;
        }();

        // Told as it is known, not left for the results: no time from the
        // service, or a song already too late for it.
        void checkTime(Recorder &seat, float ms)
        {
            if (!seat.clock || seat.untimed != 0 || s_paused)
                return;
            const std::chrono::duration<float, std::milli> took = std::chrono::steady_clock::now() - seat.notesOnAt;
            const float should = (ms - seat.notesOnMs) * 100.0f / static_cast<float>(song_speed::playing());
            const auto why = board_client::untimed(seat.clock);
            seat.untimed = why == board_client::Untimed::kSignedOut            ? kSignedOut
                           : why == board_client::Untimed::kLost               ? kLost
                           : !seat.notesOver && took.count() > should + kLateMs ? kLate
                                                                               : 0;
            if (seat.untimed != 0)
                run_overlay::voidRun(seat.untimed == kSignedOut ? "SIGNED OUT" : seat.untimed == kLost ? "OFFLINE" : "SLOWDOWN");
        }

        // Each poll: the first note's time to start the clock at (onUiPoll
        // does), and the last's to end it.
        void timeNotes(Recorder &seat, const guest::GuitarTrackWatcherImpl &watcher, float ms)
        {
            checkTime(seat, ms);
            if (seat.notesOver)
                return;
            const auto gems = watcher.gems();
            const int count = gems.size();
            if (count == 0)
                return;
            if (!seat.notesOn && ms >= gems[0].ms() - watcher.slop())
            {
                seat.notesOn = true;
                seat.notesOnMs = ms;
                seat.notesOnAt = std::chrono::steady_clock::now();
            }
            if (const guest::GameGem last = gems[count - 1]; ms > last.ms() + last.lengthMs() + watcher.slop())
            {
                seat.notesOver = true;
                board_client::endClock(seat.clock, ms);
            }
        }

        struct PollTag;
        void onPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (!s_replay.on)
            {
                const uint32_t matcher = GPR_U32(ctx, 4);
                const uint32_t watcher = guest::BeatMatcher(rdram, matcher).swingWatcher();
                if (!watcher)
                    return;
                const int player = guest::GuitarTrackWatcherImpl(rdram, watcher).player();
                if (player < 0 || player >= int(s_seats.size()))
                    return;
                Recorder &seat = s_seats[size_t(player)];
                const float ms = ctx->f[12];
                // A new run: another BeatMatcher, or the same one back at the
                // song's start (retried from the fail screen keeps it).
                if (matcher != seat.matcher || (ms < 500.0f && seat.lastMs > 1000.0f))
                {
                    seat.matcher = matcher;
                    seat.buf.clear();
                    s_paused = false;
                    seat.clock.reset();
                    seat.controller.clear();
                    seat.notesOn = seat.clockAsked = seat.notesOver = false;
                    seat.untimed = 0;
                }
                seat.lastMs = ms;
                seat.recording = true;
                timeNotes(seat, guest::GuitarTrackWatcherImpl(rdram, watcher), ms);
                write(seat, "P %08x\n", std::bit_cast<uint32_t>(ms));
                seat.unreadSeen = false;
                seat.unreadMs = kNone;
                return;
            }
            const std::vector<Entry> &log = s_replay.log;
            size_t &at = s_replay.at;
            s_replay.started = true;
            ++s_polls;
            s_readDone = false;
            s_fedUnread = kNone;
            while (at < log.size() && !log[at].poll)
            {
                ++at;
                ++s_skipped;
            }
            if (at >= log.size())
                return;
            ctx->f[12] = std::bit_cast<float>(log[at++].ms);
            // The read that follows holds the press the frame's passes saw.
            if (at < log.size() && !log[at].poll && log[at].hasUnread)
                s_fedUnread = std::bit_cast<float>(log[at].unread);
        }

        struct DtorTag;
        void onDtor(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            for (Recorder &seat : s_seats)
                if (GPR_U32(ctx, 4) == seat.matcher)
                {
                    seat.recording = false;
                    seat.matcher = 0u;
                }
            if (s_replay.on)
                std::cerr << "[runlog] matcher gone after " << s_polls << " polls, at " << s_replay.at << "/" << s_replay.log.size()
                          << ", skipped " << s_skipped << " reads, reused " << s_reused << std::endl;
        }

        bool s_songUp = false; // the song's screen is
        uint32_t s_songs = 0;  // times it came up, which tells an answer to an earlier song's run
        // A seat's save icon (ui/background_save.h) to come once the song's
        // screen has gone: whose theme's, empty for none, and whether its run
        // was never sent, a cross at once.
        struct Icon
        {
            std::string theme;
            bool unsent = false;
        };
        std::array<Icon, 2> s_icons;
        // Whether the icon is up for the runs left from the last launch: once,
        // till a song is played.
        enum class LeftIcon
        {
            kNotYet,
            kUp,
            kOver
        };
        LeftIcon s_leftIcon = LeftIcon::kNotYet;
        // The newspaper's line in the streak's place (results_screen.dta): -1
        // for the streak itself, 0 while the answer is waited on, below -1 one
        // of kWords, else the run's place on the board.
        int s_place = -1;
        bool s_worded = false; // it is for the last song's run, not the streak from the start

        // Local builds keep Pro Face-Off's runs and what the board said too, for
        // ghc-server's tools/check.py; every build keeps a solo run.
#ifdef GHC_PLAYER_BUILD
        constexpr bool kKeepAll = false;
#else
        constexpr bool kKeepAll = true;
#endif

        void put(const std::filesystem::path &path, const std::string &bytes)
        {
            ini::writeReplacing(path.string(), [&bytes](std::ofstream &out) { out << bytes; }, std::ios::binary);
        }

        // A custom chart and its song.ini, kept once under its MD5: the
        // song's folder may change or go.
        void keepChart(const std::string &md5, const board_client::Chart &chart)
        {
            const std::filesystem::path charts = save::besideSave("runs/charts");
            std::error_code failed;
            std::filesystem::create_directories(charts, failed);
            const std::filesystem::path kept = charts / (md5 + std::filesystem::path(chart.name).extension().string());
            if (std::filesystem::exists(kept, failed))
                return;
            put(charts / (md5 + ".ini"), chart.ini);
            put(kept, chart.bytes);
        }

        // What the newspaper says of a run the board did not place, by its
        // answer's verdict: the run being wrong, or what the player can do
        // about it. Any other is the last, its reason in the log alone.
        // DRAFT copy: Noah writes the real words, here and nowhere else.
        struct Words
        {
            int place; // s_place's
            const char *verdict, *line;
        };
        constexpr Words kWords[] = {
            {-3, "outdated", "Client update required"},
            {kSignedOut, "signedout", "Sign in again"},
            {kRejected, "rejected", "Run rejected"},
            {kPaused, "paused", "No pausing!"}, // not sent, so no service's
            {kLost, "untimed", "No connection!"},
            {kLate, "pace", "Game ran too slow!"},
            {kUnsent, "", "Couldn't submit score"},
        };

        int placeOf(const board_client::Answer &answer)
        {
            // One past the thousands is on the board with no place to say.
            if (answer.verdict == "accepted")
                return answer.place > 0u ? static_cast<int>(answer.place) : -1;
            // Not at its speed is lag, for anyone honest; a setting only keeps
            // it off the boards.
            const std::string verdict = answer.code == "pace" ? "pace" : answer.code == "settings" ? "" : answer.verdict;
            const auto at = std::find_if(std::begin(kWords), std::end(kWords), [&](const Words &words) { return verdict == words.verdict; });
            return at != std::end(kWords) ? at->place : kUnsent;
        }

        std::string lineFor(int place)
        {
            const auto at = std::find_if(std::begin(kWords), std::end(kWords), [place](const Words &words) { return words.place == place; });
            return at != std::end(kWords) ? at->line : "";
        }

        // A local build's <run>.answer: what the board said of it.
        void keepAnswer(const std::string &path, const board_client::Answer &answer)
        {
            if (kKeepAll && !path.empty())
                std::ofstream(path + ".answer", std::ios::binary)
                    << (answer.verdict.empty() ? "no answer" : answer.verdict) << (answer.code.empty() ? "" : ":")
                    << answer.code << (answer.why.empty() ? "" : " ") << answer.why << "\n";
        }

        // Who a run's answer is shown to, and how.
        struct Shown
        {
            int seat;
            std::string theme;
            bool worded; // the newspaper has a line for it: a solo quickplay song's
            bool ranked = true; // its place is a new one, their best on any difficulty
        };

        // An answer on the song's screens: the seat's save icon a tick or a
        // cross, and the newspaper's line.
        void showAnswer(const board_client::Answer &answer, const Shown &shown)
        {
            const int place = placeOf(answer);
            if (shown.worded)
                s_place = place > 0 && !shown.ranked ? -1 : place;
            background_save::boardAnswer(answer.verdict == "accepted", shown.seat);
        }

        // The run's file sent to the board `key`, if it beats what is there;
        // `path` where a local build keeps it. One sent for its accuracy or
        // full combo alone is not shown.
        void submit(const std::string &run, const std::string &key, uint32_t score, uint32_t accuracy, bool fullCombo,
                    const board_client::Chart &chart, const std::shared_ptr<board_client::SongClock> &clock,
                    const std::string &path, int profile, const Shown &shown)
        {
            const bool best = !board_client::beaten(profile, key, score);
            const bool sent = board_client::submit(
                profile, key, score, accuracy, fullCombo, run, chart, clock, [path, best, shown, song = s_songs](const board_client::Answer &answer)
                {
                    keepAnswer(path, answer);
                    if (best && song == s_songs)
                        showAnswer(answer, shown);
                });
            std::cerr << "[board] " << (sent ? "sent to " : "no better than the best on ") << key << std::endl;
            if (!sent || !best)
                return;
            s_icons[size_t(shown.seat)] = {shown.theme};
            if (shown.worded)
                s_worded = true, s_place = 0;
        }

        // The save icon's moves: up for the runs just played once the song's
        // screen has gone, before tick() brings an answer, and for those left
        // from the last launch as they go again.
        void moveIcons(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (s_songUp)
                return;
            for (size_t seat = 0; seat < s_icons.size(); ++seat)
                if (const Icon its = std::exchange(s_icons[seat], {}); !its.theme.empty())
                {
                    background_save::awaitBoard(its.theme, static_cast<int>(seat));
                    if (its.unsent)
                        background_save::boardAnswer(false, static_cast<int>(seat));
                }
            if (s_leftIcon == LeftIcon::kOver)
                return;
            const auto left = board_client::left();
            if (left == board_client::Left::kSending && s_leftIcon == LeftIcon::kNotYet)
            {
                s_leftIcon = LeftIcon::kUp;
                const R5900Context saved = *ctx;
                script::run(rdram, ctx, runtime, "{ghc_board_left {campaigns active}}");
                *ctx = saved;
            }
            else if (left != board_client::Left::kSending && s_leftIcon == LeftIcon::kUp)
            {
                s_leftIcon = LeftIcon::kOver;
                background_save::boardAnswer(left == board_client::Left::kSent);
            }
        }

        struct UiPollTag;
        void onUiPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            for (size_t seat = 0; seat < s_seats.size(); ++seat)
                if (Recorder &its = s_seats[seat]; its.recording && its.notesOn && !std::exchange(its.clockAsked, true))
                {
                    const R5900Context saved = *ctx;
                    const std::string n = std::to_string(seat);
                    script::run(rdram, ctx, runtime,
                                "{ghc_runlog_clock " + n + " {gamecfg get mode} {game num_players} {game get_song} "
                                "{game get_difficulty_sym " + n + "} {gamecfg get_track_sym " + n + "}}");
                    *ctx = saved;
                }
            moveIcons(rdram, ctx, runtime);
            board_client::tick(s_songUp);
        }

        // {ghc_board_place}: the newspaper's line (see s_place).
        script::Node placeCommand(const script::Call &)
        {
            // The answer in words waits for the save icon's box to land.
            return {static_cast<uint32_t>(!s_worded || background_save::settled() ? s_place : 0), script::kInt};
        }

        // {ghc_board_line <place>}: the words for a place below -1.
        script::Node lineCommand(const script::Call &call)
        {
            return call.word(lineFor(static_cast<int>(call.number(1))));
        }

        // A run's file kept, and its custom song's chart with it: where it
        // went, for the answer to go beside.
        std::string keepRun(const std::string &run, const std::string &song, int seat, const custom::Song *custom,
                            const board_client::Chart &chart)
        {
            const char *fixed = std::getenv("GHC_RUNLOG_RECORD");
            std::string path =
                fixed ? fixed : save::besideSave("runs/" + song + "_" + std::to_string(std::time(nullptr)) + ".ghcrun");
            if (seat > 0)
                path += ".p" + std::to_string(seat + 1);
            std::error_code error;
            std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
            put(path, run);
            if (custom)
                keepChart(custom->chartMd5, chart);
            std::cerr << "[runlog] wrote " << path << ", " << run.size() << " bytes" << std::endl;
            return path;
        }

        // A song played alone for its score, in quickplay or a career: the
        // same boards.
        bool isSolo(const std::string &mode, int players)
        {
            return (mode == "quickplay" || mode == "career") && players == 1;
        }

        // Whether a player there plays the whole chart for a score of their
        // own: solo, or Pro Face-Off (multi_fo).
        bool canRank(const std::string &mode, int players)
        {
            return isSolo(mode, players) || mode == "multi_fo";
        }

        // Whether the settings are the ones the boards are played with, the
        // service's RANKED (judge_do.js).
        bool boardRules()
        {
            using namespace settings;
            return get(kTrackOnAtStart) != 0 && get(kSustainReleaseMs) == 100 && get(kWhammyHold) != 0 &&
                   get(kStrumLimit) == 0 && get(kStarPowerOverlap) != 0;
        }

        // {ghc_runlog_clock seat mode players song difficulty part}: a
        // player's first note, timed by the service if the run can rank.
        script::Node startClock(const script::Call &call)
        {
            const int seat = static_cast<int>(call.number(1));
            const auto profile = save::seatProfile(seat);
            if (!board_client::signedIn(profile) || !boardRules() || !canRank(call.symbol(2), static_cast<int>(call.number(3))))
                return {};
            Recorder &recorder = s_seats[size_t(seat)];
            recorder.controller = save::onlineController(seat);
            recorder.clock = board_client::startClock(
                *profile, save::playedKey(call.symbol(4), call.symbol(5), call.symbol(6), recorder.controller),
                recorder.notesOnMs);
            return {};
        }

        // {ghc_runlog_finish seat mode players song difficulty part score
        // streak stars hit passed theme won}: a player's run written and sent,
        // if it can rank; one that cannot only written, saying why.
        script::Node finish(const script::Call &call)
        {
            const int seat = static_cast<int>(call.number(1));
            const std::string mode = call.symbol(2);
            const int players = static_cast<int>(call.number(3));
            const std::string song = call.symbol(4), difficulty = call.symbol(5), part = call.symbol(6);
            Recorder &recorder = s_seats[size_t(seat)];
            // SetGameOver comes twice at a song's end; the first one takes it.
            if (recorder.buf.empty())
                return {};
            // A song that ends on its last note.
            if (!std::exchange(recorder.notesOver, true))
                board_client::endClock(recorder.clock, recorder.lastMs);
            const bool lost = call.number(13) == 0.0f;
            const bool solo = isSolo(mode, players);
            // A career's results are its own, and two players have no line of
            // theirs: the icon alone.
            Shown shown{seat, call.symbol(12), solo && mode != "career"};
            const bool whole = canRank(mode, players);
            const bool ranked = whole && boardRules() && !s_paused && recorder.untimed == 0 && !lost;
            const std::string controller = recorder.controller.empty() ? save::onlineController(seat) : recorder.controller;
            const auto profile = save::seatProfile(seat);
            // Not sent, which would leave a player signed in as it began
            // guessing: said, with a cross unless it was their own pause. Its
            // timing went first if both did (checkTime), as the ladder has it.
            if (const int why = recorder.untimed != 0 ? recorder.untimed : s_paused ? kPaused : 0; !lost && why != 0 && recorder.clock)
            {
                if (shown.worded)
                    s_worded = true, s_place = why;
                if (why != kPaused)
                    s_icons[size_t(seat)] = {shown.theme, true};
            }
            // A play counts whether or not the run ranks or beats anything.
            const auto custom = song.rfind("cs_", 0u) == 0u ? custom::catalog().find(song) : nullptr;
            if (profile && whole && !lost)
                board_client::played(*profile, save::onlineKey(song, difficulty, part, controller), custom ? custom::title(*custom) : "",
                                     custom ? custom::plain(custom::tag(custom->tags, "artist").value_or("")) : "");
            const std::string unranked = mode + ", " + std::to_string(players) + "p" + (s_paused ? ", paused" : "") +
                                         (recorder.untimed != 0 ? ", untimed" : "") + (boardRules() ? "" : ", settings") + (lost ? ", failed" : "");
            if (!ranked)
            {
                std::cerr << "[runlog] not ranked: " << unranked << std::endl;
                // Another mode's two players: no solo replay makes their score.
                if (players != 1)
                {
                    recorder.buf.clear();
                    recorder.recording = false;
                    return {};
                }
            }
            // With No Fail the meter ran out and the song played on: the run
            // is kept, on the board of failed runs. A Pro Face-Off player has
            // no meter to run out, so their log says No Fail and leaves whether
            // a solo song's would have to the judge.
            const bool noFailTicked = !solo || gh2::noFailTicked(), failed = solo && gh2::failedThisPlay();
            const tiers::Tally timing = tally::of(seat);

            std::ostringstream out;
            out << "# ghcrun 1\n"
                << "# version " << build::kVersion << "\n"
                << "# key " << save::playedKey(song, difficulty, part, controller) << "\n"
                << "# song " << song << "\n# difficulty " << difficulty << "\n# part " << part << "\n"
                << "# controller " << controller << "\n# player " << save::seatName(seat) << "\n"
                << "# time " << std::time(nullptr) << "\n"
                // Pro Face-Off scales points so two difficulties compare: what
                // it shows is no solo score, so none is claimed.
                << (mode == "multi_fo" ? "# faceoff_score " + std::to_string(int(call.number(7))) + "\n"
                                       : "# score " + std::to_string(int(call.number(7))) + "\n# stars " +
                                             std::to_string(int(call.number(9))) + "\n")
                << "# streak " << int(call.number(8)) << "\n# hit " << int(call.number(10)) << "\n"
                << "# passed " << int(call.number(11)) << "\n"
                << "# no_fail " << int(noFailTicked) << "\n"
                << (solo || !ranked ? "# failed " + std::to_string(int(failed)) + "\n" : "")
                << "# accuracy " << timing.accuracy() << "\n# tiers";
            for (const int n : timing.counts)
                out << ' ' << n;
            out << "\n# settings " << settings::describe(false) << "\n"
                << (custom ? "# chart " + custom->chartMd5 + "\n" : "")
                << (ranked ? "" : "# unranked " + unranked + "\n") << recorder.buf;
            recorder.buf.clear();
            recorder.recording = false;
            const bool kept = players == 1 || kKeepAll || std::getenv("GHC_RUNLOG_RECORD");
            const bool sent = ranked && board_client::signedIn(profile);
            if (!kept && !sent)
                return {};
            const auto run = run_file::packed(out.str());
            if (!run)
            {
                std::cerr << "[runlog] could not pack the run of " << song << std::endl;
                return {};
            }
            const board_client::Chart chart = custom ? custom::sentChart(*custom) : board_client::Chart{};
            const std::string path = kept ? keepRun(*run, song, seat, custom.get(), chart) : "";
            if (!sent)
                return {};
            const uint32_t score = mode == "multi_fo" ? board_client::kUnscored : static_cast<uint32_t>(call.number(7));
            const auto board = [&](const std::string &of) { return save::onlineKey(song, of, part, controller) + (failed ? ".failed" : ""); };
            shown.ranked = !board_client::beaten(*profile, board(board_client::kAll), score);
            const int streak = int(call.number(8)), hit = int(call.number(10)), passed = int(call.number(11));
            submit(*run, board(difficulty), score, timing.accuracy(), hit > 0 && passed == 0 && streak == hit, chart, recorder.clock, path, *profile, shown);
            return {};
        }
    }

    Replay &replay() { return s_replay; }

#ifndef GHC_PLAYER_BUILD
    bool load(const std::string &path)
    {
        std::ifstream file(path, std::ios::binary);
        const auto text = run_file::text({std::istreambuf_iterator<char>(file), {}});
        const auto pack = text ? run_pack::pack(*text) : std::nullopt;
        if (!pack)
        {
            std::cerr << "[runlog] no run in " << path << std::endl;
            return false;
        }
        Replay run{.on = true};
        run_pack::Reader in(reinterpret_cast<const uint8_t *>(pack->data()), pack->size());
        for (Entry e; in.next(e);)
            run.log.push_back(e);

        std::map<std::string, std::string> header; // "# <name> <value>" lines
        std::istringstream lines(in.header());
        for (std::string line; std::getline(lines, line);)
            if (const size_t space = line.find(' ', 2u); space != std::string::npos)
                header[line.substr(2u, space - 2u)] = line.substr(space + 1u);
        run.song = header["song"];
        run.difficulty = header["difficulty"];
        run.noFail = header["no_fail"] == "1";
        // <game>.<song>.<engine>.<part>.<difficulty>.<controller>[.s<speed>]
        std::vector<std::string> words;
        std::istringstream key(header["key"]);
        for (std::string one; std::getline(key, one, '.');)
            words.push_back(one);
        if (words.size() >= 6u)
        {
            run.engine = words[2];
            run.part = words[3];
            run.gamepad = words[5] == "gamepad";
            if (words.size() > 6u && words[6].size() > 1u)
                run.speed = std::atoi(words[6].c_str() + 1);
        }
        s_replay = std::move(run);
        s_polls = s_skipped = s_reused = 0;
        s_last = {false, 0u, 0u, {128u, 128u, 128u, 128u}};
        std::cerr << "[runlog] replaying " << s_replay.log.size() << " entries" << std::endl;
        return true;
    }

    bool replaying() { return std::getenv("GHC_RUNLOG_REPLAY") || std::getenv("GHC_JUDGE_SERVE"); }
#else
    bool replaying() { return false; }
#endif

    bool replayingGamepad() { return s_replay.gamepad && replaying(); }

    std::chrono::steady_clock::duration stepPeriod(std::chrono::steady_clock::duration period)
    {
        if (!feeding())
            return period;
        // `at` sits past the poll just made; the next poll's entry is ahead.
        const std::vector<Entry> &log = s_replay.log;
        size_t next = s_replay.at;
        while (next < log.size() && !log[next].poll)
            ++next;
        if (next >= log.size() || s_replay.at == 0)
            return period;
        size_t last = s_replay.at - 1;
        while (last > 0 && !log[last].poll)
            --last;
        const float dt = std::clamp(std::bit_cast<float>(log[next].ms) - std::bit_cast<float>(log[last].ms), 1.0f, 100.0f);
        return std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<float, std::milli>(dt));
    }

    void pad(int port, uint16_t &pressed, uint8_t &lx, uint8_t &ly, uint8_t &rx, uint8_t &ry)
    {
        if (Recorder *seat = recorder(port))
        {
            if (!std::isnan(seat->unreadMs))
                write(*seat, "U %08x\n", std::bit_cast<uint32_t>(seat->unreadMs));
            // The frame's passes were checked before its read: later calls
            // are not what the log holds.
            seat->unreadSeen = true;
            seat->unreadMs = kNone;
            write(*seat, "R %04x %u %u %u %u\n", pressed, lx, ly, rx, ry);
            return;
        }
        if (port != 0 || !feeding())
            return;
        s_fedPress.fill(kNone);
        s_readDone = true;
        if (s_replay.at < s_replay.log.size() && !s_replay.log[s_replay.at].poll)
        {
            s_last = s_replay.log[s_replay.at++];
            for (uint8_t i = 0; i < s_last.presses; ++i)
                s_fedPress[s_last.press[i].bit] = std::bit_cast<float>(s_last.press[i].ms);
        }
        else
            ++s_reused;
        pressed = s_last.pressed;
        lx = s_last.axes[0];
        ly = s_last.axes[1];
        rx = s_last.axes[2];
        ry = s_last.axes[3];
    }

    void press(int port, uint16_t bit, float ms)
    {
        if (Recorder *seat = recorder(port))
            write(*seat, "C %u %08x\n", bit, std::bit_cast<uint32_t>(ms));
    }

    void unread(int port, float ms)
    {
        Recorder *seat = recorder(port);
        if (!seat || seat->unreadSeen)
            return;
        seat->unreadSeen = true;
        seat->unreadMs = ms;
    }

    bool feeding() { return s_replay.on && s_replay.started; }

    float fedPressMs(uint16_t bit) { return bit == 0u ? kNone : s_fedPress[std::countr_zero(bit)]; }

    float fedUnreadMs() { return s_readDone ? kNone : s_fedUnread; }

    void screen(const std::string &name)
    {
        s_songUp = name == "game_screen";
        // A new song: the last one's line is no more.
        if (s_songUp)
        {
            s_place = -1;
            s_worded = false;
            ++s_songs;
            s_leftIcon = LeftIcon::kOver;
            background_save::dropBoards();
        }
        if (recording() && run_overlay::pauseVoids(name))
            s_paused = true;
    }

    void gameOver(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, bool won)
    {
        if (s_replay.on || !recording())
            return;
        const R5900Context saved = *ctx;
        for (size_t seat = 0; seat < s_seats.size(); ++seat)
        {
            if (!s_seats[seat].recording)
                continue;
            const std::string n = std::to_string(seat), player = "{player" + n + " ";
            script::run(rdram, ctx, runtime,
                        "{ghc_runlog_finish " + n + " {gamecfg get mode} {game num_players} {game get_song} "
                        "{game get_difficulty_sym " + n + "} {gamecfg get_track_sym " + n + "} " +
                            player + "score} " + player + "longest_streak} " + player + "num_stars} " +
                            player + "gems_hit} " + player + "gems_passed} {campaigns active} " +
                            (won ? "1" : "0") + "}");
            *ctx = saved;
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        EntryHook<UiPollTag>::install(runtime, addresses.uiManagerPoll, onUiPoll);
#ifndef GHC_PLAYER_BUILD
        if (const char *path = std::getenv("GHC_RUNLOG_REPLAY"))
            load(path);
#endif
        script::addCommand("ghc_replaying",
                           [](const script::Call &) { return script::Node{s_replay.on ? 1u : 0u, script::kInt}; });
        script::addCommand("ghc_runlog_clock", startClock);
        script::addCommand("ghc_runlog_finish", finish);
        script::addCommand("ghc_board_place", placeCommand);
        script::addCommand("ghc_board_line", lineCommand);
        // {ghc_board_left <theme>}: the icon up for the last launch's runs.
        script::addCommand("ghc_board_left", [](const script::Call &call) -> script::Node
                           {
                               background_save::awaitBoard(call.symbol(1));
                               return {};
                           });
#ifndef GHC_PLAYER_BUILD
        // Scenarios: {ghc_board_fake wait <theme> [<seat>]}, then
        // {ghc_board_fake <verdict> [<code> [<seat>]]}, the service's own or
        // none for no answer; an accepted run comes 14th.
        script::addCommand("ghc_board_fake", [](const script::Call &call) -> script::Node
                           {
                               const std::string what = call.symbol(1);
                               const int seat = call.size() > 3 ? static_cast<int>(call.number(3)) : 0;
                               if (what == "wait")
                               {
                                   s_worded = true, s_place = 0;
                                   background_save::awaitBoard(call.symbol(2), seat);
                               }
                               else
                                   showAnswer({what == "none" ? "" : what, call.size() > 2 ? call.symbol(2) : "", "", 14u}, {seat, "", true});
                               return {};
                           });
#endif
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<DtorTag>::install(runtime, addresses.beatMatcherDtor, onDtor);
    }
}
