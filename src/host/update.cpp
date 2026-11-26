// The releases come from GitHub's API through the system's curl, which
// Windows 10, macOS and nearly every Linux carry: no HTTP or TLS library of
// the game's own. Without curl, or offline, nothing is offered.

#include "host/update.h"

#include "build_info.h"
#include "host/releases.h"

#include <SDL3/SDL.h>

#include <string>

namespace gh2::update
{
    namespace
    {
        constexpr const char *kReleases = "https://api.github.com/repos/noahbaxter/GHClassic/releases?per_page=50";
        constexpr const char *kPage = "https://github.com/noahbaxter/GHClassic/releases/tag/";
        // A release's file, which GitHub sends on to its CDN.
        constexpr const char *kFile = "https://github.com/noahbaxter/GHClassic/releases/download/";

        // This build's file in release `tag`, named as tools/ghc.py release names it.
        std::string file(const std::string &tag)
        {
            const std::string name = build::kExperimental ? "GHClassic-experimental" : "GHClassic";
#if defined(__APPLE__)
            return name + "-macos-arm64-" + tag + ".dmg";
#elif defined(_WIN32)
            return name + "-windows-x64-" + tag + ".zip";
#else
            return name + "-linux-x64-" + tag + ".zip";
#endif
        }

        // What curl prints for the address, or nothing.
        std::string fetch(const char *url)
        {
            const char *args[] = {"curl", "--silent", "--fail", "--location", "--connect-timeout", "2",
                                  "--max-time", "4", "--header", "Accept: application/vnd.github+json", url, nullptr};
            // In the background, which on Windows is what keeps curl, a
            // console program, from opening a console window over the game's.
            // Its exit code then reads 0 whatever happened; --fail leaves its
            // output empty on an error all the same.
            const SDL_PropertiesID props = SDL_CreateProperties();
            SDL_SetPointerProperty(props, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, args);
            SDL_SetNumberProperty(props, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_APP);
#ifdef _WIN32
            SDL_SetBooleanProperty(props, SDL_PROP_PROCESS_CREATE_BACKGROUND_BOOLEAN, true);
#endif
            SDL_Process *process = SDL_CreateProcessWithProperties(props);
            SDL_DestroyProperties(props);
            if (!process)
                return {};
            size_t size = 0;
            int code = 1;
            void *data = SDL_ReadProcess(process, &size, &code);
            std::string out = data && code == 0 ? std::string(static_cast<const char *>(data), size) : std::string();
            SDL_free(data);
            SDL_DestroyProcess(process);
            return out;
        }
    }

    bool offer()
    {
        // An untagged build is no release and asks nothing.
        if (!isRelease(build::kVersion))
            return false;
        const std::string newest = newerRelease(fetch(kReleases), build::kVersion);
        if (newest.empty())
            return false;

        const char *name = build::kExperimental ? "GH Classic Experimental" : "GH Classic";
        const std::string message = std::string(name) + " " + newest + " is out. You have " + build::kVersion + ".";
        const SDL_MessageBoxButtonData buttons[] = {
            {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "Ignore"},
            {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "Download"},
            {0, 2, "GitHub"},
        };
        const SDL_MessageBoxData box = {SDL_MESSAGEBOX_INFORMATION, nullptr, "Update available", message.c_str(),
                                        3, buttons, nullptr};
        int chosen = 0;
        if (!SDL_ShowMessageBox(&box, &chosen) || chosen == 0)
            return false;
        SDL_OpenURL((chosen == 1 ? kFile + newest + "/" + file(newest) : kPage + newest).c_str());
        return true;
    }
}
