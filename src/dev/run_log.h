#pragma once

// run_log: each player's song as the game judged it, a line a frame, so any
// run can be judged or measured again. Each BeatMatcher::Poll's song ms and
// each pad read of their port from the song's first poll on, with the time
// each button changed, under a header. Every solo song that ends, won or
// failed, is kept packed (online/run_pack.h) and deflated as
// runs/<song>_<time>.ghcrun beside the save (GHC_RUNLOG_RECORD=<path> for one
// path instead), a custom song's chart once in runs/charts/ under its MD5; one
// no board takes says why, "# unranked <why>". A won solo song, in quickplay
// or a career, or Pro Face-Off's, with no pause goes to the online service too
// (online/board_client.h), where its player's profile is signed in, a local
// build keeping the answer beside the run (<run>.answer).
//
// Outside player builds, GHC_RUNLOG_REPLAY=<path> plays one back, packed or
// text, always as player 0: each poll's ms forced to the logged one, each read
// of port 0 answered from the log, and a hidden muted run stepped a logged
// frame at a time (stepPeriod). dev/judge.h judges one with no song played.

#include "addresses.h"
#include "online/run_pack.h"

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

class PS2Runtime;
struct R5900Context;

namespace gh2::run_log
{
    void install(PS2Runtime &runtime, const Addresses &addresses);

    // The log replayed, and what its header says of the run.
    struct Replay
    {
        bool on = false, started = false; // from the song's first poll
        std::vector<run_pack::Entry> log;
        size_t at = 0; // the next entry
        std::string song, difficulty, engine = "gh2", part = "guitar";
        int speed = 100;
        bool gamepad = false, noFail = false;
    };
    Replay &replay();
    // A run's file to replay, from its start; false for no run. Not in player
    // builds.
    bool load(const std::string &path);
    bool replaying();
    // Replaying a log played on a gamepad: seat 0 is one, as it was.
    bool replayingGamepad();
    // Replaying, the stepped clock's next frame: the logged song time from
    // this poll to the next, else `period`.
    std::chrono::steady_clock::duration stepPeriod(std::chrono::steady_clock::duration period);
    // A port's read, recorded; port 0's replaced in a replay.
    void pad(int port, uint16_t &pressed, uint8_t &lx, uint8_t &ly, uint8_t &rx, uint8_t &ry);
    // The times press_time judges presses at (host/pad.h's pressMs and
    // pressesKnownMs), which no frame holds. Recording, after a read's pad():
    // `press`, the song ms a bit (0 to 15) changed at in that read, and
    // `unread`, how far the frame's passes were checked where that is short
    // of the frame (the first call before its read counts; a "U" line before its
    // "R", a "C" line after for each press). Replaying, a log gives them back.
    void press(int port, uint16_t bit, float ms);
    void unread(int port, float ms);
    bool feeding();
    float fedPressMs(uint16_t bit);
    float fedUnreadMs();
    // A screen gone to; a pause mid-song keeps the run off the boards.
    void screen(const std::string &name);
    // GamePanel::SetGameOver, from save/results.cpp.
    void gameOver(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, bool won);
}
