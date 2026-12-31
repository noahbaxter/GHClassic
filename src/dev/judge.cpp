#include "dev/judge.h"

#include "build_info.h"
#include "custom/song_files.h"
#include "dev/run_log.h"
#include "disc/ark.h"
#include "gameplay/engine/no_fail.h"
#include "gameplay/engine/note_engine.h"
#include "gameplay/engine/tally.h"
#include "gameplay/extended/guitar/gem_kinds.h"
#include "guest/beatmatch.h"
#include "hook.h"
#include "save/results.h"
#include "script.h"
#include "settings/settings.h"

#include "ps2_runtime_macros.h"
#include "runtime/ee_scheduler.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace gh2::judge
{
    namespace
    {
        constexpr uint32_t kGamePanelPoll = 0x106e30u, kJoypadPoll = 0x2a9a50u;
        const Addresses *s_addresses = nullptr;
        PS2Runtime::RecompiledFunction s_panelPoll = nullptr, s_getSongMs = nullptr;
        run_log::Replay &s_run = run_log::replay();
        bool s_judging = false, s_judged = false;
        float s_judgeMs = 0.0f;

        // Serving (GHC_JUDGE_SERVE): one booted game judging run after run,
        // each a path on stdin, each answered on stdout,
        //   judged <path> <score> <streak> <stars> <hit> <passed> <failed> <accuracy>
        // or "judged <path> error". scenarios/judge_serve.dta loops it.
        bool s_serve = false;
        std::mutex s_jobsLock;
        std::deque<std::string> s_jobs;
        bool s_stdinDone = false;
        std::string s_job;

        // {ghc_judge next}   1 once a run is loaded to judge, else 0
        // {ghc_judge judged}   1 once it is
        // {ghc_judge song|difficulty|no_fail}   its song's, as its header has it
        // {ghc_judge engine|part|speed}   its key's
        // {ghc_judge done score streak stars hit passed}   the answer
        script::Node judgeCommand(const script::Call &call)
        {
            const std::string op = call.symbol(1);
            if (op == "next")
            {
                std::string job;
                {
                    std::lock_guard<std::mutex> lock(s_jobsLock);
                    if (s_jobs.empty() && s_stdinDone)
                        std::_Exit(0);
                    if (!s_jobs.empty())
                    {
                        job = s_jobs.front();
                        s_jobs.pop_front();
                    }
                }
                if (job.empty())
                {
                    // Idle on the stepped clock is a spin: rest between polls.
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    return {0u, script::kInt};
                }
                if (!run_log::load(job) || s_run.song.empty() || s_run.difficulty.empty())
                {
                    std::printf("judged %s error\n", job.c_str());
                    std::fflush(stdout);
                    return {0u, script::kInt};
                }
                s_judged = false;
                s_job = job;
                // A custom song's entry, as its row in the list would put it.
                if (s_run.song.rfind("cs_", 0u) == 0u)
                    custom::readyEntries(call.rdram, call.ctx, call.runtime, {s_run.song});
                return {1u, script::kInt};
            }
            if (op == "judged")
                return {s_judged ? 1u : 0u, script::kInt};
            if (op == "no_fail")
                return {s_run.noFail ? 1u : 0u, script::kInt};
            if (op == "song")
                return call.word(s_run.song);
            if (op == "difficulty")
                return call.word(s_run.difficulty);
            if (op == "engine")
                return call.word(s_run.engine);
            if (op == "part")
                return call.word(s_run.part);
            if (op == "speed")
                return {static_cast<uint32_t>(s_run.speed), script::kInt};
            if (op == "done")
            {
                std::printf("judged %s %d %d %d %d %d %d %u\n", s_job.c_str(), int(call.number(2)), int(call.number(3)),
                            int(call.number(4)), int(call.number(5)), int(call.number(6)), int(gh2::failedThisPlay()),
                            tally::of(0).accuracy());
                std::fflush(stdout);
                return {};
            }
            return {};
        }

        void getSongMs(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            callOriginal(rdram, ctx, runtime, s_addresses->playerMatcherGetSongMs, s_getSongMs);
            if (s_judging)
                ctx->f[0] = s_judgeMs;
        }

        // GHC_JUDGE_CHARTS=<dir>: <dir>/<game>.<song>.chart, a disc song's as
        // ghc-server's judge puts it in: the hopo_threshold its engine was
        // given, then the MIDI its reader was (a GH1 song's as gh1/songs.cpp
        // makes it).
        int32_t s_threshold = 0;
        struct ThresholdTag;
        void onThreshold(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            s_threshold = guest::GameGemList(rdram, GPR_U32(ctx, 4)).hopoThreshold();
        }
        void writeChart()
        {
            const char *dir = std::getenv("GHC_JUDGE_CHARTS");
            if (!dir || guitar::playingCustom())
                return;
            const auto midi = ark::readFile(guitar::loadingMidi());
            if (!midi)
                return;
            std::filesystem::create_directories(dir);
            const std::string key = save::playedKey(s_run.song, s_run.difficulty);
            std::ofstream out(std::filesystem::path(dir) / (key.substr(0u, key.find('.', key.find('.') + 1u)) + ".chart"),
                              std::ios::binary);
            out << s_threshold << "\n";
            out.write(reinterpret_cast<const char *>(midi->data()), static_cast<std::streamsize>(midi->size()));
        }

        // GHC_JUDGE_SNAPSHOT=<dir>: <dir>/<run's name>.ghcsnap, the state the
        // judge loop starts from, for ghc-server's WebAssembly judge to judge
        // any run of the chart from. A text header to "data", then the
        // R5900Context, the scratchpad and guest RAM.
        void snapshot(uint8_t *rdram, const R5900Context *ctx, PS2Runtime *runtime, uint32_t panel)
        {
            const char *dir = std::getenv("GHC_JUDGE_SNAPSHOT");
            if (!dir)
                return;
            std::filesystem::create_directories(dir);
            const auto path = std::filesystem::path(dir) / (std::filesystem::path(s_job).stem().string() + ".ghcsnap");
            std::ofstream out(path, std::ios::binary);
            out << "ghcsnap 1\nversion " << build::kVersion << "\nsong " << s_run.song << "\ndifficulty " << s_run.difficulty
                << "\nengine " << noteEngineName(noteEngine())
                // A custom song's midi_file: every custom chart judges from
                // its snapshot, put in by that name (ghc-server's reload).
                << (guitar::playingCustom() ? "\nmidi " + guitar::loadingMidi() : std::string()) << "\nram_mb "
                << PS2X_EE_RAM_MB << "\nctx_size "
                << sizeof(R5900Context) << std::hex << "\npanel " << panel << "\ncop0 " << runtime->cop0Count()
                << std::dec << "\nthread " << runtime->eeScheduler().currentThreadId() << "\n";
            for (const EeSemaphoreSnapshot &sema : runtime->eeScheduler().snapshot().semaphores)
                out << "sema " << sema.id << " " << sema.count << " " << sema.maxCount << " " << sema.waiters << "\n";
            for (int key = 0; key < settings::kKeyCount; ++key)
                out << "setting " << key << " " << settings::get(static_cast<settings::Key>(key)) << "\n";
            for (const auto &[slot, name] : script::commandSlots())
                out << "command " << std::hex << slot << std::dec << " " << name << "\n";
            // A custom song's: its audio's size and first bytes, for the
            // judge to open the stream another chart's BeatMatch asks for.
            if (guitar::playingCustom())
            {
                std::string path = guitar::loadingMidi();
                path.replace(path.size() - 4u, 4u, ".vgs");
                if (const auto vgs = ark::readFile(path))
                {
                    out << "vgs " << path << " " << vgs->size() << " ";
                    char hex[3];
                    for (size_t i = 0; i < std::min<size_t>(vgs->size(), 8192u); ++i)
                    {
                        std::snprintf(hex, sizeof hex, "%02x", (*vgs)[i]);
                        out << hex;
                    }
                    out << "\n";
                }
            }
            out << "data\n";
            out.write(reinterpret_cast<const char *>(ctx), sizeof(R5900Context));
            out.write(reinterpret_cast<const char *>(ps2GetScratchpadHostPtr()), PS2_SCRATCHPAD_SIZE);
            out.write(reinterpret_cast<const char *>(rdram), PS2_RAM_SIZE);
            std::cerr << "[judge] snapshot " << path.string() << std::endl;
        }

        void judge(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const auto start = std::chrono::steady_clock::now();
            const uint32_t panel = GPR_U32(ctx, 4);
            snapshot(rdram, ctx, runtime, panel);
            writeChart();
            const R5900Context saved = *ctx;
            s_judging = true;
            uint32_t stuck = 0;
            while (s_run.at < s_run.log.size())
            {
                const size_t was = s_run.at;
                if (s_run.log[was].poll)
                {
                    s_judgeMs = std::bit_cast<float>(s_run.log[was].ms);
                    runtime->callGuestFunction(rdram, ctx, kGamePanelPoll, {panel}, s_panelPoll);
                }
                else
                    runtime->callGuestFunction(rdram, ctx, kJoypadPoll, {});
                if (s_run.at == was)
                {
                    ++s_run.at;
                    ++stuck;
                }
            }
            s_judging = false;
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            std::cerr << "[judge] " << s_run.log.size() << " entries in " << ms << " ms, " << stuck << " not taken"
                      << std::endl;
            script::run(rdram, ctx, runtime,
                        std::string("{") + (s_serve ? "ghc_judge done" : "ghc_log judge") +
                            " {player0 score} {player0 longest_streak} {player0 num_stars} "
                            "{player0 gems_hit} {player0 gems_passed}}");
            if (!s_serve)
            {
                std::cerr << std::flush;
                std::_Exit(0);
            }
            *ctx = saved;
        }

        void panelPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (s_run.started && !s_judged)
            {
                s_judged = true;
                judge(rdram, ctx, runtime);
            }
            callOriginal(rdram, ctx, runtime, kGamePanelPoll, s_panelPoll);
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        s_serve = std::getenv("GHC_JUDGE_SERVE") != nullptr;
        if (s_serve)
        {
            EntryHook<ThresholdTag>::install(runtime, addresses.willBeNoStrum, onThreshold);
            s_run.on = true;
            s_judged = true; // nothing to judge until a run comes
            std::thread([]
                        {
                std::string line;
                while (std::getline(std::cin, line))
                    if (!line.empty())
                    {
                        std::lock_guard<std::mutex> lock(s_jobsLock);
                        s_jobs.push_back(line);
                    }
                std::lock_guard<std::mutex> lock(s_jobsLock);
                s_stdinDone = true; })
                .detach();
            script::addCommand("ghc_judge", judgeCommand);
        }
        if (s_serve || (s_run.on && std::getenv("GHC_JUDGE")))
        {
            replaceKeeping(runtime, kGamePanelPoll, panelPoll, s_panelPoll);
            replaceKeeping(runtime, addresses.playerMatcherGetSongMs, getSongMs, s_getSongMs);
        }
    }
}
