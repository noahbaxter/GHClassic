#pragma once

// The keyboard typing text, for the song search (custom/search.h) and names
// (ui/typed_name.h): while it is on, what is typed goes in a queue for the screen, and the keys
// play no controller but the arrows, until each is let go again after.
// Callable from any thread but where it says.

#include <string>
#include <vector>

struct SDL_Window;
union SDL_Event;

namespace gh2::host::text_entry
{
    enum class Key
    {
        kText, // Typed::text, UTF-8
        kBackspace,
        kTab,
        kEnter,
        kEscape,
    };
    struct Typed
    {
        Key key;
        std::string text;
    };

    void start();
    void stop();
    // What was typed since last taken, in order.
    std::vector<Typed> take();
    // A scenario's typing.
    void type(Typed typed);

    // The main thread's: SDL's text input for that window (none in a hidden
    // run) turned on and off as asked, each event, TRUE if it was taken, and
    // the keys held, those that are typing let go.
    void follow(SDL_Window *window);
    bool event(const SDL_Event &event);
    void quiet(bool *keys);
    // Whether quiet would let any go.
    bool quieting();
}
