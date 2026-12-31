#include "dev/bot_frame.h"

#include "guest/beatmatch.h"
#include "guest/data_array.h"
#include "guest/song_db.h"
#include "guest/star_power.h"
#include "hook.h"
#include "host/pad.h"
#include "script.h"

#include "ps2_runtime_macros.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace gh2::bot_frame
{
    namespace
    {
        using guest::BeatMatcher;
        using guest::GameGemList;
        using guest::GuitarTrackWatcherImpl;

        enum class Kind
        {
            kStrum,   // every fret let go, `slots` pressed, a strum
            kPress,   // `slots` pressed
            kRelease, // every fret let go
            kLift,    // `slots` let go
            kHammer,  // `slots` hammered on, or pulled off to from the frets above
            kPadTap,  // `slots` pressed on a DualShock, each a swing
            kPadLift, // `slots` let go on a DualShock
            kMark,    // $var set to player 0's score or streak
            kTilt,    // the guitar tilted up and back: star power deploys if ready
            kStrumOnly, // a strum on the frets held, none pressed or let go
        };

        struct Action
        {
            float at;
            Kind kind;
            uint32_t slots = 0u;
            std::string var;
            std::string what = "score"; // a mark's: score, streak, or a count of hit, miss or pass
        };

        const Addresses *s_addresses = nullptr;
        uint32_t s_matcher = 0u;   // player 0's BeatMatcher, while it has a guitar track
        uint32_t s_held = 0u;      // frets held, a bit each, as GuitarController's ctrlHeld
        float s_last = 0.0f;       // the time at the last poll
        float s_frame = 0.0f;      // and how far it moved
        float s_worst = 0.0f;      // the furthest a strum or fret press has gone in from its time, this song
        std::vector<Action> s_queue; // by time, those at one time in the order given
        uint32_t s_player = 0u;      // the Player the last hit, miss or pass went to
        int s_hits = 0, s_misses = 0, s_passes = 0; // Player::Hit, Miss and Pass calls this song
        bool s_starOn = false;       // its star power, as last logged
        using Judged = std::map<int, std::pair<int, float>>;
        std::map<uint32_t, Judged> s_judged; // the gems each Player has hit or passed: which, and when
        int s_twice = 0;                     // gems hit and passed both, or either twice, any player's this launch

        GuitarTrackWatcherImpl watcher(uint8_t *rdram)
        {
            return GuitarTrackWatcherImpl(rdram, s_matcher ? BeatMatcher(rdram, s_matcher).swingWatcher() : 0u);
        }

        // GuitarController::GetCurrentSlot (0x236ba0): the highest fret held, or -1.
        int highest(uint32_t held)
        {
            return held ? 31 - std::countl_zero(held) : -1;
        }

        void queue(Action action)
        {
            const auto at = std::upper_bound(s_queue.begin(), s_queue.end(), action.at,
                                             [](float t, const Action &a) { return t < a.at; });
            s_queue.insert(at, std::move(action));
        }

        struct Pad
        {
            uint8_t *rdram;
            R5900Context *ctx;
            PS2Runtime *runtime;

            void call(uint32_t function, int32_t slot, uint32_t flag = 0u) const
            {
                runtime->callGuestFunction(rdram, ctx, function, {s_matcher, static_cast<uint32_t>(slot), flag});
            }

            void down(int slot) const
            {
                call(s_addresses->beatMatcherFretButtonDown, slot);
                if ((s_held >> slot) == 0u)
                    call(s_addresses->beatMatcherNonStrumSwing, slot, 1u);
                s_held |= 1u << slot;
            }

            void up(int slot) const
            {
                call(s_addresses->beatMatcherFretButtonUp, slot);
                s_held &= ~(1u << slot);
                if (s_held != 0u && highest(s_held) < slot)
                    call(s_addresses->beatMatcherNonStrumSwing, highest(s_held), 0u);
            }

            // Lowest first, so a press or a letting go is never a pull-off
            // or a hammer-on but on the highest fret.
            void press(uint32_t slots) const
            {
                for (int slot = 0; slot < 5; ++slot)
                    if ((slots >> slot) & 1u && !((s_held >> slot) & 1u))
                        down(slot);
            }

            void release(uint32_t slots = 0x1fu) const
            {
                for (int slot = 0; slot < 5; ++slot)
                    if ((slots & s_held) >> slot & 1u)
                        up(slot);
            }

            // A press above every fret held is a hammer-on; else the fret
            // goes down first and those above it come up, the last of them
            // a pull-off.
            void hammer(uint32_t slots) const
            {
                const int slot = highest(slots);
                const bool on = highest(s_held) < slot;
                press(slots);
                if (!on)
                    for (int above = 4; above > slot; --above)
                        if ((s_held >> above) & 1u)
                            up(above);
            }

            void strum() const { call(s_addresses->beatMatcherSwing, highest(s_held), 1u); }

            // JoypadController::OnMsg (retail 0x237030, 0x237120): a press
            // a Swing on its fret, no strum; a letting go a FretButtonUp.
            void tap(uint32_t slots) const
            {
                for (int slot = 0; slot < 5; ++slot)
                    if ((slots >> slot) & 1u && !((s_held >> slot) & 1u))
                    {
                        call(s_addresses->beatMatcherSwing, slot, 0u);
                        s_held |= 1u << slot;
                    }
            }

            void lift(uint32_t slots) const
            {
                for (int slot = 0; slot < 5; ++slot)
                    if ((slots >> slot) & 1u && (s_held >> slot) & 1u)
                    {
                        call(s_addresses->beatMatcherFretButtonUp, slot);
                        s_held &= ~(1u << slot);
                    }
            }
        };

        // GHC_PAD_PLAY: strums and releases go in as pad buttons on P1's port,
        // read by GH2's controller as a player's would be.
        const bool s_padPlay = std::getenv("GHC_PAD_PLAY") != nullptr;
        uint16_t s_padFrets = 0u;
        bool s_padStrum = false;

        uint16_t padFrets(uint32_t slots)
        {
            uint16_t bits = 0u;
            for (int slot = 0; slot < 5; ++slot)
                if ((slots >> slot) & 1u)
                    bits |= padButton("fret" + std::to_string(slot + 1));
            return bits;
        }

        void fire(const Pad &pad, const Action &action, float now)
        {
            const char *what = "";
            if (s_padPlay && (action.kind == Kind::kStrum || action.kind == Kind::kRelease))
            {
                s_padFrets = padFrets(action.slots); // none for a release
                s_padStrum = action.kind == Kind::kStrum;
                setScriptedPad(static_cast<uint16_t>(s_padFrets | (s_padStrum ? padButton("down") : 0u)));
                return;
            }
            switch (action.kind)
            {
            case Kind::kStrum:
                what = "strum";
                pad.release();
                pad.press(action.slots);
                pad.strum();
                break;
            case Kind::kPress:
                what = "press";
                pad.press(action.slots);
                break;
            case Kind::kRelease:
                what = "release";
                pad.release();
                break;
            case Kind::kLift:
                what = "lift";
                pad.release(action.slots);
                break;
            case Kind::kHammer:
                what = "hammer";
                pad.hammer(action.slots);
                break;
            case Kind::kPadTap:
                what = "pad tap";
                pad.tap(action.slots);
                break;
            case Kind::kPadLift:
                what = "pad lift";
                pad.lift(action.slots);
                break;
            case Kind::kMark:
                what = "mark";
                if (action.what == "hit" || action.what == "miss" || action.what == "pass")
                    script::run(pad.rdram, pad.ctx, pad.runtime,
                                "{set $" + action.var + " " +
                                    std::to_string(action.what == "hit" ? s_hits : action.what == "miss" ? s_misses : s_passes) +
                                    "}");
                else
                    script::run(pad.rdram, pad.ctx, pad.runtime,
                                "{set $" + action.var + " {player0 " +
                                    (action.what == "streak" ? "current_streak" : "score") + "}}");
                break;
            case Kind::kStrumOnly:
                what = "strum";
                pad.strum();
                break;
            case Kind::kTilt:
                what = "tilt";
                if (s_player)
                {
                    pad.runtime->callGuestFunction(pad.rdram, pad.ctx, s_addresses->playerSetMercurySwitch, {s_player, 1u});
                    pad.runtime->callGuestFunction(pad.rdram, pad.ctx, s_addresses->playerSetMercurySwitch, {s_player, 0u});
                }
                break;
            }
            if (action.kind != Kind::kRelease && action.kind != Kind::kPadLift && action.kind != Kind::kMark &&
                action.kind != Kind::kTilt)
                s_worst = std::max(s_worst, std::abs(now - action.at));
            std::cerr << "[play] " << what << " at " << now << " ms, " << now - action.at << " from " << action.at
                      << std::endl;
        }

        struct PollTag;
        void onPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const BeatMatcher matcher(rdram, GPR_U32(ctx, 4));
            // Back in time: a restart, a practice loop, another song.
            static float s_polled = 0.0f;
            if (matcher.now() < s_polled - 100.0f)
                s_judged.clear();
            s_polled = matcher.now();
            const GuitarTrackWatcherImpl track(rdram, matcher.swingWatcher());
            if (!track.address || track.vtable() != s_addresses->guitarWatcherVtable || track.player() != 0)
                return;
            const float now = matcher.now() + track.sync();
            if (matcher.address != s_matcher)
            {
                s_matcher = matcher.address;
                s_held = 0u;
                s_frame = 0.0f;
                s_worst = 0.0f;
                s_hits = s_misses = s_passes = 0;
                s_player = 0u;
                s_starOn = false;
            }
            else if (now >= s_last)
                s_frame = std::min(now - s_last, 100.0f);
            s_last = now;
            if (s_player)
            {
                // star power going on or off, to the log
                const bool on =
                    guest::StarPower(rdram, load<uint32_t>(rdram, s_player + 0xa4u)).active();
                if (on != s_starOn)
                    std::cerr << "[play] star " << (on ? "on" : "off") << " at " << matcher.now() << " ms" << std::endl;
                s_starOn = on;
            }
            if (s_padStrum)
            {
                s_padStrum = false;
                setScriptedPad(s_padFrets);
            }
            if (s_queue.empty() || s_queue.front().at > now + s_frame / 2.0f)
                return;
            const EntryArgs args(ctx);
            const Pad pad{rdram, ctx, runtime};
            while (!s_queue.empty() && s_queue.front().at <= now + s_frame / 2.0f)
            {
                const Action action = s_queue.front();
                s_queue.erase(s_queue.begin());
                fire(pad, action, now);
            }
            args.restore(ctx);
        }

        // Player::Hit(float ms, int gem, ...), Miss and Pass(float ms, int
        // gem), and StarPower::MissOrPass(int gem): each to the log with the
        // song time, so a scenario's log shows what the rules made of its
        // actions. The gem StarPower is given is the one a phrase is lost on.
        template <int Kind>
        void onPlayerEvent(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            static constexpr const char *kNames[] = {"hit", "miss", "pass", "star missorpass"};
            if (Kind == 0 || Kind == 2)
            {
                Judged &judged = s_judged[GPR_U32(ctx, 4)];
                const int gem = static_cast<int32_t>(GPR_U32(ctx, 5));
                const std::pair<int, float> now{Kind, ctx->f[12]};
                if (const auto [was, first] = judged.emplace(gem, now); !first)
                {
                    ++s_twice;
                    std::cerr << "[play] gem " << gem << " judged twice: " << kNames[was->second.first] << " at "
                              << was->second.second << " ms, " << kNames[Kind] << " at " << now.second << " ms" << std::endl;
                }
            }
            if (!s_matcher)
                return;
            if (Kind < 3)
                s_player = GPR_U32(ctx, 4);
            (Kind == 0 ? s_hits : Kind == 1 ? s_misses : Kind == 2 ? s_passes : s_hits) += Kind < 3 ? 1 : 0;
            std::cerr << "[play] " << kNames[Kind] << " gem " << static_cast<int32_t>(GPR_U32(ctx, 5)) << " at "
                      << BeatMatcher(rdram, s_matcher).now() << " ms";
            if (Kind == 1 || Kind == 2)
                std::cerr << ", given " << ctx->f[12] << " ms";
            std::cerr << std::endl;
        }

        struct HitLogTag;
        struct MissLogTag;
        struct PassLogTag;
        struct StarMissLogTag;

        struct DtorTag;
        void onDtor(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 4) != s_matcher)
                return;
            if (!s_queue.empty())
                std::cerr << "[play] " << s_queue.size() << " actions never went in" << std::endl;
            s_queue.clear();
            s_matcher = 0u;
        }

        // The first gem from `from` on that fits `kind`, or -1.
        int find(const GameGemList &gems, const std::string &kind, float from)
        {
            const int count = gems.size();
            const auto clear = [&](int i, int j, float ms) {
                return j < 0 || j >= count || std::abs(gems[j].ms() - gems[i].ms()) >= ms;
            };
            for (int i = 0; i < count; ++i)
            {
                if (gems[i].ms() < from)
                    continue;
                const bool one = std::popcount(gems[i].slots()) == 1;
                if (kind == "lone" && one && !gems[i].hopo() && clear(i, i - 1, 400.0f) && clear(i, i + 1, 400.0f))
                    return i;
                if (kind == "hammer" && one && i > 0 && gems[i].hopo() && std::popcount(gems[i - 1].slots()) == 1 &&
                    clear(i, i - 1, 150.0f) && clear(i, i + 1, 150.0f) && gems[i - 1].ms() >= from)
                    return i;
                if (kind == "repeat" && std::popcount(gems[i].slots()) == 2 && i + 1 < count &&
                    gems[i + 1].slots() == gems[i].slots() && clear(i, i - 1, 300.0f) && clear(i, i + 1, 200.0f) &&
                    clear(i + 1, i + 2, 300.0f))
                    return i;
                if (kind == "run" && clear(i, i - 1, 170.0f) && i + 10 <= count)
                {
                    int k = i + 1;
                    while (k < i + 10 && clear(k, k - 1, 100.0f))
                        ++k;
                    if (k == i + 10)
                        return i;
                }
            }
            return -1;
        }

        script::Node command(const script::Call &call)
        {
            const auto integer = [](int value) { return script::Node{static_cast<uint32_t>(value), script::kInt}; };
            const std::string op = call.symbol(1);
            const GuitarTrackWatcherImpl track = watcher(call.rdram);
            const GameGemList gems = track.address ? track.gems() : GameGemList(call.rdram, 0u);
            const int count = track.address ? gems.size() : 0;
            const auto gemAt = [&](int i) { return i >= 0 && i < count; };
            if (op == "now")
                return script::floatNode(s_last);
            if (op == "gems")
                return integer(count);
            if (op == "hopos")
            {
                int hopos = 0;
                for (int i = 0; i < count; ++i)
                    hopos += gems[i].hopo() ? 1 : 0;
                return integer(hopos);
            }
            if (op == "idle")
                return integer(s_queue.empty() ? 1 : 0);
            if (op == "worst")
                return script::floatNode(s_worst);
            if (op == "dump")
            {
                // and its star phrase flags (SongDB's: 1 first, 2 in, 4 last)
                const guest::SongDbTrack phrases =
                    guest::SongDb(call.rdram, load<uint32_t>(call.rdram, s_addresses->theSongDb)).track(track.track());
                for (int i = 0; i < count; ++i)
                    std::cerr << "[play] gem " << i << " " << gems[i].ms() << " ms, tick " << gems[i].tick()
                              << ", frets " << int(gems[i].slots()) << (gems[i].hopo() ? " hopo" : "")
                              << (gems[i].noSustain() ? " nosustain" : "") << " phrase " << int(phrases.flags(i))
                              << std::endl;
                return integer(count);
            }
            if (op == "find" && track.address)
                return integer(find(gems, call.symbol(2), call.number(3)));
            if (op == "scoring")
            {
                const guest::DataArray config(call.rdram, static_cast<uint32_t>(call.runtime->callGuestFunction(
                                                              call.rdram, call.ctx, s_addresses->systemConfig, {})));
                const guest::DataArray scoring = config.find("scoring");
                const int difficulty = static_cast<int>(call.number(3));
                const guest::DataArray values =
                    call.symbol(2) == "crowd"
                        ? scoring.find("default_config").find("crowd").find(difficulty).find("range")
                        : scoring.find("star_ratings").find("thresholds").find(difficulty);
                const int at = call.symbol(2) == "crowd" ? 1 : 2;
                return script::floatNode(values.size() > at ? values.node(at).number() : -1.0f);
            }
            if (op == "release")
            {
                queue({call.number(2), Kind::kRelease});
                return integer(1);
            }
            if (op == "pad_lift")
            {
                queue({call.number(2), Kind::kPadLift, static_cast<uint32_t>(call.number(3))});
                return integer(1);
            }
            if (op == "mark")
            {
                queue({call.number(2), Kind::kMark, 0u, call.symbol(3), call.symbol(4)});
                return integer(1);
            }
            if (op == "strum_only")
            {
                queue({call.number(2), Kind::kStrumOnly});
                return integer(1);
            }
            if (op == "strum_at" || op == "press_at")
            {
                queue({call.number(2), op == "strum_at" ? Kind::kStrum : Kind::kPress,
                       static_cast<uint32_t>(call.number(3))});
                return integer(1);
            }
            if (op == "tilt")
            {
                queue({call.number(2), Kind::kTilt});
                return integer(1);
            }
            if (op == "count")
            {
                const std::string what = call.symbol(2);
                return integer(what == "hit" ? s_hits : what == "miss" ? s_misses : what == "twice" ? s_twice : s_passes);
            }
            if (op == "star")
            {
                // Player 0's StarPower (Player+0xa4): its energy (*+0x70),
                // state (+0x58: none, missed, in a phrase, captured), on (+0x2c).
                if (!s_player)
                    return integer(-1);
                const guest::StarPower star(call.rdram, load<uint32_t>(call.rdram, s_player + 0xa4u));
                const std::string what = call.symbol(2);
                if (what == "energy")
                    return script::floatNode(load<float>(call.rdram, load<uint32_t>(call.rdram, star.address + 0x70u)));
                return integer(what == "state" ? star.state() : star.active() ? 1 : 0);
            }
            const int i = static_cast<int>(call.number(2));
            if (op == "gem" && gemAt(i))
            {
                const std::string field = call.symbol(3);
                if (field == "ms")
                    return script::floatNode(gems[i].ms());
                if (field == "frets")
                    return integer(std::popcount(gems[i].slots()));
                if (field == "low" || field == "high")
                {
                    const uint32_t slots = gems[i].slots();
                    return integer(static_cast<int>(field == "low" ? slots & (0u - slots)
                                                                   : 1u << (31 - std::countl_zero(slots))));
                }
                if (field == "hopo")
                    return integer(gems[i].hopo() ? 1 : 0);
                if (field == "nosustain")
                    return integer(gems[i].noSustain() ? 1 : 0);
                if (field == "phrase")
                    return integer(guest::SongDb(call.rdram, load<uint32_t>(call.rdram, s_addresses->theSongDb))
                                       .track(track.track())
                                       .flags(i));
                if (field == "played")
                    return integer(track.played(i) ? 1 : 0);
            }
            if ((op == "strum" || op == "press" || op == "lift" || op == "hammer") && gemAt(i))
            {
                const Kind kind = op == "strum"   ? Kind::kStrum
                                  : op == "press" ? Kind::kPress
                                  : op == "lift"  ? Kind::kLift
                                                  : Kind::kHammer;
                queue({gems[i].ms() + call.number(3), kind, gems[i].slots()});
                return integer(1);
            }
            if (op == "pad_tap" && gemAt(i))
            {
                const uint32_t slots = call.size() > 4 ? static_cast<uint32_t>(call.number(4)) : gems[i].slots();
                queue({gems[i].ms() + call.number(3), Kind::kPadTap, slots});
                return integer(1);
            }
            if (op == "play" && gemAt(i))
            {
                const int last = std::min(count, i + static_cast<int>(call.number(3)));
                for (int g = i; g < last; ++g)
                    queue({gems[g].ms(), Kind::kStrum, gems[g].slots()});
                queue({gems[last - 1].ms() + 50.0f, Kind::kRelease});
                return integer(1);
            }
            std::cerr << "[play] usage: bot_frame.h; no " << op << (track.address ? "" : " with no guitar track")
                      << std::endl;
            return {};
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        script::addCommand("ghc_play", command);
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<DtorTag>::install(runtime, addresses.beatMatcherDtor, onDtor);
        EntryHook<HitLogTag>::install(runtime, addresses.playerHit, onPlayerEvent<0>);
        EntryHook<MissLogTag>::install(runtime, addresses.playerMiss, onPlayerEvent<1>);
        EntryHook<PassLogTag>::install(runtime, addresses.playerPass, onPlayerEvent<2>);
        EntryHook<StarMissLogTag>::install(runtime, addresses.starPowerMissOrPass, onPlayerEvent<3>);
    }
}
