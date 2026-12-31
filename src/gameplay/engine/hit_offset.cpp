#include "gameplay/engine/hit_offset.h"

#include "guest/beatmatch.h"
#include "hook.h"
#include "ps2_runtime_macros.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <mutex>

namespace gh2::hit_offset
{
    namespace
    {
        constexpr int kPlayers = 2;

        struct Track
        {
            uint32_t gems = 0;  // the gem list hit last, a new one a new song
            int32_t last = -1;  // the gem hit last, a lower one a restart
            std::vector<float> offsets;
        };
        Track s_tracks[kPlayers];
        std::mutex s_mutex;

        // TrackWatcherImpl::HitGem(float ms, int gem, bool).
        struct HitTag;
        void onHit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const guest::TrackWatcherImpl watcher(rdram, GPR_U32(ctx, 4));
            const int32_t gem = static_cast<int32_t>(GPR_U32(ctx, 5));
            const int player = watcher.player();
            if (player < 0 || player >= kPlayers || (isPlayed && !isPlayed(watcher.gems()[gem].tick())))
                return;
            const float offset = ctx->f[12] - watcher.gems()[gem].ms();
            {
                std::lock_guard lock(s_mutex);
                Track &t = s_tracks[player];
                const uint32_t gems = watcher.gems().address;
                if (gems != t.gems || gem <= t.last)
                    t.offsets.clear();
                t.gems = gems;
                t.last = gem;
                t.offsets.push_back(offset);
            }
            if (onOffset)
                onOffset(player, offset);
        }
    }

    std::vector<float> offsets(int player)
    {
        std::lock_guard lock(s_mutex);
        return player >= 0 && player < kPlayers ? s_tracks[player].offsets : std::vector<float>{};
    }

    void report()
    {
        for (int p = 0; p < kPlayers; ++p)
        {
            std::vector<float> o = offsets(p);
            if (o.empty())
                continue;
            double sum = 0.0, squares = 0.0;
            for (float x : o)
                sum += x;
            const double mean = sum / o.size();
            for (float x : o)
                squares += (x - mean) * (x - mean);
            const auto early = std::count_if(o.begin(), o.end(), [](float x) { return x < 0.0f; });
            std::nth_element(o.begin(), o.begin() + o.size() / 2, o.end());
            char line[200];
            std::snprintf(line, sizeof line,
                          "[hits] P%d %zu hits, offset mean %+.2f median %+.2f sd %.2f ms, %ld early %ld late", p + 1,
                          o.size(), mean, o[o.size() / 2], std::sqrt(squares / o.size()), static_cast<long>(early),
                          static_cast<long>(o.size() - early));
            std::cerr << line << std::endl;
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        EntryHook<HitTag>::install(runtime, addresses.trackWatcherHitGem, onHit);
    }
}
