#include "host/audio.h"

#include "dev/timing.h"
#include "host/record.h"
#include "host/song_log.h"
#include "runtime/host_clock.h"

#include <SDL3/SDL.h>
#ifdef __APPLE__
#include <CoreAudio/CoreAudio.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <thread>
#include <vector>

namespace gh2
{
    namespace
    {
        std::atomic<AudioSource> s_source{nullptr};
        std::atomic<AudioSource> s_movieSource{nullptr};
        SDL_AudioStream *s_stream = nullptr;
        std::thread s_timer;
        std::atomic<bool> s_timerRunning{false};
        std::string s_deviceName;
        float s_periodMs = 0.0f; // the device's buffer

        void render(std::vector<float> &buffer, size_t frames)
        {
            buffer.assign(frames * 2u, 0.0f);
            if (AudioSource source = s_source.load(std::memory_order_acquire))
                source(buffer.data(), frames);
            if (AudioSource movie = s_movieSource.load(std::memory_order_acquire))
                movie(buffer.data(), frames);
        }

        // SDL asks for bytes as the device drains, and gets exactly that many.
        void pull(void *, SDL_AudioStream *stream, int additional, int)
        {
            static std::vector<float> buffer;
            const size_t frames = static_cast<size_t>(additional) / (2u * sizeof(float));
            if (frames == 0u)
                return;
            static std::chrono::steady_clock::time_point lastPull;
            const auto pulled = std::chrono::steady_clock::now();
            if (lastPull != std::chrono::steady_clock::time_point{})
                song_log::audioPull(std::chrono::duration<float, std::milli>(pulled - lastPull).count(), s_periodMs);
            lastPull = pulled;
            if (timing::on())
            {
                static uint64_t last = 0;
                const uint64_t now = timing::now();
                if (last != 0u)
                    timing::span(timing::kPullInterval, last, now);
                last = now;
                timing::sample(timing::kPullFrames, static_cast<double>(frames));
                timing::sample(timing::kPullQueued, SDL_GetAudioStreamQueued(stream) / (2.0 * sizeof(float)) * 1000.0 / kAudioRate);
            }
            render(buffer, frames);
            record::audio(buffer.data(), frames);
            SDL_PutAudioStreamData(stream, buffer.data(), static_cast<int>(frames * 2u * sizeof(float)));
        }

#ifdef __APPLE__
        template <typename T>
        T property(AudioObjectID object, AudioObjectPropertySelector selector, AudioObjectPropertyScope scope)
        {
            const AudioObjectPropertyAddress address{selector, scope, kAudioObjectPropertyElementMain};
            T value{};
            UInt32 size = sizeof(value);
            return AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) == noErr ? value : T{};
        }

        // By kAudioObjectPropertyName, else the default output.
        AudioObjectID coreAudioDevice(const char *name)
        {
            const AudioObjectPropertyAddress all{kAudioHardwarePropertyDevices, kAudioObjectPropertyScopeGlobal,
                                                 kAudioObjectPropertyElementMain};
            UInt32 size = 0;
            AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &all, 0, nullptr, &size);
            std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
            if (name && !devices.empty() &&
                AudioObjectGetPropertyData(kAudioObjectSystemObject, &all, 0, nullptr, &size, devices.data()) == noErr)
                for (const AudioObjectID device : devices)
                {
                    const CFStringRef got = property<CFStringRef>(device, kAudioObjectPropertyName,
                                                                  kAudioObjectPropertyScopeGlobal);
                    char text[256] = {};
                    const bool same = got && CFStringGetCString(got, text, sizeof text, kCFStringEncodingUTF8) &&
                                      std::string(text) == name;
                    if (got)
                        CFRelease(got);
                    if (same)
                        return device;
                }
            return property<AudioObjectID>(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice,
                                           kAudioObjectPropertyScopeGlobal);
        }

        // Summed as JUCE 7.0.9 does: device latency, safety offset, IO buffer
        // and the first output stream's latency.
        double coreAudioMs(AudioObjectID device)
        {
            const double rate =
                property<Float64>(device, kAudioDevicePropertyNominalSampleRate, kAudioObjectPropertyScopeGlobal);
            if (rate <= 0.0)
                return 0.0;
            uint32_t frames = property<UInt32>(device, kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput) +
                              property<UInt32>(device, kAudioDevicePropertySafetyOffset, kAudioObjectPropertyScopeOutput) +
                              property<UInt32>(device, kAudioDevicePropertyBufferFrameSize, kAudioObjectPropertyScopeGlobal);
            const AudioObjectPropertyAddress streamsOf{kAudioDevicePropertyStreams, kAudioObjectPropertyScopeOutput,
                                                       kAudioObjectPropertyElementMain};
            UInt32 size = 0;
            AudioObjectGetPropertyDataSize(device, &streamsOf, 0, nullptr, &size);
            std::vector<AudioObjectID> streams(size / sizeof(AudioObjectID));
            if (!streams.empty() &&
                AudioObjectGetPropertyData(device, &streamsOf, 0, nullptr, &size, streams.data()) == noErr)
                frames += property<UInt32>(streams[0], kAudioStreamPropertyLatency, kAudioObjectPropertyScopeGlobal);
            return frames * 1000.0 / rate;
        }
#endif

        // Muted: 10 ms at a time against the host clock, as a device would.
        void runTimer()
        {
            constexpr size_t kFrames = kAudioRate / 100u;
            std::vector<float> buffer;
            auto next = ps2x::host_clock::now();
            while (s_timerRunning.load(std::memory_order_relaxed))
            {
                next += std::chrono::milliseconds(10);
                std::this_thread::sleep_until(ps2x::host_clock::real(next));
                render(buffer, kFrames);
                record::audio(buffer.data(), kFrames);
            }
        }
    }

    void setAudioDevice(const std::string &name) { s_deviceName = name; }

    void mixAudioTo(std::chrono::steady_clock::time_point to)
    {
        static std::vector<float> buffer;
        static const auto from = ps2x::host_clock::now();
        static uint64_t mixed = 0;
        // Counted from the first, so the sound never drifts from the clock.
        const auto wanted = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(to - from).count() * kAudioRate / 1000000000);
        if (wanted <= mixed)
            return;
        render(buffer, wanted - mixed);
        record::audio(buffer.data(), wanted - mixed);
        mixed = wanted;
    }

    void openAudio(bool mute)
    {
        if (mute && ps2x::host_clock::stepped())
        {
            mixAudioTo(ps2x::host_clock::now());
            return;
        }
        if (mute)
        {
            s_timerRunning = true;
            s_timer = std::thread(runTimer);
            return;
        }
        // About 10 ms a device period: the note chart is timed against it.
        SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "512");
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
        {
            std::cerr << "[audio] init: " << SDL_GetError() << std::endl;
            return;
        }
        const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, static_cast<int>(kAudioRate)};
        SDL_AudioDeviceID wanted = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
        if (!s_deviceName.empty())
        {
            int count = 0;
            SDL_AudioDeviceID *devices = SDL_GetAudioPlaybackDevices(&count);
            for (int i = 0; devices && i < count; ++i)
            {
                const char *name = SDL_GetAudioDeviceName(devices[i]);
                if (name && std::string(name).find(s_deviceName) != std::string::npos)
                    wanted = devices[i];
            }
            SDL_free(devices);
            if (wanted == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
                std::cerr << "[audio] no playback device named " << s_deviceName << ", using the default" << std::endl;
        }
        s_stream = SDL_OpenAudioDeviceStream(wanted, &spec, pull, nullptr);
        if (!s_stream)
        {
            std::cerr << "[audio] open: " << SDL_GetError() << std::endl;
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
            return;
        }
        SDL_ResumeAudioStreamDevice(s_stream);
        SDL_AudioSpec got{};
        int frames = 0;
        const SDL_AudioDeviceID device = SDL_GetAudioStreamDevice(s_stream);
        SDL_GetAudioDeviceFormat(device, &got, &frames);
        const char *name = SDL_GetAudioDeviceName(device);
        s_periodMs = static_cast<float>(frames) * 1000.0f / static_cast<float>(std::max(got.freq, 1));
        std::cerr << "[audio] " << SDL_GetCurrentAudioDriver() << ", \"" << (name ? name : "?") << "\", " << got.freq
                  << " Hz, " << got.channels << " ch, buffer " << frames << " frames (" << s_periodMs << " ms)"
                  << std::endl;
    }

    float soundDelayMs()
    {
        if (forcedSoundMs >= 0.0f)
            return forcedSoundMs;
        SDL_AudioSpec got{};
        int frames = 0;
        if (!s_stream || !SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s_stream), &got, &frames) || got.freq <= 0 ||
            frames <= 0)
            return 0.0f;
#ifdef __APPLE__
        // SDL_coreaudio.m queues three buffers, or pairs enough to hold 15 ms.
        const double period = frames * 1000.0 / got.freq;
        const int buffers = period < 15.0 ? static_cast<int>(std::ceil(15.0 / period)) * 2 : 3;
        const AudioObjectID device = coreAudioDevice(s_deviceName.empty() ? nullptr
                                                     : SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(s_stream)));
        return static_cast<float>(buffers * period + coreAudioMs(device));
#else
        return 0.0f;
#endif
    }

    void closeAudio()
    {
        if (s_timer.joinable())
        {
            s_timerRunning = false;
            s_timer.join();
        }
        if (s_stream)
        {
            SDL_DestroyAudioStream(s_stream);
            s_stream = nullptr;
            SDL_QuitSubSystem(SDL_INIT_AUDIO);
        }
    }

    void setAudioSource(AudioSource source)
    {
        s_source.store(source, std::memory_order_release);
    }

    void setMovieAudioSource(AudioSource source)
    {
        s_movieSource.store(source, std::memory_order_release);
    }
}
