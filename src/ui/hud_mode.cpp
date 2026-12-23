#include "ui/hud_mode.h"

#include "hook.h"
#include "save/profiles.h"
#include "script.h"
#include "settings/settings.h"

#include "ps2_runtime_macros.h"

#include <algorithm>

namespace gh2::hud_mode
{
    namespace
    {
        constexpr int kSeats = 2;
        int s_players = 1; // the last song's

        bool allMinimal()
        {
            for (int seat = 0; seat < s_players; ++seat)
                if (of(seat) != kMinimal)
                    return false;
            return true;
        }

        // Up as a song's HUD enters, and again as a page changes a mode: the
        // panel away for minimal, and each extended part as it now is.
        constexpr const char kDta[] = R"dta(
{func ghc_hud_apply
   {hud set_showing {! {ghc_hud minimal}}}
   {ghc_judgements refresh}
   {song_progress_show {ghc_song_progress_meters}}
   {streak_counter_room}
   {if {!= {ghc_hud mode 0} 2} {streak_counter 1 0 FALSE}}
}
{func ghc_hud_enter
   {ghc_hud players {game num_players}}
   {hud set_showing {! {ghc_hud minimal}}}
}
)dta";

        // {ghc_hud mode <seat>}, {ghc_hud ms <seat>}, {ghc_hud extended},
        // {ghc_hud minimal}, {ghc_hud players <n>}.
        script::Node command(const script::Call &call)
        {
            const std::string op = call.symbol(1);
            const auto number = [](int n) { return script::Node{static_cast<uint32_t>(n), script::kInt}; };
            const int seat = call.size() > 2 ? std::clamp(static_cast<int>(call.number(2)), 0, kSeats - 1) : 0;
            if (op == "mode")
                return number(of(seat));
            if (op == "ms")
                return number(ms(seat) ? 1 : 0);
            if (op == "extended")
                return number(anyExtended() ? 1 : 0);
            if (op == "minimal")
                return number(allMinimal() ? 1 : 0);
            if (op == "players" && call.size() > 2)
                s_players = std::clamp(static_cast<int>(call.number(2)), 1, kSeats);
            return {};
        }

        struct EnterTag;
        void onHudEnter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const EntryArgs args(ctx);
            script::run(rdram, ctx, runtime, "{ghc_hud_enter}");
            args.restore(ctx);
        }

        // Minimal holds: other screens put the HUD back up as they close.
        struct PollTag;
        void onHudPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (!allMinimal())
                return;
            const EntryArgs args(ctx);
            script::runKept(rdram, ctx, runtime, "{hud set_showing FALSE}");
            args.restore(ctx);
        }
    }

    int of(int seat)
    {
        return save::seatPref(seat, "hud").value_or(settings::get(settings::kHud));
    }

    bool anyExtended()
    {
        for (int seat = 0; seat < s_players; ++seat)
            if (of(seat) == kExtended)
                return true;
        return false;
    }

    bool ms(int seat)
    {
        return save::seatPref(seat, "judgement_ms").value_or(settings::get(settings::kJudgementMs)) != 0;
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        script::runWhenUiReady(kDta);
        script::addCommand("ghc_hud", command);
        EntryHook<EnterTag>::install(runtime, addresses.hudPanelEnter, onHudEnter);
        EntryHook<PollTag>::install(runtime, addresses.hudPanelPoll, onHudPoll);
    }
}
