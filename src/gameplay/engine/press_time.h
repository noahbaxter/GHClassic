#pragma once

// Each press judged at the song time it happened, not its frame's.
//
// GH2 judges a press against BeatMatcher's now (+0xa4), set once a frame by
// BeatMatcher::Poll (0x235340), so a press was up to a frame off, a frame
// rate moved the mean, and a hitch judged it against a clock that stood
// still. Every clock read while a press is handled comes from that now:
// BeatMatcher::Swing loads it, and the watcher under it (Swing, TryToHopo,
// TryToFinishSwing, KillSustain, OnHit, HitGem, OnMiss, SendMiss) asks for it
// through GetNow (0x38ccc0, BeatMatcher's alone). So around each of
// BeatMatcher's press entries (Swing 0x2356b8, FretButtonDown 0x235568,
// FretButtonUp 0x235610, NonStrumSwing 0x2358f0) now is the press's: the song
// time its button changed (host/pad.h's changedMs, polled every millisecond,
// timed by the song's music), shifted as the song clock is
// (settings/latency.h); then put
// back, so Poll's frame-driven rules (passes, fret and HOPO timeouts,
// sustains) stay on the frame clock.
//
// Two of GH2's rules are "in the same frame": TryToHopo takes nothing at the
// ms of the last hit (+0x94), and Swing ignores a press at the ms a chord
// finished (+0x90), each compared to now with ==. Kept as they were: one set
// this frame is moved to the press's ms for the call, one from an earlier
// frame never matches.
//
// Presses are handled after the frame's clock is read, so most are judged
// before now. A track's presses are never judged before the one before it:
// GH2's guards (the strum limit, SendMiss's 50 ms, the chord deadline) assume
// its time never runs back. Known limit: CheckForPasses runs on the frame's
// now first, so a press within a frame of a gem's late edge can find it
// passed already.

#include "addresses.h"

class PS2Runtime;

namespace gh2::press_time
{
    // Off judges on the frame's time, as GH2 did: for measuring the two
    // side by side ({ghc_bot_live frame_judge}, dev/bot_live.h), never a setting.
    inline bool on = true;

    // After every other hook on those four, so the press's now is in place
    // before any of them reads it.
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
