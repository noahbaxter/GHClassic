#include "online/discord_status.h"

#include "host/song_log.h"
#include "online/discord_ipc.h"
#include "script.h"
#include "settings/settings.h"

#include "ps2_runtime.h"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <mutex>
#include <thread>

namespace gh2::discord_status
{
    namespace
    {
        // The Discord application players sign in to for the leaderboards.
        constexpr const char *kApplication = "1577600275286597762";
        // Fetched by Discord, not the game.
        constexpr const char *kLogo = "https://raw.githubusercontent.com/noahbaxter/GHClassic/main/assets/icon.png";
        constexpr const char *kGet = "https://github.com/noahbaxter/GHClassic/releases/latest";
        constexpr auto kLook = std::chrono::seconds(15); // for a Discord not running yet
        constexpr auto kTick = std::chrono::milliseconds(500);
        constexpr auto kBetween = std::chrono::seconds(4); // Discord takes 5 changes in 20 s
        constexpr size_t kMost = 120u;                     // and 128 characters a line

        struct Playing
        {
            std::string line, under; // under may be empty
            bool operator==(const Playing &) const = default;
        };
        constexpr const char *kMenus = "In the menus";

        std::mutex s_mutex;
        // Never destroyed: the thread outlives an exit()'s static destructors.
        Playing &current()
        {
            static Playing &now = *new Playing{kMenus, ""};
            return now;
        }

        void set(Playing now)
        {
            const std::lock_guard lock(s_mutex);
            current() = std::move(now);
        }

        std::string activity(const Playing &now, std::time_t since)
        {
            using online::jsonString;
            std::string json = "{\"details\":" + jsonString(now.line);
            if (!now.under.empty())
                json += ",\"state\":" + jsonString(now.under);
            return json + ",\"timestamps\":{\"start\":" + std::to_string(since) + "},\"assets\":{\"large_image\":\"" + kLogo +
                   "\",\"large_text\":\"Guitar Hero Classic\"},\"buttons\":[{\"label\":\"Get it on GitHub\",\"url\":\"" + kGet + "\"}]}";
        }

        void run()
        {
            using Clock = std::chrono::steady_clock;
            const std::time_t since = std::time(nullptr);
            online::DiscordIpc discord;
            Playing shown;
            Clock::time_point look{}, last{};
            for (;; std::this_thread::sleep_for(kTick))
            {
                const Clock::time_point now = Clock::now();
                if (!settings::get(settings::kDiscordStatus))
                {
                    discord.close();
                    look = {};
                    continue;
                }
                if (!discord.poll())
                {
                    shown = {};
                    if (look != Clock::time_point{} && now - look < kLook)
                        continue;
                    look = now;
                    discord.open(kApplication);
                    continue;
                }
                Playing next;
                {
                    const std::lock_guard lock(s_mutex);
                    next = current();
                }
                if (!discord.ready() || next == shown || (last != Clock::time_point{} && now - last < kBetween))
                    continue;
                if (discord.show(activity(next, since)))
                {
                    if (shown == Playing{})
                        std::cerr << "[discord] status on" << std::endl;
                    shown = std::move(next);
                    last = now;
                }
            }
        }

        // {ghc_discord_song <title> <artist> <difficulty> <practice>}
        script::Node songCommand(const script::Call &call)
        {
            Playing song{call.text(1).substr(0u, kMost), call.text(2).substr(0u, kMost - 20u)};
            if (song.line.size() < 2u) // fewer than it takes
                song.line = "\"" + song.line + "\"";
            std::string how = call.number(4) != 0.0f ? "practice" : call.text(3);
            if (!how.empty())
                how[0] = static_cast<char>(how[0] >= 'a' && how[0] <= 'z' ? how[0] - 'a' + 'A' : how[0]);
            song.under += (song.under.empty() || how.empty() ? "" : ", ") + how;
            set(std::move(song));
            return {};
        }
    }

    void install()
    {
        script::addCommand("ghc_discord_song", songCommand);
    }

    void start(bool hidden)
    {
        if (!hidden || std::getenv("GHC_DISCORD_STATUS"))
            std::thread(run).detach();
    }

    void screen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, const std::string &name)
    {
        if (song_log::playedOn(name))
        {
            const R5900Context saved = *ctx;
            script::run(rdram, ctx, runtime,
                        "{ghc_discord_song {game get_song_text} {game get_song_artist_text} "
                        "{game get_difficulty_sym 0} {== {gamecfg get mode} practice}}");
            *ctx = saved;
        }
        else if (!song_log::inSong(name))
            set({kMenus, ""});
    }
}
