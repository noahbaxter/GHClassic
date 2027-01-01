#include "custom/search.h"

#include "custom/songs.h"
#include "custom/text.h"
#include "host/text_entry.h"
#include "script.h"

#include <deque>
#include <iostream>
#include <string>

namespace gh2::custom
{
    namespace
    {
        namespace text_entry = host::text_entry;

        constexpr const char *kFields[] = {"TITLE", "ARTIST", "ALBUM"};
        constexpr size_t kMost = 32u; // characters typed, what the box holds
        Field s_field = Field::Title;
        std::string s_text; // Latin-1, as the fonts draw
        bool s_any = false; // songs matched the last look, else the list is the one before
        std::deque<text_entry::Typed> s_typed;

        // The list as the text has it, TRUE if that is another.
        bool look()
        {
            const Snapshot was = catalog().now();
            s_any = catalog().search(s_field, s_text) != 0u;
            return catalog().now() != was;
        }

        // As listed: copies of a chart once, INSTRUMENT's songs alone.
        std::string found()
        {
            const size_t count = s_any ? catalog().now()->size() : 0u;
            return s_text.empty() ? "" : count == 0u ? "NO SONGS" : std::to_string(count) + (count == 1u ? " SONG" : " SONGS");
        }

        const char *poll()
        {
            for (text_entry::Typed &typed : text_entry::take())
                s_typed.push_back(std::move(typed));
            bool edited = false;
            while (!s_typed.empty())
            {
                using Key = text_entry::Key;
                const text_entry::Typed typed = s_typed.front();
                if (typed.key == Key::kEnter || typed.key == Key::kEscape)
                {
                    if (edited)
                        break;
                    s_typed.pop_front();
                    return typed.key == Key::kEnter ? "done" : "cancel";
                }
                s_typed.pop_front();
                edited = true;
                if (typed.key == Key::kText)
                    s_text = (s_text + plain(typed.text)).substr(0, kMost);
                else if (typed.key == Key::kBackspace && !s_text.empty())
                    s_text.pop_back();
                else if (typed.key == Key::kTab)
                    s_field = static_cast<Field>((static_cast<int>(s_field) + 1) % 3);
            }
            return !edited ? "none" : look() ? "list" : "text";
        }

        script::Node searchCommand(const script::Call &call)
        {
            const std::string op = call.symbol(1);
            const auto flag = [](bool on) -> script::Node { return {on ? 1u : 0u, script::kInt}; };
            if (op == "open")
            {
                s_typed.clear();
                look();
                text_entry::start();
            }
            else if (op == "shut")
                text_entry::stop();
            else if (op == "clear")
            {
                const bool had = !s_text.empty();
                s_text.clear();
                look();
                return flag(had);
            }
            else if (op == "poll")
                return call.word(poll());
            else if (op == "field")
                return call.word(kFields[static_cast<int>(s_field)]);
            else if (op == "text")
                return call.word(s_text);
            else if (op == "line")
                return call.word(std::string(kFields[static_cast<int>(s_field)]) + ": " + s_text);
            else if (op == "found")
                return call.word(found());
            else if (op == "on")
                return flag(!s_text.empty());
            else if (op == "type")
                text_entry::type({text_entry::Key::kText, call.text(2)});
            else if (op == "key")
            {
                const std::string key = call.symbol(2);
                text_entry::type({key == "tab"     ? text_entry::Key::kTab
                                  : key == "enter" ? text_entry::Key::kEnter
                                  : key == "escape" ? text_entry::Key::kEscape
                                                    : text_entry::Key::kBackspace,
                                  ""});
            }
            else
                std::cerr << "[search] usage: {search_box open|shut|clear|poll|field|text|line|found|on}, "
                          << "{search_box type <text>}, {search_box key <name>}" << std::endl;
            return {};
        }
    }

    void installSearch()
    {
        script::addCommand("search_box", searchCommand);
    }
}
