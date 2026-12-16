#include "dev/bot_live.h"

#include "gameplay/engine/press_time.h"
#include "gameplay/engine/song_time.h"
#include "guest/beatmatch.h"
#include "hook.h"
#include "host/bindings.h"
#include "host/input.h"
#include "host/screen_delay.h"
#include "script.h"
#include "settings/latency.h"

#include "ps2_runtime_macros.h"

#include <SDL3/SDL.h>
#ifdef __APPLE__
#include "host/audio.h"
#include "synth/synth.h"
#include "synth/timeline.h"

#include <CoreAudio/CoreAudio.h>
#include <CoreAudio/HostTime.h>
#include <time.h>
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace gh2::bot_live
{
    namespace
    {
        using guest::BeatMatcher;
        using guest::GuitarTrackWatcherImpl;
        using namespace input;

        struct Gem
        {
            int index;
            float ms; // on the song clock: the watcher's less its sync
            uint32_t buttons;
        };

        const Addresses *s_addresses = nullptr;
        uint32_t s_matcher = 0u; // player 0's BeatMatcher, while it has a guitar track
        std::string s_armed;     // the device to play on from the next poll, "" for none

        std::thread s_thread;
        std::atomic<bool> s_stop{false};

        // Under s_mutex: every heard position since the bot started, and each
        // gem's strum, by gem, as the SDL time it went in.
        struct Heard
        {
            uint64_t ns;
            float ms;
        };
        std::mutex s_mutex;
        std::vector<Heard> s_heard;
        std::map<int, uint64_t> s_strums;
        // The game thread's: each hit's gem and the song time it was judged at.
        std::vector<std::pair<int, float>> s_hits;
        std::vector<uint64_t> s_missNs; // when each miss was called
        int s_misses = 0;               // the last report's, those not near a stall
        // The last report's: hits measured, and judged - true's mean and p5 to
        // p95 spread. Frame judging's mildest (144 fps) is -2.9 and 5.9 ms,
        // press judging's within 0.7 and 2.9 even on a loaded Mac, where one
        // press in a song can still stray 8 ms (a thread kept waiting).
        int s_measured = 0;
        float s_mean = 0.0f, s_spread = 0.0f, s_worst = 0.0f; // and the furthest out
        // And each frame's highway clock: when it was set, and its song ms
        // less the latency shift, the music's time it stands for.
        std::vector<Heard> s_pictures;

        void pictureClock(uint64_t ns, float seconds)
        {
            if (s_thread.joinable())
                s_pictures.push_back({ns, seconds * 1000.0f - clockShiftMs()});
        }

        bool songAt(uint64_t ns, double &ms, double fromMs = -1000.0, double toMs = 1000.0);

        // How far each frame's highway stood ahead of the music when it was
        // set: the screen delay it was given ({ghc_bot_live lead <ms>}).
        void reportLead()
        {
            std::vector<double> leads;
            double step = 0.0, stepAt = 0.0, last = NAN;
            for (const Heard &p : s_pictures)
            {
                double truth = 0.0;
                if (!songAt(p.ns, truth))
                    continue;
                const double lead = p.ms - truth;
                if (leads.size() % 300u == 0u)
                    std::cerr << "[bot_live] highway lead at " << static_cast<int>(truth) << " ms: " << lead << std::endl;
                if (!std::isnan(last) && std::fabs(lead - last) > step)
                {
                    step = std::fabs(lead - last);
                    stepAt = truth;
                }
                last = lead;
                leads.push_back(lead);
            }
            if (leads.empty())
                return;
            std::sort(leads.begin(), leads.end());
            char line[200];
            std::snprintf(line, sizeof line,
                          "[bot_live] highway lead: frames=%zu p5=%+.2f p50=%+.2f p95=%+.2f, biggest change a frame %.2f "
                          "ms at %.0f",
                          leads.size(), leads[leads.size() * 5u / 100u], leads[leads.size() / 2u],
                          leads[leads.size() * 95u / 100u], step, stepAt);
            std::cerr << line << std::endl;
        }

        void onHeard(uint64_t ns, float ms)
        {
            std::lock_guard lock(s_mutex);
            s_heard.push_back({ns, ms});
        }

        // The heard positions within a second of `ns`, fitted to a line, read
        // at `ns`: the mix's ticks jitter a few ms, the line does not.
        // Or from those between `fromMs` and `toMs` of it.
        bool songAt(uint64_t ns, double &ms, double fromMs, double toMs)
        {
            double n = 0.0, sx = 0.0, sy = 0.0, sxx = 0.0, sxy = 0.0;
            for (const Heard &h : s_heard)
            {
                const double x = (static_cast<double>(h.ns) - static_cast<double>(ns)) / 1.0e6;
                if (x < fromMs || x > toMs)
                    continue;
                n += 1.0;
                sx += x;
                sy += h.ms;
                sxx += x * x;
                sxy += x * h.ms;
            }
            const double d = n * sxx - sx * sx;
            if (n < 8.0 || d <= 0.0)
                return false;
            const double slope = (n * sxy - sx * sy) / d;
            ms = (sy - slope * sx) / n;
            return true;
        }

        void waitUntil(uint64_t ns)
        {
            while (!s_stop)
            {
                const uint64_t now = SDL_GetTicksNS();
                if (now >= ns)
                    return;
                SDL_DelayPrecise(std::min<uint64_t>(ns - now, 50000000ull));
            }
        }

        // When the music reaches `ms`, from the last two heard positions a
        // half second or more apart, so a run at --speed keeps time too.
        uint64_t when(float ms)
        {
            std::lock_guard lock(s_mutex);
            if (s_heard.size() < 2u)
                return 0u;
            const Heard &last = s_heard.back();
            auto from = s_heard.rbegin();
            while (from != s_heard.rend() && last.ns - from->ns < 500000000ull)
                ++from;
            if (from == s_heard.rend())
                return 0u;
            const double msPerNs = (last.ms - from->ms) / static_cast<double>(last.ns - from->ns);
            if (msPerNs <= 0.0)
                return 0u;
            return last.ns + static_cast<uint64_t>(std::max(0.0, (ms - last.ms) / msPerNs));
        }

        void play(std::string device, std::vector<Gem> gems)
        {
            uint32_t frets = 0u;
            for (size_t i = 0; i < gems.size() && !s_stop; ++i)
            {
                uint64_t at = 0u;
                while (!s_stop && (at = when(gems[i].ms)) == 0u)
                    SDL_DelayPrecise(10000000ull);
                // Aimed again until it is close, as the heard line firms up.
                while (!s_stop && at > SDL_GetTicksNS() + 20000000ull)
                {
                    waitUntil(at - 20000000ull);
                    at = when(gems[i].ms);
                }
                waitUntil(at);
                if (s_stop)
                    break;
                frets = gems[i].buttons;
                setScriptedDevice(device, static_cast<uint16_t>(frets | pad::kDown));
                {
                    std::lock_guard lock(s_mutex);
                    s_strums[gems[i].index] = SDL_GetTicksNS();
                }
                // The strum held long enough for a poll at 30 fps, let go
                // before the next gem.
                const float gapMs = i + 1 < gems.size() ? gems[i + 1].ms - gems[i].ms : 1000.0f;
                waitUntil(at + static_cast<uint64_t>(std::min(40.0f, gapMs / 2.0f) * 1.0e6f));
                setScriptedDevice(device, static_cast<uint16_t>(frets));
            }
            setScriptedDevice(device, 0u);
        }

        void stop()
        {
            s_stop = true;
            if (s_thread.joinable())
                s_thread.join();
            s_stop = false;
        }

        bool s_keepStalls = false; // {ghc_bot_live keep_stalls}: a scenario's own (stall)s, measured

        // The music a frame over 100 ms cost, from `from` to `to`: where the
        // second before had it at the end, less where the second after has
        // it. A long one starves the stream, and the music stops with it.
        double musicLostMs(uint64_t from, uint64_t to)
        {
            const double heldMs = static_cast<double>(to - from) / 1.0e6;
            double before = 0.0, after = 0.0;
            if (!songAt(to, before, -heldMs - 1000.0, -heldMs) || !songAt(to, after, 100.0, 1000.0))
                return NAN;
            return before - after;
        }

        // Whether `ns` falls near a frame over 100 ms (a loaded Mac), from a
        // second before it to 1.5 after, the late misses' time: a strum let
        // go within it is never seen, and the music's line bends around it.
        // With keep_stalls, only near one that cost music: then there is no
        // music's time to measure against.
        bool nearStall(uint64_t ns)
        {
            for (size_t i = 1; i < s_pictures.size(); ++i)
            {
                const uint64_t from = s_pictures[i - 1].ns, to = s_pictures[i].ns;
                if (to - from > 100000000ull && ns + 1000000000ull >= from && ns <= to + 1500000000ull &&
                    (!s_keepStalls || !(std::fabs(musicLostMs(from, to)) <= 5.0)))
                    return true;
            }
            return false;
        }

        void report()
        {
            std::lock_guard lock(s_mutex);
            reportLead();
            int stalls = 0, hitsAside = 0;
            for (size_t i = 1; i < s_pictures.size(); ++i)
            {
                const uint64_t from = s_pictures[i - 1].ns, to = s_pictures[i].ns;
                if (to - from <= 100000000ull)
                    continue;
                ++stalls;
                if (!s_keepStalls)
                    continue;
                // Each strum from half a second before to half after: its
                // judged - true, or that it was never hit.
                std::cerr << "[bot_live] stall " << (to - from) / 1000000ull << " ms, music lost "
                          << std::round(musicLostMs(from, to)) << " ms:";
                for (const auto &[gem, ns] : s_strums)
                {
                    if (ns + 500000000ull < from || ns > to + 500000000ull)
                        continue;
                    const auto hit = std::find_if(s_hits.begin(), s_hits.end(), [&](auto &h) { return h.first == gem; });
                    double truth = 0.0;
                    const long at = (static_cast<long>(ns) - static_cast<long>(from)) / 1000000l;
                    if (hit == s_hits.end())
                        std::cerr << " [" << at << " ms: unseen]";
                    else if (songAt(ns, truth))
                        std::cerr << " [" << at << " ms: " << std::lround((hit->second - truth) * 100.0) / 100.0 << "]";
                }
                std::cerr << std::endl;
            }
            int missesAside = 0, unseen = 0;
            s_misses = 0;
            for (const uint64_t ns : s_missNs)
                ++(nearStall(ns) ? missesAside : s_misses);
            // A strum neither hit nor missed, never seen, is a miss too; not
            // one so new its frame may be still to come.
            const uint64_t settled = SDL_GetTicksNS() - 200000000ull;
            for (const auto &[gem, ns] : s_strums)
                unseen += ns < settled && !nearStall(ns) &&
                          std::none_of(s_hits.begin(), s_hits.end(), [&](const auto &h) { return h.first == gem; });
            s_misses += unseen;
            std::vector<double> errors;
            for (const auto &[gem, judged] : s_hits)
            {
                const auto strum = s_strums.find(gem);
                double truth = 0.0;
                if (strum == s_strums.end() || !songAt(strum->second, truth))
                    continue;
                if (nearStall(strum->second))
                {
                    ++hitsAside;
                    continue;
                }
                const double error = judged - truth;
                errors.push_back(error);
                char line[160];
                std::snprintf(line, sizeof line, "[bot_live] gem %d judged %.2f true %.2f error %+.2f ms", gem, judged,
                              truth, error);
                std::cerr << line << std::endl;
            }
            s_measured = static_cast<int>(errors.size());
            if (stalls)
                std::cerr << "[bot_live] set aside near " << stalls << " frames over 100 ms: " << hitsAside << " hits, "
                          << missesAside << " misses" << std::endl;
            if (errors.empty())
            {
                std::cerr << "[bot_live] no hits measured, " << s_misses << " misses" << std::endl;
                return;
            }
            double sum = 0.0;
            for (const double e : errors)
                sum += e;
            const double mean = sum / static_cast<double>(errors.size());
            double var = 0.0;
            for (const double e : errors)
                var += (e - mean) * (e - mean);
            s_mean = static_cast<float>(mean);
            std::sort(errors.begin(), errors.end());
            s_spread = static_cast<float>(errors[errors.size() * 95u / 100u] - errors[errors.size() * 5u / 100u]);
            s_worst = static_cast<float>(std::max(-errors.front(), errors.back()));
            char line[200];
            std::snprintf(line, sizeof line,
                          "[bot_live] judged - true: n=%zu misses=%d (unseen %d) mean=%+.2f sd=%.2f min=%+.2f p5=%+.2f "
                          "p50=%+.2f p95=%+.2f max=%+.2f ms",
                          errors.size(), s_misses, unseen, mean, std::sqrt(var / static_cast<double>(errors.size())),
                          errors.front(), errors[errors.size() * 5u / 100u], errors[errors.size() / 2u],
                          errors[errors.size() * 95u / 100u], errors.back());
            std::cerr << line << std::endl;
        }

#ifdef __APPLE__
        // The sound's way to its device, heard back: clicks on the song's
        // timeline every half second, the game's output on BlackHole, and
        // BlackHole's input read with its own host times. Each click's
        // arrival, against the song clock then, is how late the sound reached
        // the device (the input's time is the output's: BlackHole loops a
        // sample time back to the same one).
        AudioObjectID s_probeDevice = 0;
        AudioDeviceIOProcID s_probeProc = nullptr;
        std::mutex s_probeMutex;
        std::vector<double> s_arrivals;   // the song clock as each click arrived
        std::vector<double> s_clicks;     // song ms
        int64_t s_hostToSdl = 0;          // CLOCK_UPTIME_RAW less SDL's
        double s_probeRate = 48000.0;
        uint64_t s_quietFrames = 0;
        float s_peak = 0.0f;
        uint64_t s_buffers = 0;

        OSStatus probeInput(AudioObjectID, const AudioTimeStamp *, const AudioBufferList *in,
                            const AudioTimeStamp *inTime, AudioBufferList *, const AudioTimeStamp *, void *)
        {
            ++s_buffers;
            if (!in || in->mNumberBuffers == 0u || !(inTime->mFlags & kAudioTimeStampHostTimeValid))
                return noErr;
            const AudioBuffer &b = in->mBuffers[0];
            const auto *samples = static_cast<const float *>(b.mData);
            const uint32_t channels = std::max(1u, b.mNumberChannels);
            const uint32_t frames = b.mDataByteSize / (sizeof(float) * channels);
            const uint64_t startNs = AudioConvertHostTimeToNanos(inTime->mHostTime);
            for (uint32_t i = 0; samples && i < frames; ++i)
            {
                s_peak = std::max(s_peak, std::fabs(samples[i * channels]));
                if (std::fabs(samples[i * channels]) < 0.3f)
                {
                    ++s_quietFrames;
                    continue;
                }
                // The song clock keeps only its last second: read it now.
                if (s_quietFrames > 4800u)
                    if (const auto song = song_time::at(startNs + static_cast<uint64_t>(i * 1.0e9 / s_probeRate) -
                                                        static_cast<uint64_t>(s_hostToSdl)))
                    {
                        std::lock_guard lock(s_probeMutex);
                        s_arrivals.push_back(*song);
                    }
                s_quietFrames = 0;
            }
            return noErr;
        }

        AudioObjectID blackHole()
        {
            const AudioObjectPropertyAddress all{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                                 kAudioObjectPropertyElementMain};
            UInt32 size = 0;
            AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &all, 0, nullptr, &size);
            std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
            AudioObjectGetPropertyData(kAudioObjectSystemObject, &all, 0, nullptr, &size, devices.data());
            for (const AudioObjectID device : devices)
            {
                const AudioObjectPropertyAddress nameOf{kAudioObjectPropertyName, kAudioObjectPropertyScopeGlobal,
                                                        kAudioObjectPropertyElementMain};
                CFStringRef name = nullptr;
                UInt32 n = sizeof(name);
                char text[256] = {};
                if (AudioObjectGetPropertyData(device, &nameOf, 0, nullptr, &n, &name) != noErr || !name)
                    continue;
                CFStringGetCString(name, text, sizeof text, kCFStringEncodingUTF8);
                CFRelease(name);
                if (std::string(text) == "BlackHole 2ch") // the game's --audio-device, not 64ch
                    return device;
            }
            return 0;
        }

        void soundProbe()
        {
            const auto now = song_time::at(SDL_GetTicksNS());
            s_probeDevice = blackHole();
            if (!now || !s_probeDevice)
            {
                std::cerr << "[bot_live] sound probe needs a song playing and BlackHole" << std::endl;
                return;
            }
            std::vector<int16_t> click(96, 0);
            for (size_t i = 0; i < 48; ++i)
                click[i] = static_cast<int16_t>(i % 2 ? -30000 : 30000);
            const int sound = synth::timeline().addSound(click, 48000u);
            s_clicks.clear();
            for (int i = 0; i < 60; ++i)
            {
                s_clicks.push_back(*now + 1000.0 + 500.0 * i);
                synth::timeline().schedule(s_clicks.back(), sound, 1.0f);
            }
            const AudioObjectPropertyAddress rateOf{kAudioDevicePropertyNominalSampleRate,
                                                    kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
            UInt32 n = sizeof(s_probeRate);
            AudioObjectGetPropertyData(s_probeDevice, &rateOf, 0, nullptr, &n, &s_probeRate);
            s_hostToSdl = static_cast<int64_t>(clock_gettime_nsec_np(CLOCK_UPTIME_RAW)) -
                          static_cast<int64_t>(SDL_GetTicksNS());
            AudioDeviceCreateIOProcID(s_probeDevice, probeInput, nullptr, &s_probeProc);
            const OSStatus started = AudioDeviceStart(s_probeDevice, s_probeProc);
            std::cerr << "[bot_live] sound probe: 60 clicks from song " << s_clicks.front() << " ms, input "
                      << (started == noErr ? "started" : "failed") << " at " << s_probeRate << " Hz" << std::endl;
        }

        void soundReport()
        {
            if (s_probeProc)
            {
                AudioDeviceStop(s_probeDevice, s_probeProc);
                AudioDeviceDestroyIOProcID(s_probeDevice, s_probeProc);
                s_probeProc = nullptr;
            }
            std::vector<double> late;
            std::lock_guard lock(s_probeMutex);
            for (const double song : s_arrivals)
            {
                // The click it is: the last one scheduled before the song then.
                const auto click = std::upper_bound(s_clicks.begin(), s_clicks.end(), song);
                if (click != s_clicks.begin())
                    late.push_back(song - *(click - 1));
            }
            std::cerr << "[bot_live] sound probe: " << s_arrivals.size() << " clicks heard, the host's own figure "
                      << soundDelayMs() << " ms; " << s_buffers << " input buffers, peak " << s_peak << ", "
                      << synth::timeline().started() << " timeline sounds started" << std::endl;
            if (late.empty())
                return;
            double sum = 0.0;
            for (const double l : late)
                sum += l;
            const double mean = sum / static_cast<double>(late.size());
            double var = 0.0;
            for (const double l : late)
                var += (l - mean) * (l - mean);
            std::sort(late.begin(), late.end());
            char line[200];
            std::snprintf(line, sizeof line, "[bot_live] sound heard late: n=%zu mean=%.2f sd=%.2f min=%.2f p50=%.2f max=%.2f ms",
                          late.size(), mean, std::sqrt(var / static_cast<double>(late.size())), late.front(),
                          late[late.size() / 2u], late.back());
            std::cerr << line << std::endl;
        }
#endif

        struct PollTag;
        void onPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const BeatMatcher matcher(rdram, GPR_U32(ctx, 4));
            const GuitarTrackWatcherImpl track(rdram, matcher.swingWatcher());
            if (!track.address || track.vtable() != s_addresses->guitarWatcherVtable || track.player() != 0)
                return;
            s_matcher = matcher.address;
            if (s_armed.empty())
                return;
            // Gems from a second on, as the song clock counts them.
            std::vector<Gem> gems;
            const auto list = track.gems();
            for (int i = 0; i < list.size(); ++i)
            {
                const float ms = list[i].ms() - track.sync();
                if (ms < matcher.now() + 1000.0f || !track.mine(i))
                    continue;
                uint32_t buttons = 0u;
                for (int slot = 0; slot < 5; ++slot)
                    if ((list[i].slots() >> slot) & 1u)
                        buttons |= input::kActions[slot].button;
                gems.push_back({i, ms, buttons});
            }
            stop();
            {
                std::lock_guard lock(s_mutex);
                s_heard.clear();
                s_strums.clear();
            }
            s_hits.clear();
            s_missNs.clear();
            s_pictures.clear();
            song_time::onHeard = onHeard;
            onPictureClock = pictureClock;
            std::cerr << "[bot_live] playing " << gems.size() << " gems on " << s_armed << std::endl;
            s_thread = std::thread(play, s_armed, std::move(gems));
            s_armed.clear();
        }

        struct HitTag;
        void onHit(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            // Player::Hit(float ms, int gem, ...): the ms it was judged at.
            if (s_matcher && s_thread.joinable())
                s_hits.emplace_back(static_cast<int32_t>(GPR_U32(ctx, 5)), ctx->f[12]);
        }

        struct MissTag;
        void onMiss(uint8_t *, R5900Context *, PS2Runtime *)
        {
            if (s_thread.joinable())
                s_missNs.push_back(SDL_GetTicksNS());
        }

        struct DtorTag;
        void onDtor(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 4) != s_matcher)
                return;
            s_matcher = 0u;
            if (!s_thread.joinable())
                return;
            stop();
            song_time::onHeard = nullptr;
            onPictureClock = nullptr;
            report();
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        script::addCommand("ghc_bot_live", [](const script::Call &call) -> script::Node {
            if (call.symbol(1) == "report")
                report();
            else if (call.symbol(1) == "hits")
                return script::floatNode(static_cast<float>(s_measured));
            else if (call.symbol(1) == "misses")
                return script::floatNode(static_cast<float>(s_misses));
            else if (call.symbol(1) == "mean")
                return script::floatNode(s_mean);
            else if (call.symbol(1) == "spread")
                return script::floatNode(s_spread);
            else if (call.symbol(1) == "worst")
                return script::floatNode(s_worst);
            else if (call.symbol(1) == "frame_judge")
                press_time::on = false;
            else if (call.symbol(1) == "keep_stalls")
                s_keepStalls = true;
#ifdef __APPLE__
            else if (call.symbol(1) == "sound_probe")
                soundProbe();
            else if (call.symbol(1) == "sound_report")
                soundReport();
#endif
            else if (call.symbol(1) == "lead")
                screen_delay::forcedMs = call.number(2);
            else
                s_armed = call.symbol(1);
            return {};
        });
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<HitTag>::install(runtime, addresses.playerHit, onHit);
        EntryHook<MissTag>::install(runtime, addresses.playerMiss, onMiss);
        EntryHook<DtorTag>::install(runtime, addresses.beatMatcherDtor, onDtor);
    }
}
