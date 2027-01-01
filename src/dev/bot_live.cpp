#include "dev/bot_live.h"

#include "gameplay/engine/press_time.h"
#include "gameplay/engine/song_time.h"
#include "guest/beatmatch.h"
#include "hook.h"
#include "host/audio.h"
#include "host/bindings.h"
#include "host/input.h"
#include "host/screen_delay.h"
#include "script.h"
#include "settings/latency.h"

#include "ps2_runtime_macros.h"

#include <SDL3/SDL.h>
#ifdef __APPLE__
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
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <random>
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
            bool strum; // else a gamepad's, pressed and let go
        };

        const Addresses *s_addresses = nullptr;
        // A gem's key is player * kKey + gem.
        constexpr int kPlayers = 2, kKey = 100000;
        uint32_t s_matchers[kPlayers] = {};
        std::string s_armed[kPlayers];
        std::thread s_threads[kPlayers];
        std::atomic<bool> s_stop{false};

        bool playing()
        {
            return s_threads[0].joinable() || s_threads[1].joinable();
        }

        // s_heard and s_strums under s_mutex.
        struct Heard
        {
            uint64_t ns;
            float ms;
        };
        std::mutex s_mutex;
        std::vector<Heard> s_heard;
        std::map<int, uint64_t> s_strums;
        std::vector<std::pair<int, float>> s_hits; // game thread's
        std::vector<uint64_t> s_missNs;
        std::vector<float> s_missMs; // and the song time each was judged at
        int s_misses = 0; // not near a stall
        int s_measured = 0;
        float s_jitterMs = 0.0f; // each strum's spread off its gem, sd
        float s_fretsLateMs = 0.0f; // the frets down this long after it, or up to 10 ms less
        // {ghc_bot_live even}: strums spread evenly this far either side, one a
        // gem and none for a gem close behind another, its pair's.
        float s_evenMs = 0.0f;
        uint32_t s_seed = 1u;
        constexpr float kPairMs = 200.0f;
        struct Aim
        {
            float ms;
            bool pair; // a gem close behind it, so late ends halfway to that
        };
        std::map<int, Aim> s_aims; // the gems struck at, under s_mutex
        std::map<int, std::pair<uint64_t, uint64_t>> s_waits; // and when each was struck and its frets came
        float s_mean = 0.0f, s_spread = 0.0f, s_worst = 0.0f;
        std::vector<Heard> s_pictures; // each frame's highway clock, less the latency shift

        void pictureClock(uint64_t ns, float seconds)
        {
            if (playing())
                s_pictures.push_back({ns, seconds * 1000.0f - clockShiftMs()});
        }

        bool songAt(uint64_t ns, double &ms, double fromMs = -1000.0, double toMs = 1000.0);

        // How far each frame's highway stood ahead of the music ({ghc_bot_live lead <ms>}).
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

        // Heard positions near `ns` fitted to a line: the mix's ticks jitter, the line doesn't.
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

        // When the music reaches `ms`; the rate is measured, so --speed keeps time.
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
            std::mt19937 rng(s_seed);
            std::normal_distribution<float> off(0.0f, s_jitterMs);
            std::uniform_real_distribution<float> even(-s_evenMs, s_evenMs);
            for (size_t i = 0; i < gems.size() && !s_stop; ++i)
            {
                if ((s_evenMs > 0.0f || s_fretsLateMs > 0.0f) && i > 0 && gems[i].ms - gems[i - 1].ms < kPairMs)
                    continue;
                float by = s_evenMs > 0.0f ? even(rng) : s_jitterMs > 0.0f ? off(rng) : 0.0f;
                // Half of the even ones within 8 ms of where the window should end.
                if (s_evenMs > 0.0f && rng() % 2u)
                {
                    const float gap = i + 1 < gems.size() ? gems[i + 1].ms - gems[i].ms : 1000.0f;
                    by = by * 8.0f / s_evenMs + (rng() % 2u ? std::min(100.0f, gap / 2.0f) : -100.0f);
                }
                const float due = gems[i].ms + by;
                uint64_t at = 0u;
                while (!s_stop && (at = when(due)) == 0u)
                    SDL_DelayPrecise(10000000ull);
                while (!s_stop && at > SDL_GetTicksNS() + 20000000ull)
                {
                    waitUntil(at - 20000000ull);
                    at = when(due);
                }
                waitUntil(at);
                if (s_stop)
                    break;
                frets = gems[i].buttons;
                // A gamepad's chord a fret at a time, the rest late.
                const uint32_t first = gems[i].strum ? 0u : frets & (0u - frets);
                const bool late = s_fretsLateMs > 0.0f && first != frets;
                uint64_t struck = 0u;
                if (late)
                {
                    setScriptedDevice(device, static_cast<uint16_t>(first | (gems[i].strum ? pad::kDown : 0u)));
                    struck = SDL_GetTicksNS();
                    waitUntil(when(due + std::uniform_real_distribution<float>(s_fretsLateMs - 10.0f, s_fretsLateMs)(rng)));
                }
                setScriptedDevice(device, static_cast<uint16_t>(frets | (gems[i].strum ? pad::kDown : 0u)));
                {
                    std::lock_guard lock(s_mutex);
                    s_strums[gems[i].index] = SDL_GetTicksNS();
                    if (late)
                        s_waits[gems[i].index] = {struck, s_strums[gems[i].index]};
                    s_aims[gems[i].index] = {gems[i].ms, i + 1 < gems.size() && gems[i + 1].ms - gems[i].ms < kPairMs};
                }
                // Held long enough for a poll at 30 fps.
                const float gapMs = i + 1 < gems.size() ? gems[i + 1].ms - gems[i].ms : 1000.0f;
                if (s_fretsLateMs > 0.0f)
                    waitUntil(when(due + s_fretsLateMs + 40.0f));
                else
                    waitUntil(at + static_cast<uint64_t>(std::min(40.0f, gapMs / 2.0f) * 1.0e6f));
                setScriptedDevice(device, static_cast<uint16_t>(gems[i].strum ? frets : 0u));
            }
            setScriptedDevice(device, 0u);
        }

        void stop()
        {
            s_stop = true;
            for (std::thread &t : s_threads)
                if (t.joinable())
                    t.join();
            s_stop = false;
        }

        bool s_keepStalls = false;

        // A long stall starves the music stream; how much it lost.
        double musicLostMs(uint64_t from, uint64_t to)
        {
            const double heldMs = static_cast<double>(to - from) / 1.0e6;
            double before = 0.0, after = 0.0;
            if (!songAt(to, before, -heldMs - 1000.0, -heldMs) || !songAt(to, after, 100.0, 1000.0))
                return NAN;
            return before - after;
        }

        // Near a frame over 100 ms a strum can go unseen and the music's line
        // bends. With keep_stalls, only stalls that cost music count.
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

        // Where the window ended for {ghc_bot_live even}'s strums on one side of
        // their gems: the furthest that hit, or the nearest that did not.
        float edge(bool pair, bool late, bool hit)
        {
            std::lock_guard lock(s_mutex);
            float found = hit ? 0.0f : 1000.0f;
            for (const auto &[gem, aim] : s_aims)
            {
                double truth = 0.0;
                const uint64_t ns = s_strums[gem];
                if (aim.pair != pair || nearStall(ns) || !songAt(ns, truth))
                    continue;
                // By the time the game judged it at, a hit's (the pair's other
                // gem's too) or a miss's: a busy computer reads it late.
                float at = 1.0e9f;
                const auto nearer = [&](float ms) {
                    if (std::fabs(ms - truth) < std::fabs(at - truth))
                        at = ms;
                };
                for (const auto &hit : s_hits)
                    nearer(hit.second);
                for (const float ms : s_missMs)
                    nearer(ms);
                const float off = (std::fabs(at - truth) < 30.0 ? at : static_cast<float>(truth)) - aim.ms;
                const bool was = std::any_of(s_hits.begin(), s_hits.end(), [&](const auto &h) { return h.first == gem; });
                if ((off > 0.0f) != late || was != hit)
                    continue;
                std::cerr << "[bot_live] gem " << gem << (pair ? " pair " : " lone ") << off << (was ? " hit" : " not")
                          << std::endl;
                found = hit ? std::max(found, std::fabs(off)) : std::min(found, std::fabs(off));
            }
            std::cerr << "[bot_live] " << (pair ? "pair" : "lone") << (late ? " late " : " early ")
                      << (hit ? "furthest hit " : "nearest miss ") << found << " ms" << std::endl;
            return found;
        }

        // The longest a gem waited for its frets under {ghc_bot_live late_frets}
        // and hit, or the shortest one that did not.
        float wait(bool hit)
        {
            std::lock_guard lock(s_mutex);
            float found = hit ? 0.0f : 1000.0f;
            for (const auto &[gem, ns] : s_waits)
            {
                double from = 0.0, to = 0.0;
                const bool was = std::any_of(s_hits.begin(), s_hits.end(), [&](const auto &h) { return h.first == gem; });
                if (was != hit || nearStall(ns.first) || !songAt(ns.first, from) || !songAt(ns.second, to))
                    continue;
                // The frets' as the game judged them, a hit's or a miss's.
                double at = 1.0e9;
                for (const auto &h : s_hits)
                    if (std::fabs(h.second - to) < std::fabs(at - to))
                        at = h.second;
                for (const float miss : s_missMs)
                    if (std::fabs(miss - to) < std::fabs(at - to))
                        at = miss;
                const auto ms = static_cast<float>((std::fabs(at - to) < 30.0 ? at : to) - from);
                found = hit ? std::max(found, ms) : std::min(found, ms);
            }
            std::cerr << "[bot_live] " << s_waits.size() << " waits, " << (hit ? "longest hit " : "shortest miss ") << found
                      << " ms" << std::endl;
            return found;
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
            // A strum neither hit nor missed was never seen: a miss too.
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
        // Timeline clicks played out to BlackHole and read back on its input,
        // whose host times match the output's: each arrival is the sound's delay.
        AudioObjectID s_probeDevice = 0;
        AudioDeviceIOProcID s_probeProc = nullptr;
        std::mutex s_probeMutex;
        std::vector<double> s_arrivals;   // the song clock as each click arrived
        std::vector<double> s_clicks;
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
            const int p = track.address ? track.player() : -1;
            const bool pad = matcher.joypad();
            if (p < 0 || p >= kPlayers ||
                (track.vtable() != s_addresses->joypadWatcherVtable && track.vtable() != s_addresses->guitarWatcherVtable))
                return;
            s_matchers[p] = matcher.address;
            if (s_armed[p].empty())
                return;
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
                gems.push_back({p * kKey + i, ms, buttons, !pad});
            }
            if (!playing() || s_threads[p].joinable())
            {
                stop();
                {
                    std::lock_guard lock(s_mutex);
                    s_heard.clear();
                    s_strums.clear();
                    s_aims.clear();
                    s_waits.clear();
                }
                s_hits.clear();
                s_missNs.clear();
                s_missMs.clear();
                s_pictures.clear();
            }
            song_time::onHeard = onHeard;
            onPictureClock = pictureClock;
            std::cerr << "[bot_live] playing " << gems.size() << " gems on " << s_armed[p] << " for P" << p + 1
                      << std::endl;
            s_threads[p] = std::thread(play, s_armed[p], std::move(gems));
            s_armed[p].clear();
        }

        struct HitTag;
        void onHit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            // TrackWatcherImpl::HitGem(float ms, int gem, bool)
            const GuitarTrackWatcherImpl track(rdram, GPR_U32(ctx, 4));
            if (playing())
                s_hits.emplace_back(track.player() * kKey + static_cast<int32_t>(GPR_U32(ctx, 5)), ctx->f[12]);
        }

        struct MissTag;
        void onMiss(uint8_t *, R5900Context *ctx, PS2Runtime *) // Player::Miss(float ms, int gem)
        {
            if (!playing())
                return;
            s_missNs.push_back(SDL_GetTicksNS());
            s_missMs.push_back(ctx->f[12]);
        }

        struct DtorTag;
        void onDtor(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            uint32_t *matcher = std::find(std::begin(s_matchers), std::end(s_matchers), GPR_U32(ctx, 4));
            if (matcher == std::end(s_matchers))
                return;
            *matcher = 0u;
            if (!playing())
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
        if (const char *delay = std::getenv("GHC_SCREEN_DELAY"))
            screen_delay::forcedMs = std::strtof(delay, nullptr);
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
            else if (call.symbol(1) == "jitter")
                s_jitterMs = call.number(2);
            else if (call.symbol(1) == "late_frets")
                s_fretsLateMs = call.number(2);
            else if (call.symbol(1) == "wait")
                return script::floatNode(wait(call.symbol(2) == "hit"));
            else if (call.symbol(1) == "even")
            {
                s_evenMs = call.number(2);
                s_seed = static_cast<uint32_t>(call.number(3));
            }
            else if (call.symbol(1) == "edge")
                return script::floatNode(edge(call.symbol(2) == "pair", call.symbol(3) == "late", call.symbol(4) == "hit"));
            else if (call.symbol(1) == "lead")
                screen_delay::forcedMs = call.number(2);
            else if (call.symbol(1) == "sound_delay")
                forcedSoundMs = call.number(2);
            else if (call.symbol(1) == "stop")
                stop();
            else
                s_armed[call.size() > 2 ? static_cast<int>(call.number(2)) : 0] = call.symbol(1);
            return {};
        });
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<HitTag>::install(runtime, addresses.trackWatcherHitGem, onHit);
        EntryHook<MissTag>::install(runtime, addresses.playerMiss, onMiss);
        EntryHook<DtorTag>::install(runtime, addresses.beatMatcherDtor, onDtor);
    }
}
