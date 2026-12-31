#include "ui/transitions.h"

#include "guest.h"
#include "hook.h"
#include "milo/layout.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "script.h"

#include <algorithm>
#include <string>
#include <vector>

namespace gh2::transitions
{
    namespace
    {
        // kStill and kSameRoom, config/menus.toml's [transitions].
#include "menu_rules.inc"

        // GHScreen's: whether its Enter and Exit turn the camera, as
        // CheckAnimateTransition sets it.
        constexpr uint32_t kAnimate = 0x4cu;
        // UITrigger's: block_transition, and the UI second its animation ends
        // (Trigger, 0x21b3b8: its frames over 30 a second from the trigger).
        constexpr uint32_t kBlocks = 0x150u;
        constexpr uint32_t kBlockEnd = 0x154u;

        const Addresses *s_addresses = nullptr;
        // The screen the one entering came from, or the one exiting goes to.
        uint32_t s_other = 0u;
        // The way that led to the screen now, by name, it last: a change
        // into one of these is back, and drops the rest after it.
        std::vector<std::string> s_trail;

        std::string nameOf(uint8_t *rdram, uint32_t object)
        {
            const uint32_t text = object != 0u ? load<uint32_t>(rdram, object + milo::object::kName) : 0u;
            return text != 0u ? reinterpret_cast<const char *>(getMemPtr(rdram, text)) : "";
        }

        bool still(const std::string &screen, const std::string &other)
        {
            for (const char *name : kStill)
                if (screen == name)
                    return true;
            for (const auto &room : kSameRoom)
                if ((screen == room[0] && other == room[1]) || (screen == room[1] && other == room[0]))
                    return true;
            return false;
        }

        // GHScreen's: its turn's animation, 0 once done.
        constexpr uint32_t kTurn = 0x5cu;

        // A screen pushed over another and left for a third: popped it goes
        // to none, which never turns, and the one under it turned away bare.
        // {ghc_turn_over <pushed> <under>} has the pushed one turn away in
        // its place, the two drawn together, and, back at the one under, turn
        // in as it is pushed again; 0 calls it off. The one under stays out
        // of sight from the end of the one turn to the start of the other,
        // the camera being back in place by then.
        enum class Over
        {
            None,
            Leaving,
            Away,
            Returning,
        };
        Over s_over = Over::None;
        uint32_t s_pushed = 0u;
        uint32_t s_under = 0u;

        script::Node turnOver(const script::Call &call)
        {
            s_pushed = call.object(1);
            s_under = s_pushed != 0u ? call.object(2) : 0u;
            // One that never turns is left as it is.
            const bool turns = s_under != 0u && load<uint32_t>(call.rdram, s_under + kAnimate) != 0u;
            s_over = turns ? Over::Leaving : Over::None;
            return {};
        }

        struct EnterTag;
        void onEnter(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t screen = GPR_U32(ctx, 4);
            s_other = GPR_U32(ctx, 5);
            if (s_over == Over::Away && screen == s_under)
                s_over = Over::Returning;
            else if (s_over == Over::Leaving)
                s_over = Over::Away;
            else if (s_over == Over::Returning)
            {
                // Its turn again from here on (check held it).
                store<uint32_t>(rdram, s_under + kAnimate, 1u);
                if (screen != s_pushed)
                    s_over = Over::None;
            }
        }

        // The players' row's panel, on the screen being drawn (drawPanel).
        uint32_t s_row = 0u;

        struct DrawTag;
        bool draw(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            s_row = 0u;
            const bool hidden = GPR_U32(ctx, 4) == s_under &&
                                (s_over == Over::Returning ||
                                 (s_over == Over::Leaving && load<uint32_t>(rdram, s_pushed + kAnimate) != 0u &&
                                  load<uint32_t>(rdram, s_pushed + kTurn) == 0u));
            if (hidden)
                leave(ctx);
            return hidden;
        }

        // The players' row (players.dta) stands still as the help bar does,
        // so it is drawn with it and not in its panel's turn: gone while one
        // screen gives way to another, then back over the fade. A panel's
        // first word is its Hmx::Object.
        bool s_drawingRow = false;
        struct PanelDrawTag;
        bool drawPanel(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t panel = GPR_U32(ctx, 4);
            if (s_drawingRow || nameOf(rdram, load<uint32_t>(rdram, panel)) != "ghc_players_panel")
                return false;
            s_row = panel;
            leave(ctx);
            return true;
        }

        PS2Runtime::RecompiledFunction s_drawHelpBar = nullptr;
        void drawHelpBar(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            callOriginal(rdram, ctx, runtime, s_addresses->helpBarDrawHelpBar, s_drawHelpBar);
            if (s_row != 0u && load<uint32_t>(rdram, s_addresses->uiChanging) == 0u)
            {
                const R5900Context saved = *ctx;
                s_drawingRow = true;
                runtime->callGuestFunction(rdram, ctx, s_addresses->ghPanelDraw, {s_row});
                s_drawingRow = false;
                *ctx = saved;
            }
            s_row = 0u;
        }

        // Exit comes first in a change, before the next screen's Enter, and
        // both turn the way the flag says.
        struct ExitTag;
        void onExit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            s_other = GPR_U32(ctx, 5);
            if (s_other == 0u)
            {
                const uint32_t screen = GPR_U32(ctx, 4);
                if (s_over == Over::Leaving && screen == s_pushed)
                {
                    store<uint32_t>(rdram, screen + kAnimate, 1u);
                    store<uint32_t>(rdram, s_addresses->ghScreenForwards, 1u);
                    const R5900Context saved = *ctx;
                    runtime->callGuestFunction(rdram, ctx, s_addresses->ghScreenAnimateTransition, {screen, 0u});
                    *ctx = saved;
                }
                return;
            }
            const std::string from = nameOf(rdram, GPR_U32(ctx, 4));
            const std::string to = nameOf(rdram, s_other);
            if (s_trail.empty() || s_trail.back() != from)
                s_trail.push_back(from);
            const auto at = std::find(s_trail.begin(), s_trail.end(), to);
            const bool back = at != s_trail.end();
            if (back)
                s_trail.erase(at + 1, s_trail.end());
            else
                s_trail.push_back(to);
            store<uint32_t>(rdram, s_addresses->ghScreenForwards, back ? 0u : 1u);
        }

        // A screen still for this change does not turn, whatever its own
        // animate_transition says; the rest read theirs.
        struct CheckTag;
        bool check(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t screen = GPR_U32(ctx, 4);
            if (s_over == Over::Returning && screen == s_pushed)
            {
                s_over = Over::None;
                store<uint32_t>(rdram, screen + kAnimate, 1u);
                leave(ctx);
                return true;
            }
            const bool held = screen == s_under && (s_over == Over::Leaving || s_over == Over::Returning);
            if (!held && !still(nameOf(rdram, screen), nameOf(rdram, s_other)))
                return false;
            store<uint32_t>(rdram, screen + kAnimate, 0u);
            leave(ctx);
            return true;
        }

        // {ghc_turn_out <screen>}: a screen turned out again, from where its
        // Exit began. GamePanel::Exit (0x106d50) clears every task
        // (TaskMgr::ClearTasks), the turn among them, which GHScreen's Exit
        // had begun before its panels': its fade alone was left.
        script::Node turnOut(const script::Call &call)
        {
            const uint32_t screen = call.object(1);
            if (screen != 0u && load<uint32_t>(call.rdram, screen + kAnimate) != 0u)
                call.runtime->callGuestFunction(call.rdram, call.ctx, s_addresses->ghScreenAnimateTransition, {screen, 0u});
            return {};
        }

        // UITrigger::IsBlocking: what PanelDir::Entering and Exiting
        // (0x210720, 0x2107a0) ask of each component, holding a screen and
        // its input while one's animation plays, the store's grate 1.2 s.
        // The animation plays on; only the hold goes.
        struct BlockingTag;
        void onIsBlocking(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            const uint32_t trigger = GPR_U32(ctx, 4);
            if (load<uint32_t>(rdram, trigger + kBlocks) != 0u)
                store<float>(rdram, trigger + kBlockEnd, 0.0f);
        }

        // UIComponent::SendSelect: a press its screen leaves unhandled puts
        // the component in kSelecting for the UI's select_frames polls (GH2's
        // 10, a third of a second; ui/gen/ui_objects.dta, read once by
        // UIComponent::Init into 0x473228), every press on its panel lost
        // till Poll (0x20d550) counts it down and sends the select. One poll
        // here: the next press is taken at once. Not 0, which Poll never
        // counts down from.
        struct SelectTag;
        void onSendSelect(uint8_t *rdram, R5900Context *, PS2Runtime *)
        {
            store<uint32_t>(rdram, s_addresses->uiSelectFrames, 1u);
        }
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        s_addresses = &addresses;
        EntryHook<EnterTag>::install(runtime, addresses.ghScreenEnter, onEnter);
        EntryHook<ExitTag>::install(runtime, addresses.ghScreenExit, onExit);
        Override<CheckTag>::install(runtime, addresses.ghScreenCheckAnimateTransition, check);
        EntryHook<BlockingTag>::install(runtime, addresses.uiTriggerIsBlocking, onIsBlocking);
        EntryHook<SelectTag>::install(runtime, addresses.uiComponentSendSelect, onSendSelect);
        Override<DrawTag>::install(runtime, addresses.ghScreenDraw, draw);
        Override<PanelDrawTag>::install(runtime, addresses.ghPanelDraw, drawPanel);
        replaceKeeping(runtime, addresses.helpBarDrawHelpBar, &drawHelpBar, s_drawHelpBar);
        script::addCommand("ghc_turn_out", turnOut);
        script::addCommand("ghc_turn_over", turnOver);
    }
}
