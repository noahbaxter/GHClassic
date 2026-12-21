#pragma once

// run_log: player 0's song as the game judged it, a line a frame, so any run
// can be judged or measured again. Each BeatMatcher::Poll's song ms and each
// pad read of port 0 from the song's first poll on, with the time each button
// changed, under a header. Every solo song that ends, won or failed, is kept
// packed (online/run_pack.h) and deflated as runs/<song>_<time>.ghcrun beside
// the save (GHC_RUNLOG_RECORD=<path> for one path instead), a custom song's
// chart once in runs/charts/ under its MD5.
//
// Outside player builds, GHC_RUNLOG_REPLAY=<path> plays one back: each poll's
// ms forced to the logged one, each read of port 0 answered from the log, and
// a hidden muted run stepped a logged frame at a time (stepPeriod).

#include "addresses.h"

#include <chrono>
#include <cstdint>
#include <string>

class PS2Runtime;
struct R5900Context;

namespace gh2::run_log
{
    void install(PS2Runtime &runtime, const Addresses &addresses);
    bool replaying();
    // Replaying a log played on a gamepad: seat 0 is one, as it was.
    bool replayingGamepad();
    // Replaying, the stepped clock's next frame: the logged song time from
    // this poll to the next, else `period`.
    std::chrono::steady_clock::duration stepPeriod(std::chrono::steady_clock::duration period);
    // Port 0's read, recorded or replaced.
    void pad(uint16_t &pressed, uint8_t &lx, uint8_t &ly, uint8_t &rx, uint8_t &ry);
    // The times press_time judges presses at (host/pad.h's pressMs and
    // unreadPressMs), which no frame holds. Recording, after a read's pad():
    // `press`, the song ms a bit (0 to 15) changed at in that read, and
    // `unread`, a press waiting to be read when the frame's passes were
    // checked (the first call before its read counts; a "U" line before its
    // "R", a "C" line after for each press). Replaying, a log gives them back.
    void press(uint16_t bit, float ms);
    void unread(float ms);
    bool feeding();
    float fedPressMs(uint16_t bit);
    float fedUnreadMs();
    // A screen gone to; a pause mid-song is noted on the run.
    void screen(const std::string &name);
    // GamePanel::SetGameOver, from save/results.cpp.
    void gameOver(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, bool won);
}
