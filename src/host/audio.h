#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace gh2
{
    // The rate the SPU2 mixes at, and so the rate a source renders at.
    constexpr uint32_t kAudioRate = 48000u;

    // Adds `frames` frames of interleaved stereo float into `out`. Called on
    // the audio thread. The source's clock is the device's: the synth ticks
    // as it is pulled.
    using AudioSource = void (*)(float *out, size_t frames);

    // The frontend's side: the default output device, or muted, a thread
    // pulling at the same rate and discarding it, so the synth still runs.
    // --audio-device: the playback device whose name has this in it, in
    // place of the default one.
    void setAudioDevice(const std::string &name);
    // A stepped clock (a recording's, runtime/host_clock.h) has no thread:
    // its stepper mixes the sound up to each time with mixAudioTo().
    void openAudio(bool mute);
    void closeAudio();
    void mixAudioTo(std::chrono::steady_clock::time_point to);

    // Mix to device output, ms. 0 muted, and on Windows and Linux for now. Game thread.
    float soundDelayMs();
    // Used in place of it while not negative (tests, which are muted).
    inline std::atomic<float> forcedSoundMs{-1.0f};

    // What is pulled. Silence until one is set; settable any time.
    void setAudioSource(AudioSource source);

    // A movie's soundtrack, mixed over the first source. Null for none.
    void setMovieAudioSource(AudioSource source);
}
