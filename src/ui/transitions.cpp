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

        struct EnterTag;
        void onEnter(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            s_other = GPR_U32(ctx, 5);
        }

        // Exit comes first in a change, before the next screen's Enter, and
        // both turn the way the flag says.
        struct ExitTag;
        void onExit(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            s_other = GPR_U32(ctx, 5);
            if (s_other == 0u)
                return;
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
            if (!still(nameOf(rdram, screen), nameOf(rdram, s_other)))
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
        script::addCommand("ghc_turn_out", turnOut);
    }
}
