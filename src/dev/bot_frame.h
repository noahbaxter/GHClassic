#pragma once

// bot_frame: a guitarist for scenarios, playing player 0's guitar track
// at set song times to check the note engine's rules (note_engine.h) the way
// a player meets them. Each action goes in as GuitarController::OnMsg
// (retail 0x236798, 0x236908) sends a pad's: frets to BeatMatcher's
// FretButtonDown and FretButtonUp, a fret pressed with none at or above it
// held a hammer-on (NonStrumSwing), the highest of several let go a pull-off,
// and the strum bar a Swing on the highest fret held.
//
// Times are the watcher's, the song's ms plus its sync, as gems are judged.
// An action goes in on the frame nearest its time; the log says how near.
//
//   {ghc_play now}                    the time now
//   {ghc_play gems}                   how many gems the track has
//   {ghc_play hopos}                  how many of them are HOPOs
//   {ghc_play gem <i> ms|frets|hopo|nosustain|phrase|played|low|high}  low
//                                     and high: its lowest and highest fret,
//                                     as a bit mask; phrase: its star phrase
//                                     flags (1 first, 2 in, 4 last)
//   {ghc_play find lone|hammer|run|repeat <ms>}  the first such gem from then
//                                     on, or -1. lone: one fret, no HOPO, 400 ms
//                                     from any other gem. hammer: a one-fret
//                                     HOPO, with 150 ms clear each side, after a
//                                     one-fret gem. run: the first of ten gems
//                                     100 ms or more apart, 170 ms after the
//                                     gem before, which has passed by then.
//                                     repeat: a two-fret chord the next gem
//                                     repeats 200 ms or more on, 300 ms clear
//                                     of the gems around them
//   {ghc_play strum <i> <offset>}     at the gem's ms plus offset: every fret let
//                                     go, the gem's pressed, then a strum; its
//                                     frets stay held
//   {ghc_play press <i> <offset>}     the gem's frets pressed then
//   {ghc_play lift <i> <offset>}      the gem's frets let go then, those above
//                                     every other held a pull-off
//   {ghc_play hammer <i> <offset>}    its fret hammered on then, or pulled off to
//                                     where it is below the frets held
//   {ghc_play release <ms>}           every fret let go then
//   {ghc_play pad_tap <i> <offset> [<frets>]}  a DualShock's press, as
//                                     JoypadController::OnMsg (0x237030) sends
//                                     it: each fret not held a Swing, no strum.
//                                     The gem's frets unless a bit mask is given
//   {ghc_play pad_lift <ms> <frets>}  a DualShock letting go of those frets
//   {ghc_play play <i> <count>}       that many gems from it strummed on time,
//                                     each with only its own frets held
//   {ghc_play strum_at <ms> <frets>}  every fret let go, those of the bit mask
//                                     pressed, a strum: 0 strums on no fret
//   {ghc_play press_at <ms> <frets>}  the bit mask's frets pressed then
//   {ghc_play strum_only <ms>}        a strum on the frets held
//   {ghc_play tilt <ms>}              the guitar tilted: star power, if ready
//   {ghc_play mark <ms> <var> score|streak|hit|miss|pass}  $var set to player
//                                     0's score or streak then, or how many
//                                     Player::Hit, Miss or Pass calls this
//                                     song, in order with the actions at that ms
//   {ghc_play count hit|miss|pass}    those calls so far this song; each is
//                                     logged with its gem and time, as is
//                                     StarPower::MissOrPass's
//   {ghc_play count twice}            gems any player's hit or pass was called
//                                     for again, this launch; always 0
//   {ghc_play star energy|state|on}   player 0's star power meter, phrase
//                                     state (0 none, 1 missed, 2 in, 3 won),
//                                     and whether it is on
//   {ghc_play scoring crowd|stars <difficulty>}  the live config's crowd range
//                                     low end, or top star threshold
//   {ghc_play idle}                   TRUE once every action has gone in
//   {ghc_play worst}                  the furthest a strum or fret press has
//                                     gone in from its time this song, ms: past
//                                     a frame's half, the game stalled
//   {ghc_play dump}                   every gem to the log, with its tick,
//                                     HOPO, no-sustain and phrase flags

#include "addresses.h"

class PS2Runtime;

namespace gh2::bot_frame
{
    void install(PS2Runtime &runtime, const Addresses &addresses);
}
