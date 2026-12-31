#include "ui/typed_name.h"

#include "custom/text.h"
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

        // {typed_name open}, {typed_name shut}, {typed_name poll <name>}
        // (text, done, cancel or none), {typed_name text} and its {typed_name length}.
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
            else if (op == "text")
                return call.word(s_name);
            else if (op == "length")
                return {static_cast<uint32_t>(s_name.size()), script::kInt};
            else
                std::cerr << "[typed_name] usage: {typed_name open|shut|text|length},{typed_name poll <name>}" << std::endl;
            return {};
        }
    }

    void installTypedName()
    {
        script::addCommand("typed_name", command);
    }
}
