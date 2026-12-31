#include "ui/typed_name.h"

#include "custom/text.h"
#include "guest.h"
#include "host/text_entry.h"
#include "script.h"

#include <cctype>
#include <deque>
#include <iostream>
#include <string>
#include <utility>

namespace gh2
{
    namespace
    {
        namespace text_entry = host::text_entry;

        // What GH2's own entry has for a band's name (ui_objects.dta).
        constexpr size_t kMost = 20u;
        const std::string kLetters = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789!'. ";

        // BandTextEntry's UpdateEntryPosition(float), moving the letter being
        // picked and its arrows on by what its text grew from that width, and
        // the RndText of what is entered, with MaxLineWidth and SetText.
        constexpr uint32_t kUpdateEntryPosition = 0x299030u, kEntered = 0x148u;
        constexpr uint32_t kObject = 0x1c0u; // its Hmx::Object, the virtual base script finds
        constexpr uint32_t kMaxLineWidth = 0x1dc328u, kSetText = 0x1dbb70u;

        std::deque<text_entry::Typed> s_typed;
        std::string s_name;

        // `name` with what was typed: whether that is another, the name was
        // finished or left, or nothing was.
        const char *poll(const std::string &name)
        {
            using Key = text_entry::Key;
            for (text_entry::Typed &typed : text_entry::take())
                s_typed.push_back(std::move(typed));
            s_name = name;
            while (!s_typed.empty())
            {
                const text_entry::Typed typed = s_typed.front();
                const bool text = typed.key == Key::kText || typed.key == Key::kBackspace;
                // Saves keep no spaces at either end.
                if (typed.key == Key::kEnter)
                    s_name.erase(s_name.find_last_not_of(' ') + 1u);
                if (!text && s_name != name)
                    break;
                s_typed.pop_front();
                if (!text)
                    return typed.key == Key::kEscape ? "cancel" : "done";
                if (typed.key == Key::kBackspace && !s_name.empty())
                    s_name.pop_back();
                for (const char c : custom::plain(typed.text))
                    if (const char upper = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
                        s_name.size() < kMost && kLetters.find(upper) != std::string::npos && !(c == ' ' && s_name.empty()))
                        s_name += upper;
            }
            return s_name != name ? "text" : "none";
        }

        // The name in the entry `ten`, whose own set_text takes the text before
        // for empty and misplaces the letter being picked.
        void put(const script::Call &call, uint32_t ten)
        {
            const uint32_t entered = load<uint32_t>(call.rdram, ten + kEntered);
            call.runtime->callGuestFunction(call.rdram, call.ctx, kMaxLineWidth, {entered});
            const float before = call.ctx->f[0];
            call.runtime->callGuestFunction(call.rdram, call.ctx, kSetText, {entered, call.word(s_name).value});
            call.ctx->f[12] = before;
            call.runtime->callGuestFunction(call.rdram, call.ctx, kUpdateEntryPosition, {ten});
        }

        // {typed_name open}, {typed_name shut}, {typed_name poll <name>}
        // (text, done, cancel or none), its {typed_name length}, and
        // {typed_name put <entry>}.
        script::Node command(const script::Call &call)
        {
            const std::string op = call.symbol(1);
            if (op == "open")
            {
                s_typed.clear();
                text_entry::start();
            }
            else if (op == "shut")
                text_entry::stop();
            else if (op == "poll")
                return call.word(poll(call.text(2)));
            else if (op == "put")
                put(call, call.object(2) - kObject);
            else if (op == "length")
                return {static_cast<uint32_t>(s_name.size()), script::kInt};
            else
                std::cerr << "[typed_name] usage: {typed_name open|shut|length}, {typed_name poll <name>}, {typed_name put <entry>}" << std::endl;
            return {};
        }
    }

    void installTypedName()
    {
        script::addCommand("typed_name", command);
    }
}
