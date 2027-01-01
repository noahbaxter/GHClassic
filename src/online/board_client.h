#pragma once

// The online service (ghc-server's Worker) from the game's side. A profile is
// signed in to it through online/account.h; everything here works for the
// profiles that are, and with none the game is as it was offline.
//
//   Boards   the one being looked at, asked for as it is and kept a while.
//   Runs     a finished run that beats the player's best score or accuracy on
//            the service is put in an outbox, on disk, and sent to be judged.
//            It stays there till it is answered: with no network, or turned
//            away for now, it goes again whenever the game next can, even
//            next launch; one the judge cannot rule on yet waits for another
//            judge. Only a song timed as it was played (startClock) counts.
//   Plays    a finished song is counted, on disk, and the counts sent
//            together after a run is answered and at launch.
//   Names    the service's name for a profile's account is the profile's.
//   Scores   a profile signing in brings its bests home from the boards.
//
// Everything is called on the game's thread, and answers come on it, from
// tick().

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gh2::board_client
{
    // Whether any profile on this machine is signed in: the boards show the
    // service's runs.
    bool on();
    // Whether this one is.
    bool signedIn(std::optional<int> profile);

    // What came of a run.
    struct Answer
    {
        // The service's word (judge_do.js's top): "accepted", "rejected",
        // "untimed" (startClock), "banned", "toolong" and "outdated" are the
        // last of the run. "unjudged" and "unsupported" keep it for a judge
        // that can rule on it, and "busy" till after 00:00 UTC. "signedout",
        // the game's own, is a session that is over: the run waits for the
        // next. Empty for no answer in a minute, though one may still come.
        std::string verdict;
        std::string code; // the service's, for what kind of verdict it is
        std::string why;  // and in words, for the logs
        // The place the player's best has, from 1 (0 past the thousands).
        uint32_t place = 0u;
    };

    // A custom song's chart as the judge takes it: its file's name and bytes,
    // and its song.ini. All empty for a disc song's.
    struct Chart
    {
        std::string name, bytes, ini;
    };

    // A song timed by the service as it is played (ghc-server's
    // worker/src/clock.js): nothing in a run says how fast it went. From its
    // first note, on the board `key` (save::playedKey), to its last, each at
    // its song ms; submit gives it the run. With no network at any of them the
    // run is "untimed", and on no board.
    struct SongClock;
    std::shared_ptr<SongClock> startClock(int profile, const std::string &key, float ms);
    void endClock(const std::shared_ptr<SongClock> &clock, float ms);
    // Why the service was asked and gave no time, if it did: the run is
    // "untimed". Signed out is a session that is over.
    enum class Untimed
    {
        kNo,
        kLost,
        kSignedOut
    };
    Untimed untimed(const std::shared_ptr<SongClock> &clock);

    // A solo song `profile` finished, on the board `key`, beaten or not.
    // Nothing for one not signed in. `title` and `artist` are a custom song's
    // (Latin-1), which the service has no other way to know without a run.
    void played(int profile, const std::string &key, const std::string &title = {}, const std::string &artist = {});

    // A run whose solo score the game does not know (a Pro Face-Off's, its
    // points scaled so two difficulties compare): sent whatever is there, for
    // the judge to score.
    constexpr uint32_t kUnscored = 0xffffffffu;
    // Whether the profile's best on the board, there or on its way, is as
    // good a score.
    bool beaten(int profile, const std::string &key, uint32_t score);
    // The run of this file (run_file::packed), for `profile`, on the board
    // `key` (save::onlineKey). False, and not sent, for one that beats neither
    // the best score nor the best `accuracy` (tiers.h, hundredths of a percent)
    // the service has and is no first `fullCombo`, or that one already waiting
    // is as good as in all. `answered` is called with the service's answer, or
    // with none after a minute, then again if it comes.
    bool submit(int profile, const std::string &key, uint32_t score, uint32_t accuracy, bool fullCombo,
                const std::string &run, const Chart &chart, const std::shared_ptr<SongClock> &clock,
                std::function<void(const Answer &answer)> answered);
    // The runs not answered when the game last ran, on their way again: none
    // there were, still going, all accepted, or not (a minute with no answer
    // too, though they keep going).
    enum class Left
    {
        kNone,
        kSending,
        kSent,
        kFailed
    };
    Left left();

    struct Row
    {
        std::string name; // as shown: a name another row shares has its number
        uint32_t score = 0u;
        bool fullCombo = false;
        bool mine = false; // the profile looking at the board
        std::string difficulty; // "expert" to "easy"
        std::string controller; // "guitar", "gamepad" or "keyboard"
    };
    // For a key's difficulty or controller (save::onlineKey): the board of
    // every one, a player on it once, by their best.
    constexpr const char *kAll = "all";
    // The board's best runs, best first, as last read, asked for again where
    // that was a while ago: none if no profile is signed in. `forProfile` is
    // who looks, whose row is `mine`, and who sees their own best whatever
    // the board has yet.
    std::optional<std::vector<Row>> board(const std::string &key, std::optional<int> forProfile);
    // Whether the board is on its way for the first time.
    bool loading(const std::string &key);
    // What the board's song has runs on, "<engine>.<part>[.s<speed>]" each, as
    // the board was last read.
    std::vector<std::string> others(const std::string &key);
    // Whether it was asked for and never came.
    bool failed(const std::string &key);
    // Whether the service asks for the board's chart, to judge its runs again
    // after a mistake of its own: true once, for a custom song on a board
    // just read. giveChart sends it.
    bool wantsChart(const std::string &key);
    void giveChart(int profile, const std::string &key, const Chart &chart);

    // Once a UI frame. `songUp` while a song's screen is: answers are held
    // till it is gone.
    void tick(bool songUp);
}
