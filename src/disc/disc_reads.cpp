#include "disc/disc_reads.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace gh2::disc_reads
{
    namespace
    {
        using namespace std::chrono_literals;

        struct Kept
        {
            uint32_t part;
            Read read;
            uint64_t offset;
            size_t size;
            std::vector<uint8_t> bytes; // those read so far
        };

        struct State
        {
            std::mutex mutex;
            std::condition_variable wake, finished;
            std::function<void()> asked; // the game's read, until it is done
            std::shared_ptr<Kept> kept[2]; // by Keep
            int slowMs = 0;
            size_t slowEvery = 0u, slowBytes = 0u;
        };

        size_t readFrom(State &s, const Read &read, uint64_t offset, uint8_t *to, size_t size)
        {
            int ms = 0;
            {
                const std::lock_guard lock(s.mutex);
                const size_t before = s.slowBytes;
                s.slowBytes += size;
                if (s.slowEvery > 0u && before / s.slowEvery != s.slowBytes / s.slowEvery)
                    ms = s.slowMs;
            }
            if (ms > 0)
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            return read(offset, to, size);
        }

        // The game's reads as they come, and between them the next step of
        // what is kept.
        void run(State &s)
        {
            constexpr size_t kStep = 0x20000u;
            const auto unfinished = [&s]() -> std::shared_ptr<Kept> {
                for (const auto &k : s.kept)
                    if (k && k->bytes.size() < k->size)
                        return k;
                return nullptr;
            };
            std::unique_lock lock(s.mutex);
            for (;;)
            {
                s.wake.wait(lock, [&] { return s.asked || unfinished(); });
                // A load's reads come one after another: not between those.
                if (s.wake.wait_for(lock, 20ms, [&s] { return bool(s.asked); }))
                {
                    lock.unlock();
                    s.asked();
                    lock.lock();
                    s.asked = nullptr;
                    s.finished.notify_all();
                }
                else if (const auto kept = unfinished())
                {
                    const size_t at = kept->bytes.size();
                    std::vector<uint8_t> step(std::min(kStep, kept->size - at));
                    lock.unlock();
                    const size_t got = readFrom(s, kept->read, kept->offset + at, step.data(), step.size());
                    lock.lock();
                    if (got == step.size())
                        kept->bytes.insert(kept->bytes.end(), step.begin(), step.end());
                    else
                        kept->size = at; // left to the game's own read, which says so
                }
            }
        }

        // Never freed: the thread runs until the process ends.
        State &state()
        {
            static State *s = [] {
                auto *made = new State;
                std::thread([made] { run(*made); }).detach();
                return made;
            }();
            return *s;
        }
    }

    void start(uint32_t part, const Read &read, uint64_t offset, uint8_t *to, size_t size)
    {
        State &s = state();
        std::unique_lock lock(s.mutex);
        const auto idle = [&s] { return !s.asked; };
        s.finished.wait(lock, idle);
        for (const auto &k : s.kept)
            if (k && k->part == part && offset >= k->offset && offset + size <= k->offset + k->bytes.size())
            {
                std::memcpy(to, k->bytes.data() + (offset - k->offset), size);
                return;
            }
        s.asked = [&s, read, offset, to, size] {
            if (readFrom(s, read, offset, to, size) != size)
                std::cerr << "[ark] read failed: " << size << " bytes at " << offset << std::endl;
        };
        s.wake.notify_one();
        s.finished.wait_for(lock, 4ms, idle);
    }

    bool done()
    {
        State &s = state();
        std::unique_lock lock(s.mutex);
        return s.finished.wait_for(lock, 1ms, [&s] { return !s.asked; });
    }

    void keep(Keep what, uint32_t part, const Read &read, uint64_t offset, size_t size)
    {
        State &s = state();
        const std::lock_guard lock(s.mutex);
        auto &kept = s.kept[static_cast<size_t>(what)];
        if (kept && kept->part == part && kept->offset == offset)
            return;
        kept = std::make_shared<Kept>(Kept{part, read, offset, size, {}});
        kept->bytes.reserve(size);
        s.wake.notify_one();
    }

    void slow(int ms, size_t every)
    {
        State &s = state();
        const std::lock_guard lock(s.mutex);
        s.slowMs = ms;
        s.slowEvery = every;
    }
}
