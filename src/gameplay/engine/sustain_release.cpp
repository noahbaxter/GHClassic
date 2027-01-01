// sustain_release_ms: a sustain let go this close to its end leaves the
// track heard, as one held to its end does. Scoring takes its own sink
// (Player::ReleaseGem, retail 0x111810) and is as retail's.
//
// miss_mute: whether a miss or sustain let go early cuts the track. off,
// never; stems, not a custom song without the part's own, whose track is
// the whole song; on, always, as retail. The game mutes it through
// MasterAudio::MuteTrack from a miss (DontPlay), a release (ReleaseGem) and
// each gem coming while the player is not hitting (SeeGem, IsSucceeding);
// MuteAllTracks, at a song's start, mutes as ever.
// {miss_mute} is its word, {miss_mute next} the next one (Audio Settings).

#include "gameplay/engine/sustain_release.h"

#include "guest.h"
#include "hook.h"
#include "script.h"
#include "settings/settings.h"

namespace gh2
{
    namespace
    {
        const Addresses *s_addresses = nullptr;
        PS2Runtime::RecompiledFunction s_muteTrack = nullptr;
        bool (*s_wholeMix)(const std::string &song) = nullptr;

        struct ReleaseGemTag;

        // MasterAudio::ReleaseGem(track, player, gem, ms left), retail
        // 0x239ec8: mutes the track when any is left (0x239f40).
        void onReleaseGem(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const float left = ctx->f[12];
            if (left > 0.0f && left <= static_cast<float>(settings::get(settings::kSustainReleaseMs)))
                ctx->f[12] = 0.0f;
        }

        // Where callGuestFunction returns to: the one host caller,
        // track_start.cpp's MuteAllTracks in place of the game's.
        constexpr uint32_t kFromMuteAll = 0xfffffff0u;

        bool missMutes(uint8_t *rdram)
        {
            const int mode = settings::get(settings::kMissMute);
            if (mode != settings::kMissMuteStems)
                return mode == settings::kMissMuteOn;
            constexpr uint32_t kSong = 0x268u; // GameConfig's, a Symbol
            const uint32_t song = load<uint32_t>(rdram, load<uint32_t>(rdram, s_addresses->theGameConfig) + kSong);
            return song == 0u || !s_wholeMix || !s_wholeMix(reinterpret_cast<const char *>(getMemPtr(rdram, song)));
        }

        void muteTrack(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (GPR_U32(ctx, 31) != kFromMuteAll && !missMutes(rdram))
            {
                ctx->pc = GPR_U32(ctx, 31);
                return;
            }
            s_muteTrack(rdram, ctx, runtime);
        }
    }

    void setWholeMix(bool (*wholeMix)(const std::string &song)) { s_wholeMix = wholeMix; }

    void installSustainRelease(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        EntryHook<ReleaseGemTag>::install(runtime, addresses.masterAudioReleaseGem, onReleaseGem);
        replaceKeeping(runtime, addresses.muteTrack, &muteTrack, s_muteTrack);
        script::addCommand("miss_mute", [](const script::Call &call) -> script::Node
                           {
                               constexpr const char *kWords[] = {"OFF", "STEMS", "ON"};
                               if (call.size() > 1)
                                   settings::set(settings::kMissMute, (settings::get(settings::kMissMute) + 1) % 3);
                               return call.word(kWords[settings::get(settings::kMissMute)]);
                           });
    }
}
