#include "host/text_entry.h"

#include <SDL3/SDL.h>

#include <atomic>
#include <mutex>
#include <utility>

namespace gh2::host::text_entry
{
    namespace
    {
        std::atomic<bool> s_on{false};
        // Turned off with keys still down: Enter, held a moment more, would
        // pick the song under the box.
        std::atomic<bool> s_letGo{false};
        bool s_started = false; // SDL's, on the main thread
        std::mutex s_mutex;
        std::vector<Typed> s_typed;

        bool arrow(int scancode) { return scancode == SDL_SCANCODE_UP || scancode == SDL_SCANCODE_DOWN; }
    }

    void start()
    {
        const std::lock_guard lock(s_mutex);
        s_typed.clear();
        s_on = true;
    }

    void stop()
    {
        if (s_on.exchange(false))
            s_letGo = true;
    }

    std::vector<Typed> take()
    {
        const std::lock_guard lock(s_mutex);
        return std::exchange(s_typed, {});
    }

    void type(Typed typed)
    {
        const std::lock_guard lock(s_mutex);
        s_typed.push_back(std::move(typed));
    }

    void follow(SDL_Window *window)
    {
        if (!window || s_on == s_started)
            return;
        s_started = s_on;
        if (s_started)
            SDL_StartTextInput(window);
        else
            SDL_StopTextInput(window);
    }

    bool event(const SDL_Event &event)
    {
        if (!s_on)
            return false;
        if (event.type == SDL_EVENT_TEXT_INPUT)
        {
            type({Key::kText, event.text.text});
            return true;
        }
        if (event.type != SDL_EVENT_KEY_DOWN || (event.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL)))
            return false;
        switch (event.key.key)
        {
        case SDLK_BACKSPACE:
            type({Key::kBackspace, ""});
            break;
        case SDLK_TAB:
            if (!event.key.repeat)
                type({Key::kTab, ""});
            break;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
            if (!event.key.repeat)
                type({Key::kEnter, ""});
            break;
        case SDLK_ESCAPE:
            if (!event.key.repeat)
                type({Key::kEscape, ""});
            break;
        default:
            break;
        }
        // F11 is fullscreen still.
        return !arrow(event.key.scancode) && !(event.key.key >= SDLK_F1 && event.key.key <= SDLK_F12);
    }

    bool quieting() { return s_on || s_letGo; }

    void quiet(bool *keys)
    {
        bool held = false;
        for (int k = 0; k < SDL_SCANCODE_COUNT; ++k)
            if (keys[k] && !arrow(k))
            {
                held = true;
                keys[k] = false;
            }
        if (!held && !s_on)
            s_letGo = false;
    }
}
