#include "content/preview_song.h"

#include "content/songs.h"
#include "custom/gh2_chart.h"
#include "disc/ark.h"
#include "gameplay/extended/guitar/gem_kinds.h"
#include "guest/star_power.h"
#include "highway/gem_looks.h"
#include "hook.h"
#include "script.h"
#include "synth/adpcm.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gh2::preview_song
{
    namespace
    {
        using namespace custom;

        // 150 a minute, as the menu's own beat was.
        constexpr uint32_t kUsPerBeat = 400000u;
        constexpr uint32_t kBeat = kGh2Resolution, kEighth = kBeat / 2u;
        // Each section a pattern of three bars played this many times over,
        // so it goes round seldom. The first starts two bars in, as practice
        // counts in a start before then (practice_sounds.cpp), each on its
        // bar, played from it (enterOnBar), its notes a nudge after, as the
        // track shows those after the time it is jumped to.
        constexpr uint32_t kPatternBeats = 12u, kRepeats = 16u, kLeadBeats = 8u, kNudge = kBeat / 32u;
        constexpr uint32_t kSpan = kPatternBeats * kRepeats * kBeat;

        const std::string kBase = std::string("songs/") + kId + "/" + kId;

        struct Writer
        {
            Difficulty part;
            uint32_t at = 0u;

            // A gem on that lane (kOpen an open) of that kind, held `hold`
            // ticks, the next `step` on.
            void note(int lane, Kind kind, uint32_t step = kEighth, uint32_t hold = 0u)
            {
                Gem gem;
                gem.tick = at;
                gem.lanes = static_cast<uint8_t>(1u << lane);
                gem.length[static_cast<size_t>(lane)] = hold;
                gem.kind = kind;
                gem.forced = true;
                part.gems.push_back(gem);
                at += step;
            }
            // Star power from `from` to here.
            void star(uint32_t from) { part.starPower.push_back({from, at - from}); }
        };

        using Pattern = std::function<void(Writer &)>;

        // Every kind of note there is, eighths, each sweep from an open: up
        // the frets strummed, down them hammered on, up tapped, and down a
        // star power phrase.
        void zigzags(Writer &w)
        {
            constexpr int kUp[] = {kOpen, 0, 1, 2, 3, 4}, kDown[] = {kOpen, 4, 3, 2, 1, 0};
            for (const int lane : kUp)
                w.note(lane, Kind::Strum);
            for (const int lane : kDown)
                w.note(lane, Kind::Hopo);
            for (const int lane : kUp)
                w.note(lane, Kind::Tap);
            const uint32_t from = w.at;
            for (const int lane : kDown)
                w.note(lane, Kind::Strum);
            w.star(from);
        }

        Chart made()
        {
            const std::vector<std::pair<const char *, Pattern>> patterns = {{"Mix", zigzags}};
            constexpr uint32_t kPattern = kPatternBeats * kBeat, kLead = kLeadBeats * kBeat;
            Writer w;
            std::vector<std::pair<uint32_t, std::string>> sections;
            for (size_t i = 0; i < patterns.size(); ++i)
            {
                const uint32_t start = static_cast<uint32_t>(i) * kSpan + kLead;
                sections.emplace_back(start, patterns[i].first);
                for (uint32_t r = 0; r < kRepeats; ++r)
                {
                    w.at = start + kNudge + r * kPattern;
                    patterns[i].second(w);
                }
            }
            sections.emplace_back(static_cast<uint32_t>(patterns.size()) * kSpan + kLead, "End");

            Chart chart;
            chart.resolution = kGh2Resolution;
            chart.tempos.push_back({0u, kUsPerBeat});
            chart.signatures.push_back({0u, {4u, 2u}});
            chart.sections = sections;
            std::array<Difficulty, 4> &guitar = chart.parts[Part::Guitar];
            for (Difficulty &d : guitar)
                d = w.part;
            return chart;
        }

        double lengthSeconds()
        {
            const Chart chart = made();
            return chart.seconds(chart.sections.back().first) + 2.0;
        }

        std::optional<ark::Made> chartFile(const std::string &path)
        {
            auto gh2 = toGh2(made(), lengthSeconds(), Part::Guitar);
            if (!gh2)
                return std::nullopt;
            guitar::setGems(path, gh2->gems, gh2->hopoThreshold);
            return ark::held(std::move(gh2->mid));
        }

        // Silence, as vgs.cpp lays a .vgs out, written as read: every block
        // of it is the same (no filter, no samples, byte 1 its channel; the
        // last 0x80 on that), so a section jumped to has nothing to encode,
        // which vgs::made would on the game thread at each new one.
        std::optional<ark::Made> audioFile(const std::string &)
        {
            constexpr uint32_t kChannels = 4u, kRate = 44100u, kHeader = 0x80u;
            constexpr uint32_t kRound = kChannels * synth::kAdpcmBlockBytes;
            const uint32_t rounds = static_cast<uint32_t>((lengthSeconds() + 5.0) * kRate / synth::kAdpcmBlockSamples) + 1u;
            const uint32_t size = kHeader + rounds * kRound;
            return ark::Made{size, [rounds, size](uint64_t offset, uint8_t *dst, size_t n)
                             {
                                 n = static_cast<size_t>(std::min<uint64_t>(n, offset < size ? size - offset : 0u));
                                 for (size_t i = 0; i < n; ++i)
                                 {
                                     const uint64_t at = offset + i;
                                     if (at < kHeader)
                                     {
                                         // "VgS!", version 2, each channel's rate and blocks.
                                         const uint32_t field = static_cast<uint32_t>(at / 4u), byte = static_cast<uint32_t>(at % 4u);
                                         uint32_t word = 0u;
                                         if (field == 0u)
                                             word = 0x21536756u;
                                         else if (field == 1u)
                                             word = 2u;
                                         else if (field < 2u + 2u * kChannels)
                                             word = field % 2u ? rounds : kRate;
                                         dst[i] = static_cast<uint8_t>(word >> (8u * byte));
                                         continue;
                                     }
                                     const uint64_t body = at - kHeader;
                                     const uint32_t round = static_cast<uint32_t>(body / kRound);
                                     const uint32_t in = static_cast<uint32_t>(body % kRound);
                                     const uint8_t channel = static_cast<uint8_t>(in / synth::kAdpcmBlockBytes);
                                     dst[i] = in % synth::kAdpcmBlockBytes != 1u ? 0u
                                              : round + 1u == rounds          ? static_cast<uint8_t>(0x80u | channel)
                                                                              : channel;
                                 }
                                 return n;
                             }};
        }

        std::optional<ark::Made> fileOf(const std::string &path)
        {
            if (path == kBase + ".mid")
                return chartFile(path);
            if (path == kBase + ".vgs")
                return audioFile(path);
            return std::nullopt;
        }

        bool s_playing = false;

        void starPower(const script::Call &call);
        void taps(const script::Call &call);
        void tapRun(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t from, bool run);
        void paused(const script::Call &call);
        // Whether the menu has its notes a tap run (taps), from and to which
        // ticks they have been since the section was entered, and the frets
        // of the gems it took as charted, by GameGem.
        bool s_tapping = false;
        std::vector<std::pair<uint32_t, uint32_t>> s_tapRanges;
        std::map<uint32_t, uint8_t> s_charted;

        script::Node onCommand(const script::Call &call)
        {
            const std::string what = call.symbol(1);
            if (what == "star_power")
                starPower(call);
            else if (what == "taps")
                taps(call);
            else if (what == "paused")
                paused(call);
            else
            {
                // Its gems as charted again before the song goes.
                if (!s_charted.empty() && what != "on")
                    tapRun(call.rdram, call.ctx, call.runtime, 0u, false);
                s_playing = what == "on";
                s_tapping = false;
                s_tapRanges.clear();
                s_charted.clear();
                guitar::previewTaps({});
            }
            return {};
        }

        // The player's input dropped while the preview plays.
        bool dropped(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (!s_playing)
                return false;
            leave(ctx);
            return true;
        }
        struct SwingTag;
        struct NonStrumSwingTag;
        struct FretDownTag;
        struct FretUpTag;

        const Addresses *s_addresses = nullptr;

        // GamePanel::Enter plays from the bar before its start's
        // (MeasureBeatTickToTick of that bar less one): from its own here,
        // so a section comes in with its notes on the track at once.
        // TaskMgr's UI seconds, which run on whatever the song does.
        float uiSeconds(uint8_t *rdram)
        {
            return load<float>(rdram, load<uint32_t>(rdram, s_addresses->theTaskMgr + 0x28u) + 0x34u);
        }

        // Where the section was entered, in the song's ms, and when; and
        // when the menu paused it, if it has ({ghc_preview_song paused}).
        float s_enteredMs = 0.0f, s_enteredUi = 0.0f;
        std::optional<float> s_pausedUi;
        // Whether the menu has its star power on (starPower).
        bool s_starOn = false;

        // Player 1's gems from tick `from` on (SongDB::GetGems: GameGems
        // 0x10 bytes each, in order, the tick at +4, the frets at +0xc): a
        // tap run across the frets and back without end, opens and all, or
        // as charted again.
        void tapRun(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t from, bool run)
        {
            constexpr uint8_t kRun[] = {0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x08u, 0x04u, 0x02u}; // GRYBOBYR
            const uint32_t gems = static_cast<uint32_t>(runtime->callGuestFunction(
                rdram, ctx, s_addresses->songDbGetGems, {load<uint32_t>(rdram, s_addresses->theSongDb), 0u}));
            size_t n = 0;
            for (uint32_t g = load<uint32_t>(rdram, gems), last = load<uint32_t>(rdram, gems + 4u); g < last; g += 0x10u)
            {
                if (load<int32_t>(rdram, g + 4u) < static_cast<int32_t>(from))
                    continue;
                if (run)
                {
                    s_charted.try_emplace(g, load<uint8_t>(rdram, g + 0xcu));
                    store<uint8_t>(rdram, g + 0xcu, kRun[n++ % std::size(kRun)]);
                }
                else if (const auto charted = s_charted.find(g); charted != s_charted.end())
                {
                    store<uint8_t>(rdram, g + 0xcu, charted->second);
                    s_charted.erase(charted);
                }
            }
        }

        // A gem added to the track the tap run took: its Gem's frets, which
        // GemManager::SetupGems copied before, the run's, and a HOPO, as its
        // reps are made.
        void gemAdded(uint8_t *rdram, R5900Context *, PS2Runtime *, const GemAdded &added)
        {
            if (!s_playing || added.game == 0u || !s_charted.count(added.game))
                return;
            const uint32_t flags = load<uint32_t>(rdram, added.gem + gem::kFrets);
            store<uint32_t>(rdram, added.gem + gem::kFrets,
                            (flags & ~0xffu) | gem::kHopo | load<uint8_t>(rdram, added.game + 0xcu));
        }

        struct BarAheadTag;
        void enterOnBar(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!s_playing || GPR_U32(ctx, 31) != s_addresses->enterAsksBarAhead)
                return;
            const uint32_t bar = GPR_U32(ctx, 5) + 1u;
            SET_GPR_U32(ctx, 5, bar);
            s_enteredMs = static_cast<float>(bar * 4u * (kUsPerBeat / 1000u));
            s_enteredUi = uiSeconds(rdram);
            s_pausedUi.reset();
            s_starOn = false;
            // Played again from its start: as charted, or a tap run from it.
            const EntryArgs args(ctx);
            tapRun(rdram, ctx, runtime, 0u, false);
            s_tapRanges.clear();
            if (s_tapping)
            {
                tapRun(rdram, ctx, runtime, 0u, true);
                s_tapRanges.push_back({0u, UINT32_MAX});
            }
            args.restore(ctx);
            guitar::previewTaps(s_tapRanges);
        }

        // The song's ms now, as the track has it (songMs).
        float nowMs(uint8_t *rdram) { return s_enteredMs + (s_pausedUi.value_or(uiSeconds(rdram)) - s_enteredUi) * 1000.0f; }

        // PlayerMatcher::GetSongMs, the audio's time, which the matchers
        // (autoplay's hits with them) and the track go by: from a stream
        // started afresh at each jump, still while it reads its first
        // buffers. The preview's audio being silence, its time is run on
        // the UI's clock from where the section was entered.
        struct SongMsTag;
        bool songMs(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            if (!s_playing)
                return false;
            ctx->f[0] = nowMs(rdram);
            leave(ctx);
            return true;
        }

        // {ghc_preview_song taps <on> <ms>}: from past the note `ms` ahead of
        // now (the track's far end, so those it shows keep their look), a
        // tap run, or as charted again.
        void taps(const script::Call &call)
        {
            const bool on = call.number(2) != 0.0f;
            if (on == s_tapping)
                return;
            s_tapping = on;
            // Three notes on past the far end: the tap rope reads two on
            // past each gem it adds (tap_line.cpp's kAhead), and keeps a tap
            // it has read as one.
            const float ms = std::max(0.0f, nowMs(call.rdram) + call.number(3));
            const uint32_t tick = static_cast<uint32_t>(ms * kBeat / (kUsPerBeat / 1000u)) + 3u * kEighth;
            tapRun(call.rdram, call.ctx, call.runtime, tick, on);
            if (on)
                s_tapRanges.push_back({tick, UINT32_MAX});
            else if (!s_tapRanges.empty())
                s_tapRanges.back().second = tick;
            guitar::previewTaps(s_tapRanges);
        }

        // StreamEE::IsReady, which PlayerMatcher::Start (BeatMatch::Start's,
        // as a song starts) waits on, asleep 20 ms at a time: a quarter of
        // a second at each jump, all frozen, while the stream reads its
        // first buffers. Ready to the preview's, which plays once it is
        // (StreamEE::Play) and is silence anyway.
        struct StreamReadyTag;
        bool streamReady(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t from = GPR_U32(ctx, 31);
            if (!s_playing || (from != s_addresses->matcherStartAsksReady && from != s_addresses->matcherStartAsksReadyAgain))
                return false;
            SET_GPR_U32(ctx, 2, 1u);
            leave(ctx);
            return true;
        }

        // GamePanel::LoadBanks: the song's sounds and the game's, in the place
        // of the menus', which go: the preview plays none, and the menus are
        // still up under it and after.
        struct LoadBanksTag;
        bool loadBanks(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (!s_playing)
                return false;
            leave(ctx);
            return true;
        }

        // {ghc_preview_song star_power player0 <how>}: that Player's star
        // power off (0) or on (1), its meter full (Player::SetUsingStarPower,
        // as a tilt has it, which never asks the meter); 2 puts it on again
        // if on, its notes given their look again (SP NOTES, which they take
        // as it goes on). A Player by its Hmx::Object, a virtual base 0x120
        // in (dev/scenario.cpp's tilt); its StarPower at +0xa4.
        void starPower(const script::Call &call)
        {
            uint8_t *rdram = call.rdram;
            const uint32_t object = call.object(2);
            const uint32_t player = object - 0x120u;
            if (object < 0x120u || load<uint32_t>(rdram, player) != object)
                return;
            const guest::StarPower star{rdram, load<uint32_t>(rdram, player + 0xa4u)};
            const int how = static_cast<int>(call.number(3));
            const auto use = [&](bool on)
            { call.runtime->callGuestFunction(rdram, call.ctx, s_addresses->playerSetUsingStarPower, {player, on ? 1u : 0u}); };
            if (how == 0 && star.active())
            {
                s_starOn = false;
                use(false);
            }
            else if (how == 2 && star.active())
            {
                use(false);
                use(true);
            }
            // Once the section's track is up: on as it's entered, the track
            // made after misses it.
            else if (how != 0 && !star.active() && uiSeconds(rdram) - s_enteredUi >= 0.5f)
            {
                const float f12 = call.ctx->f[12];
                call.ctx->f[12] = 1.0f;
                call.runtime->callGuestFunction(rdram, call.ctx, s_addresses->starPowerSetValue, {star.address});
                call.ctx->f[12] = f12;
                s_starOn = true;
                use(true);
            }
        }

        // StarPower::SetValue: its meter held full while the menu has star
        // power on, so it never runs out.
        struct SetValueTag;
        bool setValue(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (!s_playing || !s_starOn)
                return false;
            leave(ctx);
            return true;
        }
    }

    namespace
    {
        // {ghc_preview_song paused TRUE}: its clock held from now till
        // {ghc_preview_song paused FALSE}, the section entered that much later.
        void paused(const script::Call &call)
        {
            const float now = uiSeconds(call.rdram);
            if (call.number(2) != 0.0f)
                s_pausedUi = s_pausedUi.value_or(now);
            else if (s_pausedUi)
            {
                s_enteredUi += now - *s_pausedUi;
                s_pausedUi.reset();
            }
        }
    }

    bool playing() { return s_playing; }

    void installInput(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        EntryHook<BarAheadTag>::install(runtime, addresses.measureBeatTickToTick, enterOnBar);
        onGemAdded(gemAdded);
        Override<SongMsTag>::install(runtime, addresses.playerMatcherGetSongMs, songMs);
        Override<SetValueTag>::install(runtime, addresses.starPowerSetValue, setValue);
        Override<LoadBanksTag>::install(runtime, addresses.gamePanelLoadBanks, loadBanks);
        Override<StreamReadyTag>::install(runtime, addresses.streamEeIsReady, streamReady);
        Override<SwingTag>::install(runtime, addresses.beatMatcherSwing, dropped);
        Override<NonStrumSwingTag>::install(runtime, addresses.beatMatcherNonStrumSwing, dropped);
        Override<FretDownTag>::install(runtime, addresses.beatMatcherFretButtonDown, dropped);
        Override<FretUpTag>::install(runtime, addresses.beatMatcherFretButtonUp, dropped);
    }

    void install()
    {
        ark::addMaker(kBase, fileOf);
        script::addCommand("ghc_preview_song", onCommand);
        songs::add("(" + std::string(kId) +
                   " (name \"\") (artist \"\")"
                   " (song (name " + kBase + ") (tracks ((guitar (2 3)))) (pans (-1 1 -1 1)) (vols (0 0 0 0))"
                   " (cores (-1 -1 1 1)) (midi_file " + kBase + ".mid))"
                   " (bank sfx/song_default) (anim_tempo kTempoMedium) (preview 0 15000)"
                   " (quickplay (character_outfit funk1) (guitar flying_v) (venue small1)))");
    }
}
