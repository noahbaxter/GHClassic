// Audio and video latency, each the ms by which that half reaches the
// player late, from settings.ini.
//
// GH2 has one offset, Options +0x3C, negative when the player is late.
// Options::SetSyncOffset (0x10ded8) stores it and pushes it into the live
// BeatMatch (each TrackWatcherImpl, +0x28) and Players (+0x104); BeatMatch's
// constructor (0x120f48) builds its Players, then reads +0x3C for the new
// song. Only judgement reads it. The gems scroll on the song clock
// (TrackPanel::Poll reads TaskMgr::Seconds, which GamePanel::Poll sets from
// BeatMatch::Poll, which reads PlayerMatcher::GetSongMs).
//
// The song clock, which notes are judged by, runs audio behind the music, and
// the picture's (TaskMgr's) runs video ahead of that, so the sound and picture
// of one moment arrive together. The game's offset stays 0: the service judges
// a run by its song clock alone, so video must move only the picture. The
// clock is StreamEE's VarTimer, held to the IOP's played position
// (synth.cpp), so the shift goes where the time is read, not into the timer.
//
// The measured screen delay (host/screen_delay.h) and sound delay
// (host/audio.h) are added on top: video and audio are only what's past them.
//
// settings.ini owns both values, and every write of the game's offset is
// replaced, a save load's included. The game's lag screen, which measured
// audio but set the hit window, is replaced by src/ui/dta/lag_panel.dta, which
// sets the two through {latency ...}. Both start at their defaults, the
// port's own delays (settings.cpp); a save's offset was its TV's.
//
// A sound the game times off the picture's clock would come out that far off
// the music. The one musical case: game.dta's beat handler claps in
// star power through a script task 0.9 beats on. So a script task on the
// beat clock that plays a sound starts that much sooner, back on the music's
// timeline (ones on song seconds, an explosion, stay with the picture).
// Practice's clicks are the mix's own, at the song's time (synth/timeline.h).

#include "settings/latency.h"

#include "content/song_speed.h"
#include "dev/timing.h"
#include "gameplay/engine/song_time.h"
#include "host/audio.h"
#include "host/screen_delay.h"
#include "dta.h"
#include "guest.h"
#include "hook.h"
#include "script.h"
#include "settings/settings.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iostream>
#include <optional>
#include <utility>
namespace gh2
{
    namespace
    {
        constexpr uint32_t kSyncOffset = 0x3cu; // Options::mSyncOffset
        constexpr uint32_t kTaskBeats = 1u;     // Task::Units
        constexpr uint32_t kScript = 0x4cu;     // ScriptTask's DataArray, from its ctor (0x2c5040)
        constexpr uint32_t kCommand = 0x11u, kProperty = 0x13u; // DataNode types holding an array

        const Addresses *s_addresses = nullptr;
        PS2Runtime::RecompiledFunction s_getSongMs = nullptr;

        // Lateness is real time; the clock counts song time, which a song
        // slowed to s moves only s ms of in each.
        float songMs(float realMs)
        {
            return static_cast<float>(realMs) * static_cast<float>(song_speed::playing()) / 100.0f;
        }

        struct SetSyncOffsetTag;
        void onSetSyncOffset(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            ctx->f[12] = 0.0f;
        }

        using SongPos = std::array<uint8_t, 0x14>;
        std::optional<SongPos> s_picturePos; // the last beats were sent for, none for BeatMatch's own

        // A card with no save never calls SetSyncOffset.
        struct BeatMatchTag;
        void onBeatMatch(uint8_t *rdram, R5900Context *, PS2Runtime *)
        {
            s_picturePos.reset();
            store<float>(rdram, load<uint32_t>(rdram, s_addresses->theOptions) + kSyncOffset, 0.0f);
        }

        // A PlayerMatcher's StreamEE: its BeatMatchAudio (+0x34), that's
        // MasterAudio (+0x8), its stream (+0xC), as BeatMatchAudio::GetStream.
        constexpr uint32_t kStreamState = 0x4cu, kStreamPlaying = 4u, kStreamPaused = 5u; // StreamEE's; 3 is ready
        uint32_t songStream(uint8_t *rdram, uint32_t matcher)
        {
            return load<uint32_t>(rdram, load<uint32_t>(rdram, load<uint32_t>(rdram, matcher + 0x34u) + 0x8u) + 0xcu);
        }

        // The shift is taken up over this much song after its stream starts
        // playing, from none: GamePanel::Poll starts a song still to start
        // only once this is past -25 ms, so a section restarted from the
        // song's very start (a jump to 0, no lead-in) with audio 25 ms late
        // would wait there for ever; and the clock it holds never goes back,
        // so taken up at once it would stand still that long.
        constexpr float kShiftInMs = 1000.0f;
        std::optional<float> s_playingFrom; // the clock as its stream started, before the shift
        float s_shiftMs = 0.0f;             // the shift last given
        float s_soundMs = 0.0f;             // host/audio.h's, read as the song's stream started

        float audioMs() { return s_soundMs + static_cast<float>(settings::get(settings::kAudioLagMs)); }

        void getSongMs(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t returnTo = GPR_U32(ctx, 31), matcher = GPR_U32(ctx, 4);
            timing::clockRead();
            runtime->callGuestFunction(rdram, ctx, s_addresses->playerMatcherGetSongMs, {matcher}, s_getSongMs);
            const uint32_t stream = songStream(rdram, matcher);
            song_time::songStream(stream);
            const uint32_t state = load<uint32_t>(rdram, stream + kStreamState);
            if (state != kStreamPlaying && state != kStreamPaused)
                s_playingFrom.reset();
            else if (!s_playingFrom)
            {
                s_playingFrom = ctx->f[0];
                const float sound = soundDelayMs();
                if (std::fabs(sound - s_soundMs) >= 0.05f)
                    std::cerr << "[latency] sound to device " << sound << " ms" << std::endl;
                s_soundMs = sound;
            }
            const float in = s_playingFrom ? std::clamp((ctx->f[0] - *s_playingFrom) / kShiftInMs, 0.0f, 1.0f) : 0.0f;
            s_shiftMs = in * -songMs(audioMs());
            ctx->f[0] += s_shiftMs;
            ctx->pc = returnTo;
        }

        // The picture runs ahead by the screen delay and video. GamePanel::Poll never lets
        // TaskMgr's time go back, so its reads get the lead taken off and its
        // set gets it added. Judging never reads these. The venue's events (band,
        // lights, cameras, lips) and beats go by BeatMaster::Poll's own song
        // time, so they get it too.
        constexpr uint32_t kPollReadsSeconds = 0x106f80u, kPollReadsBeat = 0x106f98u, kPollSets = 0x106fb8u;
        constexpr uint32_t kPollVenue = 0x233f2cu, kPanelPollVenue = 0x107000u;
        constexpr float kTicksPerBeat = 480.0f;
        constexpr uint32_t kPollTellsPos = 0x233ef4u;
        constexpr uint32_t kMasterSong = 0x8u, kMasterPos = 0x20u, kMatchPos = 0x2cu; // BeatMaster's, BeatMatch's
        PS2Runtime::RecompiledFunction s_updateSongPos = nullptr;
        // A changing lead moves the highway at most 2% fast or slow.
        constexpr float kSlew = 0.02f;
        float s_leadMs = 0.0f;                    // in real ms
        float s_leadS = 0.0f, s_leadBeats = 0.0f; // as last added, on the song's clocks
        std::optional<float> s_lastS;
        float s_lastBeat = 0.0f, s_beatsPerS = 0.0f;
        uint64_t s_clockNs = 0;                   // when the last was set

        uint32_t taskClocks(uint8_t *rdram, R5900Context *ctx)
        {
            const uint32_t clocks = load<uint32_t>(rdram, GPR_U32(ctx, 4) + 0x28u);
            SET_GPR_U32(ctx, 2, clocks);
            ctx->pc = GPR_U32(ctx, 31);
            return clocks;
        }

        void taskSeconds(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const bool poll = GPR_U32(ctx, 31) == kPollReadsSeconds;
            ctx->f[0] = load<float>(rdram, taskClocks(rdram, ctx) + 0xcu) - (poll ? s_leadS : 0.0f);
        }

        void taskBeat(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const bool poll = GPR_U32(ctx, 31) == kPollReadsBeat;
            ctx->f[0] = load<float>(rdram, taskClocks(rdram, ctx) + 0x14u * kTaskBeats + 0xcu) - (poll ? s_leadBeats : 0.0f);
        }

        // The lead a song settles at, in real ms.
        float leadMs() { return screen_delay::ms() + static_cast<float>(settings::get(settings::kVideoLagMs)); }

        // GamePanel::Enter times practice's end, on TaskMgr's clock: held back
        // by the lead, so the last notes keep their whole hit window.
        constexpr uint32_t kEnterTimesEnd = 0x106b30u;
        struct TaskStartTag;
        void onTaskStart(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 31) == kEnterTimesEnd)
                ctx->f[12] += songMs(leadMs()) / 1000.0f;
        }

        struct SetSecondsBeatTag;
        void onSetSecondsBeat(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 31) != kPollSets)
                return;
            const float s = ctx->f[12], beat = ctx->f[13];
            const float target = leadMs();
            const float advance = s_lastS ? s - *s_lastS : -1.0f;
            if (advance < 0.0f || advance > 1.0f)
                s_leadMs = target;
            else
            {
                const float step = kSlew * advance * 1000.0f;
                s_leadMs += std::clamp(target - s_leadMs, -step, step);
                if (advance > 0.0f)
                    s_beatsPerS = (beat - s_lastBeat) / advance;
            }
            s_lastS = s;
            s_lastBeat = beat;
            s_leadS = songMs(s_leadMs) / 1000.0f;
            s_leadBeats = s_leadS * s_beatsPerS;
            s_clockNs = timing::now();
            ctx->f[12] += s_leadS;
            ctx->f[13] += s_leadBeats;
            if (onPictureClock)
                onPictureClock(s_clockNs, ctx->f[12]);
        }

        // The highway starts a hit's flames, a miss's smoke and a let go
        // sustain's end at the song's time, but runs them on the picture's:
        // unmoved, their first frames, a flame's sparks, were already past.
        struct TrackHitTag;
        struct TrackMissTag;
        struct TrackReleaseTag;
        void onTrackEffect(uint8_t *, R5900Context *ctx, PS2Runtime *) { ctx->f[12] += s_leadS * 1000.0f; }

        struct VenueEventsTag;
        void onVenueEvents(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 31) == kPollVenue || GPR_U32(ctx, 31) == kPanelPollVenue)
                ctx->f[12] += s_leadBeats * kTicksPerBeat;
        }

        // Its beats sent for the picture's time. BeatMatch still keeps the
        // song's own, which its players go by.
        void updateSongPos(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t returnTo = GPR_U32(ctx, 31), match = GPR_U32(ctx, 4), given = GPR_U32(ctx, 5);
            if (returnTo != kPollTellsPos || (s_leadS == 0.0f && !s_picturePos))
                return s_updateSongPos(rdram, ctx, runtime);
            uint8_t *const pos = getMemPtr(rdram, given), *const kept = getMemPtr(rdram, match + kMatchPos);
            SongPos song;
            std::memcpy(song.data(), pos, song.size());
            if (s_picturePos)
                std::memcpy(kept, s_picturePos->data(), song.size());
            ctx->f[12] = ctx->f[20] + s_leadS * 1000.0f; // the ms BeatMaster::Poll was given
            runtime->callGuestFunction(rdram, ctx, s_addresses->songDataCalcSongPos,
                                       {given, load<uint32_t>(rdram, given - kMasterPos + kMasterSong)});
            runtime->callGuestFunction(rdram, ctx, s_addresses->beatMatchUpdateSongPos, {match, given}, s_updateSongPos);
            std::memcpy(s_picturePos.emplace().data(), kept, song.size());
            std::memcpy(kept, song.data(), song.size());
            std::memcpy(pos, song.data(), song.size());
            ctx->pc = returnTo;
        }

        // DataArray: nodes at +0, size at +8; a node is {value, type}.
        bool playsSound(uint8_t *rdram, uint32_t array, int depth = 0)
        {
            if (array == 0u || depth > 8)
                return false;
            const uint32_t nodes = load<uint32_t>(rdram, array);
            const int16_t size = load<int16_t>(rdram, array + 8u);
            for (int16_t i = 0; i < size; ++i)
            {
                const uint32_t value = load<uint32_t>(rdram, nodes + 8u * static_cast<uint32_t>(i));
                const uint32_t type = load<uint32_t>(rdram, nodes + 8u * static_cast<uint32_t>(i) + 4u);
                if (type == script::kSymbol && value != 0u &&
                    std::strcmp(reinterpret_cast<const char *>(getMemPtr(rdram, value)), "play_sfx") == 0)
                    return true;
                if ((type == script::kArray || type == kCommand || type == kProperty) && playsSound(rdram, value, depth + 1))
                    return true;
            }
            return false;
        }

        // How many beats the song clock trails its music by: audio - video
        // ms at the song's beats a second, 0 before it moves. TaskMgr's
        // clocks are at [+0x28] + units * 0x14, now at +0xC and the last
        // poll's at +0x10.
        float lateBeats(uint8_t *rdram)
        {
            const uint32_t clocks = load<uint32_t>(rdram, s_addresses->theTaskMgr + 0x28u);
            const uint32_t seconds = clocks, beats = clocks + 0x14u * kTaskBeats;
            const float dBeat = load<float>(rdram, beats + 0xcu) - load<float>(rdram, beats + 0x10u);
            const float dSec = load<float>(rdram, seconds + 0xcu) - load<float>(rdram, seconds + 0x10u);
            if (dBeat <= 0.0f || dSec <= 0.0f)
                return 0.0f;
            return (songMs(audioMs()) / 1000.0f - s_leadS) * dBeat / dSec;
        }

        // TaskMgr::AddTask(task, units, delay), retail 0x2c6b18: the delay
        // counts on the clock at [+0x28] + units * 0x14.
        struct AddTaskTag;
        void onAddTask(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t task = GPR_U32(ctx, 5);
            if (GPR_U32(ctx, 6) != kTaskBeats || load<uint32_t>(rdram, task) != s_addresses->scriptTaskVtable ||
                !playsSound(rdram, load<uint32_t>(rdram, task + kScript)))
                return;
            ctx->f[12] = std::max(0.0f, ctx->f[12] - lateBeats(rdram));
        }

        // {latency get video|audio}, {latency set video|audio <ms>}: the value
        // after, in ms.
        //
        // {latency sound}: the measured sound delay, in ms, which audio is past.
        // {latency lead}: how far TaskMgr's clock is ahead of the song's, in ms.
        //
        // {latency preview_at video|audio <impact> <period>}: for the lag
        // screen's preview, seconds into each beat of <period> to start the hit
        // animation (video) or play the click (audio), each early by its own
        // lateness, the measured delay's with it as in a song, so both reach
        // the player on the beat, <impact> in.
        script::Node latencyCommand(const script::Call &call)
        {
            const std::string op = call.symbol(1);
            if (op == "sound")
                return script::floatNode(soundDelayMs());
            if (op == "lead")
                return script::floatNode(s_leadS * 1000.0f);
            const std::string half = call.symbol(2);
            if ((op != "get" && op != "set" && op != "preview_at") || (half != "video" && half != "audio"))
            {
                std::cerr << "[latency] usage: {latency get|set video|audio [ms]}, "
                             "{latency preview_at video|audio <impact> <period>}"
                          << std::endl;
                return {};
            }
            const settings::Key key = half == "video" ? settings::kVideoLagMs : settings::kAudioLagMs;
            if (op == "preview_at")
            {
                // The animation takes <impact> to land, so it starts that much
                // before the beat; the click plays on it.
                const float lateS =
                    (static_cast<float>(settings::get(key)) + (half == "audio" ? soundDelayMs() : screen_delay::ms())) / 1000.0f;
                const float period = call.number(4);
                const float at = (half == "video" ? 0.0f : call.number(3)) - lateS;
                return script::floatNode(period > 0.0f ? at - period * std::floor(at / period) : 0.0f);
            }
            if (op == "set")
            {
                const script::Node ms = call.arg(3);
                if (ms.type != script::kInt)
                {
                    std::cerr << "[latency] set takes an int" << std::endl;
                    return {};
                }
                settings::set(key, static_cast<int32_t>(ms.value));
            }
            return {static_cast<uint32_t>(settings::get(key)), script::kInt};
        }
    }

    float clockShiftMs() { return s_shiftMs; }

    uint64_t takePictureClockNs() { return std::exchange(s_clockNs, 0u); }

    void installLatency(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        script::addCommand("latency", latencyCommand);
        script::patchUi(kLagPanelDta);
        EntryHook<SetSyncOffsetTag>::install(runtime, addresses.optionsSetSyncOffset, onSetSyncOffset);
        EntryHook<BeatMatchTag>::install(runtime, addresses.beatMatchCtor, onBeatMatch);
        s_getSongMs = runtime.lookupFunction(addresses.playerMatcherGetSongMs);
        runtime.replaceFunction(addresses.playerMatcherGetSongMs, &getSongMs);
        EntryHook<AddTaskTag>::install(runtime, addresses.taskMgrAddTask, onAddTask);
        runtime.replaceFunction(addresses.taskMgrSeconds, &taskSeconds);
        runtime.replaceFunction(addresses.taskMgrBeat, &taskBeat);
        EntryHook<SetSecondsBeatTag>::install(runtime, addresses.taskMgrSetSecondsBeat, onSetSecondsBeat);
        EntryHook<TaskStartTag>::install(runtime, addresses.taskStart, onTaskStart);
        EntryHook<TrackHitTag>::install(runtime, addresses.trackHit, onTrackEffect);
        EntryHook<TrackMissTag>::install(runtime, addresses.trackMiss, onTrackEffect);
        EntryHook<TrackReleaseTag>::install(runtime, addresses.trackReleaseGem, onTrackEffect);
        EntryHook<VenueEventsTag>::install(runtime, addresses.midiParserMgrPoll, onVenueEvents);
        replaceKeeping(runtime, addresses.beatMatchUpdateSongPos, updateSongPos, s_updateSongPos);
    }
}
