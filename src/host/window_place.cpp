#include "host/window_place.h"

#include "settings/ini.h"
#include "settings/settings.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

namespace gh2::host::window_place
{
    namespace
    {
        constexpr int kLeastWidth = 320, kLeastHeight = 240;
        constexpr int kGrip = 80; // of the window's top edge, on a screen to drag it by
        constexpr Uint64 kSettledMs = 500u;

        struct Place
        {
            SDL_Rect rect{};
            int maximized = 0;
            bool operator==(const Place &other) const
            {
                return SDL_RectsEqual(&rect, &other.rect) && maximized == other.maximized;
            }
        };
        Place s_kept;
        Uint64 s_changed = 0u; // when it last moved, 0 once kept

        std::string path()
        {
            return (std::filesystem::path(settings::userDataPath("cache")) / "window.txt").string();
        }

        bool onScreen(const SDL_Rect &window)
        {
            int count = 0;
            SDL_DisplayID *displays = SDL_GetDisplays(&count);
            bool found = false;
            for (int i = 0; i < count && !found; ++i)
            {
                SDL_Rect screen, shown;
                const SDL_Rect top{window.x, window.y, window.w, 1};
                found = SDL_GetDisplayUsableBounds(displays[i], &screen) &&
                        SDL_GetRectIntersection(&top, &screen, &shown) && shown.w >= kGrip;
            }
            SDL_free(displays);
            return found;
        }
    }

    SDL_Window *open(const char *title, int width, int height, SDL_WindowFlags flags)
    {
        Place was;
        std::ifstream in(path());
        const bool left = static_cast<bool>(in >> was.rect.x >> was.rect.y >> was.rect.w >> was.rect.h >> was.maximized) &&
                          was.rect.w >= kLeastWidth && was.rect.h >= kLeastHeight && onScreen(was.rect);
        const SDL_PropertiesID made = SDL_CreateProperties();
        SDL_SetStringProperty(made, SDL_PROP_WINDOW_CREATE_TITLE_STRING, title);
        if (left)
        {
            s_kept = was;
            width = was.rect.w;
            height = was.rect.h;
            SDL_SetNumberProperty(made, SDL_PROP_WINDOW_CREATE_X_NUMBER, was.rect.x);
            SDL_SetNumberProperty(made, SDL_PROP_WINDOW_CREATE_Y_NUMBER, was.rect.y);
            if (was.maximized)
                flags |= SDL_WINDOW_MAXIMIZED;
        }
        SDL_SetNumberProperty(made, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, width);
        SDL_SetNumberProperty(made, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, height);
        SDL_SetNumberProperty(made, SDL_PROP_WINDOW_CREATE_FLAGS_NUMBER, static_cast<Sint64>(flags));
        SDL_Window *window = SDL_CreateWindowWithProperties(made);
        SDL_DestroyProperties(made);
        return window;
    }

    void event(const SDL_Event &event)
    {
        if (event.type == SDL_EVENT_WINDOW_MOVED || event.type == SDL_EVENT_WINDOW_RESIZED ||
            event.type == SDL_EVENT_WINDOW_MAXIMIZED || event.type == SDL_EVENT_WINDOW_RESTORED)
            s_changed = std::max<Uint64>(SDL_GetTicks(), 1u);
    }

    void keep(SDL_Window *window, bool closing)
    {
        if (s_changed == 0u || (!closing && SDL_GetTicks() - s_changed < kSettledMs))
            return;
        s_changed = 0u;
        const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
        if (flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED))
            return;
        Place now = s_kept;
        now.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
        // Maximized, the size to go back to is the one before it.
        if (!now.maximized || now.rect.w == 0)
        {
            SDL_GetWindowPosition(window, &now.rect.x, &now.rect.y);
            SDL_GetWindowSize(window, &now.rect.w, &now.rect.h);
        }
        if (now == s_kept)
            return;
        s_kept = now;
        const std::string to = path();
        std::error_code error;
        std::filesystem::create_directories(std::filesystem::path(to).parent_path(), error);
        ini::writeReplacing(to, [&](std::ofstream &out)
                            { out << now.rect.x << " " << now.rect.y << " " << now.rect.w << " " << now.rect.h << " "
                                  << now.maximized << "\n"; });
    }
}
