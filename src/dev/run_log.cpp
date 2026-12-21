#include "dev/run_log.h"

#include "build_info.h"
#include "custom/library.h"
#include "custom/songs.h"
#include "gameplay/engine/no_fail.h"
#include "hook.h"
#include "online/run_pack.h"
#include "save/profiles.h"
#include "save/results.h"
#include "save/save.h"
#include "script.h"
#include "settings/settings.h"
#include "ui/judgements.h"

#include "ps2_runtime_macros.h"

#include <miniz.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <sstream>
#include <vector>

namespace gh2::run_log
{
    namespace
    {
        namespace fs = std::filesystem;

        struct Entry
        {
            bool poll;
            uint32_t ms; // a poll's song ms, as float bits
            uint16_t pressed;
            uint8_t lx, ly, rx, ry;
            // A read's: the press unread before it, and each bit it saw change.
            bool hasUnread = false;
            uint32_t unread = 0u;
            uint8_t presses = 0u;
            std::array<uint8_t, 16> pressBit{};
            std::array<uint32_t, 16> pressMs{};
        };

        float floatOf(uint32_t bits)
        {
            float f;
            std::memcpy(&f, &bits, 4);
            return f;
        }
        constexpr float kNone = std::numeric_limits<float>::quiet_NaN();

        // Recording: the song's log so far, from its matcher's first poll.
        std::string s_buf;
        uint32_t s_matcher = 0u;
        bool s_recording = false, s_paused = false;
        float s_lastMs = 0.0f; // the last poll's song time, for a run started over
        // The press waiting to be read when the frame's passes were first
        // checked, held for the frame's read to write.
        bool s_unreadSeen = false;
        float s_unreadMs = kNone;

        // Replaying.
        std::vector<Entry> s_log;
        size_t s_at = 0;
        bool s_replay = false, s_started = false, s_replayGamepad = false;
        Entry s_last{};
        uint32_t s_polls = 0, s_skipped = 0, s_reused = 0;
        // What the frame's passes and its read saw: the unread press until
        // the read, then each bit's change.
        float s_fedUnread = kNone;
        bool s_readDone = false;
        std::array<float, 16> s_fedPress = [] {
            std::array<float, 16> none;
            none.fill(kNone);
            return none;
        }();

        struct PollTag;
        void onPoll(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (!s_replay)
            {
                const uint32_t matcher = GPR_U32(ctx, 4);
                float ms;
                std::memcpy(&ms, &ctx->f[12], 4);
                // A new run: another BeatMatcher, or the same one back at the
                // song's start (retried from the fail screen keeps it).
                if (matcher != s_matcher || (ms < 500.0f && s_lastMs > 1000.0f))
                {
                    s_matcher = matcher;
                    s_buf.clear();
                    s_paused = false;
                }
                s_lastMs = ms;
                s_recording = true;
                uint32_t bits;
                std::memcpy(&bits, &ctx->f[12], 4);
                char line[32];
                std::snprintf(line, sizeof line, "P %08x\n", bits);
                s_buf += line;
                s_unreadSeen = false;
                s_unreadMs = kNone;
                return;
            }
            s_started = true;
            ++s_polls;
            s_readDone = false;
            s_fedUnread = kNone;
            while (s_at < s_log.size() && !s_log[s_at].poll)
            {
                ++s_at;
                ++s_skipped;
            }
            if (s_at >= s_log.size())
                return;
            std::memcpy(&ctx->f[12], &s_log[s_at].ms, 4);
            ++s_at;
            // The read that follows holds the press the frame's passes saw.
            if (s_at < s_log.size() && !s_log[s_at].poll && s_log[s_at].hasUnread)
                s_fedUnread = floatOf(s_log[s_at].unread);
        }

        struct DtorTag;
        void onDtor(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (GPR_U32(ctx, 4) == s_matcher)
            {
                s_recording = false;
                s_matcher = 0u;
            }
            if (s_replay)
                std::cerr << "[runlog] matcher gone after " << s_polls << " polls, at " << s_at << "/" << s_log.size()
                          << ", skipped " << s_skipped << " reads, reused " << s_reused << std::endl;
        }

        // Written beside and renamed over, so a half one is never left.
        void put(const fs::path &path, const std::string &bytes)
        {
            fs::path part = path;
            part += ".part";
            {
                std::ofstream out(part, std::ios::binary);
                out << bytes;
                if (!out.flush())
                    return;
            }
            std::error_code failed;
            fs::rename(part, path, failed);
        }

        std::optional<std::string> packed(const std::string &text)
        {
            const auto pack = run_pack::pack(text);
            if (!pack)
                return std::nullopt;
            size_t size = 0u;
            void *const deflated = tdefl_compress_mem_to_heap(
                pack->data(), pack->size(), &size,
                static_cast<int>(tdefl_create_comp_flags_from_zip_params(MZ_BEST_COMPRESSION, -MZ_DEFAULT_WINDOW_BITS, MZ_DEFAULT_STRATEGY)));
            if (!deflated)
                return std::nullopt;
            std::string out(static_cast<const char *>(deflated), size);
            mz_free(deflated);
            return out;
        }

        // A custom chart and its song.ini, kept once under its MD5: the
        // song's folder may change or go.
        void keepChart(const custom::Song &song)
        {
            const fs::path charts = save::besideSave("runs/charts");
            std::error_code failed;
            fs::create_directories(charts, failed);
            const fs::path chart = charts / (song.chartMd5 + fs::path(song.chart).extension().string());
            if (fs::exists(chart, failed))
                return;
            std::string ini = custom::songFile(custom::songPath(song, "song.ini"));
            if (ini.empty())
            {
                ini = "[song]\n";
                for (const auto &[key, value] : song.tags)
                    ini += key + " = " + value + "\n";
            }
            put(charts / (song.chartMd5 + ".ini"), ini);
            put(chart, custom::songFile(custom::songPath(song, song.chart)));
        }

        // {ghc_runlog_finish mode players song difficulty part score streak
        // stars hit passed won}: the run written. A run no board would take
        // says why.
        script::Node finish(const script::Call &call)
        {
            const std::string mode = call.symbol(1);
            const int players = static_cast<int>(call.number(2));
            // SetGameOver comes twice at a song's end; the first one takes it.
            // Two players' polls share the one log: nothing to replay.
            if (s_buf.empty() || players != 1)
                return {};
            const bool lost = call.number(11) == 0.0f;
            const std::string unranked = mode != "quickplay" || s_paused || lost
                                             ? mode + (s_paused ? ", paused" : "") + (lost ? ", failed" : "")
                                             : "";
            const std::string song = call.symbol(3), difficulty = call.symbol(4), part = call.symbol(5);
            const std::string controller = save::seatController(0);
            const auto profile = save::seatProfile(0);
            const auto names = save::profiles().names;
            const std::string player =
                profile && names[size_t(*profile)].size() ? names[size_t(*profile)] : std::string("GUEST");
            const auto custom = song.rfind("cs_", 0u) == 0u ? custom::catalog().find(song) : nullptr;
            const tiers::Tally timing = judgements::tally(0);

            std::ostringstream out;
            out << "# ghcrun 1\n"
                << "# version " << build::kVersion << "\n"
                << "# key " << save::playedKey(song, difficulty, part, controller) << "\n"
                << "# song " << song << "\n# difficulty " << difficulty << "\n# part " << part << "\n"
                << "# controller " << controller << "\n# player " << player << "\n"
                << "# time " << std::time(nullptr) << "\n"
                << "# score " << int(call.number(6)) << "\n# streak " << int(call.number(7)) << "\n"
                << "# stars " << int(call.number(8)) << "\n# hit " << int(call.number(9)) << "\n"
                << "# passed " << int(call.number(10)) << "\n"
                << "# no_fail " << int(noFailTicked()) << "\n# failed " << int(failedThisPlay()) << "\n"
                << "# accuracy " << timing.accuracy() << "\n# tiers";
            for (const int n : timing.counts)
                out << ' ' << n;
            out << "\n# settings " << settings::describe() << "\n";
            if (custom)
                out << "# chart " << custom->chartMd5 << "\n";
            if (!unranked.empty())
                out << "# unranked " << unranked << "\n";
            out << s_buf;
            s_buf.clear();
            s_recording = false;

            const auto bytes = packed(out.str());
            if (!bytes)
            {
                std::cerr << "[runlog] could not pack the run of " << song << std::endl;
                return {};
            }
            const char *fixed = std::getenv("GHC_RUNLOG_RECORD");
            const fs::path path =
                fixed ? fs::path(fixed)
                      : fs::path(save::besideSave("runs/" + song + "_" + std::to_string(std::time(nullptr)) + ".ghcrun"));
            std::error_code failed;
            fs::create_directories(path.parent_path(), failed);
            put(path, *bytes);
            if (custom)
                keepChart(*custom);
            std::cerr << "[runlog] wrote " << path.string() << ", " << bytes->size() << " bytes" << std::endl;
            return {};
        }

#ifndef GHC_PLAYER_BUILD
        // A kept run's text, unpacked.
        std::optional<std::string> readRun(const std::string &path)
        {
            std::ifstream in(path, std::ios::binary);
            const std::string bytes(std::istreambuf_iterator<char>(in), {});
            size_t size = 0u;
            void *const inflated = tinfl_decompress_mem_to_heap(bytes.data(), bytes.size(), &size, 0);
            if (!inflated)
                return std::nullopt;
            const std::string pack(static_cast<const char *>(inflated), size);
            mz_free(inflated);
            return run_pack::unpack(pack);
        }

        // A run's log to replay, from its start.
        bool load(const std::string &path)
        {
            const auto text = readRun(path);
            if (!text)
            {
                std::cerr << "[runlog] no run in " << path << std::endl;
                return false;
            }
            std::istringstream in(*text);
            bool unreadHeld = false;
            uint32_t unreadBits = 0u;
            for (std::string row; std::getline(in, row);)
            {
                const char *line = row.c_str();
                Entry e{};
                unsigned p, lx, ly, rx, ry;
                char word[64];
                if (line[0] == 'P' && std::sscanf(line + 1, "%x", &e.ms) == 1)
                    e.poll = true;
                else if (line[0] == 'R' && std::sscanf(line + 1, "%x %u %u %u %u", &p, &lx, &ly, &rx, &ry) == 5)
                {
                    e = {false, 0u, uint16_t(p), uint8_t(lx), uint8_t(ly), uint8_t(rx), uint8_t(ry)};
                    e.hasUnread = unreadHeld;
                    e.unread = unreadBits;
                    unreadHeld = false;
                }
                else if (line[0] == 'U' && std::sscanf(line + 1, "%x", &unreadBits) == 1)
                {
                    unreadHeld = true;
                    continue;
                }
                else if (line[0] == 'C' && std::sscanf(line + 1, "%u %x", &p, &lx) == 2)
                {
                    if (!s_log.empty() && !s_log.back().poll && s_log.back().presses < 16u && p < 16u)
                    {
                        Entry &read = s_log.back();
                        read.pressBit[read.presses] = uint8_t(p);
                        read.pressMs[read.presses++] = lx;
                    }
                    continue;
                }
                else
                {
                    if (std::sscanf(line, "# key %63s", word) == 1)
                        s_replayGamepad = std::string(word).ends_with(".gamepad");
                    continue;
                }
                s_log.push_back(e);
            }
            s_last = {false, 0u, 0u, 128, 128, 128, 128};
            std::cerr << "[runlog] replaying " << s_log.size() << " entries" << std::endl;
            return true;
        }
#endif
    }

    bool replaying() { return s_replay; }

    bool replayingGamepad() { return s_replayGamepad; }

    std::chrono::steady_clock::duration stepPeriod(std::chrono::steady_clock::duration period)
    {
        if (!s_replay || !s_started)
            return period;
        // s_at sits past the poll just made; the next poll's entry is ahead.
        size_t next = s_at;
        while (next < s_log.size() && !s_log[next].poll)
            ++next;
        if (next >= s_log.size() || s_at == 0)
            return period;
        size_t last = s_at - 1;
        while (last > 0 && !s_log[last].poll)
            --last;
        const float dt = std::clamp(floatOf(s_log[next].ms) - floatOf(s_log[last].ms), 1.0f, 100.0f);
        return std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<float, std::milli>(dt));
    }

    void pad(uint16_t &pressed, uint8_t &lx, uint8_t &ly, uint8_t &rx, uint8_t &ry)
    {
        if (s_recording)
        {
            char line[48];
            if (!std::isnan(s_unreadMs))
            {
                uint32_t bits;
                std::memcpy(&bits, &s_unreadMs, 4);
                std::snprintf(line, sizeof line, "U %08x\n", bits);
                s_buf += line;
            }
            // The frame's passes were checked before its read: later calls
            // are not what the log holds.
            s_unreadSeen = true;
            s_unreadMs = kNone;
            std::snprintf(line, sizeof line, "R %04x %u %u %u %u\n", pressed, lx, ly, rx, ry);
            s_buf += line;
            return;
        }
        if (!s_replay || !s_started)
            return;
        s_fedPress.fill(kNone);
        s_readDone = true;
        if (s_at < s_log.size() && !s_log[s_at].poll)
        {
            s_last = s_log[s_at++];
            for (uint8_t i = 0; i < s_last.presses; ++i)
                s_fedPress[s_last.pressBit[i]] = floatOf(s_last.pressMs[i]);
        }
        else
            ++s_reused;
        pressed = s_last.pressed;
        lx = s_last.lx;
        ly = s_last.ly;
        rx = s_last.rx;
        ry = s_last.ry;
    }

    void press(uint16_t bit, float ms)
    {
        if (!s_recording || s_replay || bit >= 16u)
            return;
        uint32_t bits;
        std::memcpy(&bits, &ms, 4);
        char line[32];
        std::snprintf(line, sizeof line, "C %u %08x\n", bit, bits);
        s_buf += line;
    }

    void unread(float ms)
    {
        if (!s_recording || s_replay || s_unreadSeen)
            return;
        s_unreadSeen = true;
        s_unreadMs = ms;
    }

    bool feeding() { return s_replay && s_started; }

    float fedPressMs(uint16_t bit) { return bit == 0u ? kNone : s_fedPress[std::countr_zero(bit)]; }

    float fedUnreadMs() { return s_readDone ? kNone : s_fedUnread; }

    void screen(const std::string &name)
    {
        if (s_recording && (name == "pause_screen" || name == "multi_pause_controller_screen"))
            s_paused = true;
    }

    void gameOver(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, bool won)
    {
        if (s_replay || !s_recording)
            return;
        const R5900Context saved = *ctx;
        script::run(rdram, ctx, runtime,
                    "{ghc_runlog_finish {gamecfg get mode} {game num_players} {game get_song} "
                    "{game get_difficulty_sym 0} {gamecfg get_track_sym 0} {player0 score} "
                    "{player0 longest_streak} {player0 num_stars} {player0 gems_hit} {player0 gems_passed} " +
                        std::string(won ? "1" : "0") + "}");
        *ctx = saved;
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
#ifndef GHC_PLAYER_BUILD
        if (const char *path = std::getenv("GHC_RUNLOG_REPLAY"))
            s_replay = load(path);
#endif
        script::addCommand("ghc_replaying",
                           [](const script::Call &) { return script::Node{s_replay ? 1u : 0u, script::kInt}; });
        script::addCommand("ghc_runlog_finish", finish);
        EntryHook<PollTag>::install(runtime, addresses.beatMatcherPoll, onPoll);
        EntryHook<DtorTag>::install(runtime, addresses.beatMatcherDtor, onDtor);
    }
}
