#pragma once

#include <SDL3/SDL.h>

// Where the player left the window and its size, for the next launch: in the
// cache folder, as windowed, whether or not it was last fullscreen.
namespace gh2::host::window_place
{
    // A window where it was left, or `width` by `height` where the system
    // puts one: on a first launch, or with the screen it was on gone.
    SDL_Window *open(const char *title, int width, int height, SDL_WindowFlags flags);

    // Every event: a move or a resize is kept once it settles.
    void event(const SDL_Event &event);
    // Each loop, and `closing` as the window goes.
    void keep(SDL_Window *window, bool closing);
}
