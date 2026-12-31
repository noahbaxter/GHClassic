#include "ui/list_scroll.h"

#include "content/setlists.h"
#include "guest.h"
#include "hook.h"
#include "runtime/host_clock.h"
#include "script.h"

#include <algorithm>
#include <chrono>
#include <unordered_map>

namespace gh2::list_scroll
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        constexpr uint32_t kPadDUp = 12u, kPadDDown = 14u; // JoypadButton
        // A screen's ask lasts this long, a few frames at the slowest.
        constexpr auto kAskLasts = std::chrono::milliseconds(150);
        // How long up or down is held before the list speeds up.
        constexpr float kFastAfterSeconds = 2.0f;
        // Then a row every this many frames (at 60 fps): 2 is 30 rows a
        // second, 3 is 20, 4 is 15. The game's own pace is about 7 to 10.
        constexpr int kFastFramesPerRow = 3;

        constexpr auto kFastAfter = std::chrono::milliseconds(static_cast<int>(kFastAfterSeconds * 1000.0f));
        // A repeat goes once its time has passed, checked once a frame: half
        // a frame short of the frames wanted lands on that frame.
        constexpr float kFastMs = (kFastFramesPerRow - 0.5f) * 1000.0f / 60.0f;

        Clock::time_point s_asked;
        // Up or down held, by JoypadRepeat: since when.
        std::unordered_map<uint32_t, Clock::time_point> s_held;

        bool asked(Clock::time_point now) { return now - s_asked <= kAskLasts; }

        struct StartTag;
        void onStart(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t button = GPR_U32(ctx, 5);
            if (button == kPadDUp || button == kPadDDown)
                s_held[GPR_U32(ctx, 4)] = ps2x::host_clock::now();
            else
                s_held.erase(GPR_U32(ctx, 4));
        }

        struct ResetTag;
        void onReset(uint8_t *, R5900Context *ctx, PS2Runtime *) { s_held.erase(GPR_U32(ctx, 4)); }

        struct PollTag;
        void onPoll(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            const auto now = ps2x::host_clock::now();
            const auto held = s_held.find(GPR_U32(ctx, 4));
            if (asked(now) && held != s_held.end() && now - held->second >= kFastAfter)
                ctx->f[13] = std::min(ctx->f[13], kFastMs);
        }

        // A strum held, not just pressed: menus' repeats start later than this.
        constexpr auto kPressLasts = std::chrono::milliseconds(300);
        bool repeating()
        {
            const auto now = ps2x::host_clock::now();
            return !s_held.empty() && std::none_of(s_held.begin(), s_held.end(), [&](const auto &h)
                                                   { return now - h.second < kPressLasts; });
        }

        // A UIList's ListState, and in it.
        constexpr uint32_t kState = 0x150u;
        constexpr uint32_t kCircular = 0x1cu, kProvider = 0x28u, kFirst = 0x40u, kDisplay = 0x44u;
        // ListProvider's vtable entry for IsActive(row): this's offset, then
        // the function.
        constexpr uint32_t kIsActive = 0x38u;

        const Addresses *s_addresses = nullptr;
        PS2Runtime::RecompiledFunction s_scroll = nullptr;

        // UIList::Scroll(int by). A strum that moved nothing is at an end
        // with no row to pick past it: on to the first from the other, told
        // to the screen as a scroll is. The credits' own scrolling is let be.
        void scroll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t list = GPR_U32(ctx, 4), state = list + kState;
            const bool down = static_cast<int32_t>(GPR_U32(ctx, 5)) > 0;
            const bool strum = GPR_U32(ctx, 31) == s_addresses->uiListStrumReturn;
            const auto at = [&]
            { return load<int32_t>(rdram, state + kFirst) + load<int32_t>(rdram, state + kDisplay); };
            const int before = at();
            callOriginal(rdram, ctx, runtime, s_addresses->uiListScroll, s_scroll);
            const uint32_t provider = load<uint32_t>(rdram, state + kProvider);
            if (!strum || at() != before || load<uint32_t>(rdram, state + kCircular) != 0u || provider == 0u ||
                repeating())
                return;

            const uint32_t returnTo = GPR_U32(ctx, 31), sp = GPR_U32(ctx, 29);
            const auto call = [&](uint32_t function, std::initializer_list<uint32_t> args)
            { return static_cast<uint32_t>(runtime->callGuestFunction(rdram, ctx, function, args)); };
            const int rows = static_cast<int>(call(s_addresses->listStateNumShowing, {state}));
            const uint32_t entry = load<uint32_t>(rdram, provider) + kIsActive;
            const uint32_t self = provider + load<int16_t>(rdram, entry);
            const auto usable = [&](int row)
            {
                return call(load<uint32_t>(rdram, entry + 4u),
                            {self, call(s_addresses->listStateShowing2Data, {state, static_cast<uint32_t>(row)})}) != 0u;
            };
            int to = down ? 0 : rows - 1;
            while (to >= 0 && to < rows && !usable(to))
                to += down ? 1 : -1;
            const bool moved = setlists::round(self, down);
            if (moved || (to >= 0 && to < rows && to != before))
            {
                if (!moved)
                    call(s_addresses->uiListSetSelected, {list, static_cast<uint32_t>(to)});
                SET_GPR_U32(ctx, 29, sp - 0x20u);
                call(s_addresses->uiListOnScrolled, {sp - 0x10u, list, 0u});
                SET_GPR_U32(ctx, 29, sp);
            }
            SET_GPR_U32(ctx, 31, returnTo);
            leave(ctx);
        }

        // {list_scroll_fast}: this frame's screen scrolls fast. TRUE while
        // up or down has been held there long enough to speed up, for what
        // a row's move shows to wait until it slows.
        script::Node fast(const script::Call &)
        {
            const auto now = ps2x::host_clock::now();
            const bool rushing = asked(now) && std::any_of(s_held.begin(), s_held.end(), [&](const auto &h)
                                                           { return now - h.second >= kFastAfter; });
            s_asked = now;
            return {rushing ? 1u : 0u, script::kInt};
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        script::addCommand("list_scroll_fast", fast);
        replaceKeeping(runtime, addresses.uiListScroll, scroll, s_scroll);
        EntryHook<StartTag>::install(runtime, addresses.joypadRepeatStart, onStart);
        EntryHook<ResetTag>::install(runtime, addresses.joypadRepeatReset, onReset);
        EntryHook<PollTag>::install(runtime, addresses.joypadRepeatPoll, onPoll);
    }
}
