// GH Classic's entry point: the player's GH2 disc, and options for unattended
// runs.
//
//   GHClassic [disc] [--content <disc> | --content=<disc>]... [--mods <dir>] [--scenario <file>] [--hidden] [--mute] [--speed <x>]
//            [--fast-boot] [--seed <n>] [--cheats] [--save <file>] [--import-card <ps2>] [--export-card <ps2>]
//            [--settings <file>] [--shots <dir>] [--shot-every <n>] [--record <dir>]
//            [--res window|native|480p|720p|1080p|1440p|2160p]
//            [--verbose] [--timing] [--present-mode fifo|relaxed|mailbox|immediate] [--swap-images <n>] [--audio-device <name>]
//   GHClassic --bind [keyboard | <n>]
//
// Without a disc, the first image in PUT_DISC_HERE (disc/disc.h) with this
// build's executable, and with no --content either, every other game's disc
// in that folder (content/games.h). The game runs from that executable, read
// off the disc.
// --content adds another disc's archive, searched after the game disc's, in
// the order given; --content=<disc> is the same in one argument, as
// RecompLauncher passes a disc the player may not have picked. --mods serves
// the files under a folder by their paths in the archive, ahead of every
// disc. --scenario runs a file of steps
// (dev/scenario.h). --speed runs the game's clock that many times real time,
// hidden and muted only, as nothing else paces it. --fast-boot boots
// straight to the press-start splash, past the logos' padding and the intro
// movie, whatever settings.ini's boot says. --seed
// starts the game's random numbers from n rather than the time of day.
// --cheats turns on the testing keys (dev/cheats.h) and keeps saves in
// memory, so nothing won by them reaches the save file.
// --res is what the scene is drawn at: the window's size (the default), the
// game's own (512x448), or that height at the picture's aspect. --settings
// and --save read and write that file in place of the user data directory's.
// --import-card loads the save off a PCSX2 card and makes it the save file;
// --export-card writes it to one (save/save.h). --timing prints each
// stage's delay between a press, the sound and the picture
// (dev/timing.h); --present-mode and --swap-images change how the
// swapchain presents, and --audio-device plays through the device with
// that in its name, all to measure with. --verbose keeps the developer's lines
// in GHClassic.log (host/log.h). --record writes the run as video clips,
// picture and sound, through ffmpeg into that folder (host/record.h). --bind
// sets up a controller or the keyboard in input.ini; with no device it
// lists them.

#include "content/games.h"
#include "disc/ark.h"
#include "disc/disc.h"
#include "ui/fast_boot.h"
#include "host/bind.h"
#include "host/input.h"
#include "host/log.h"
#include "host/perf.h"
#include "dev/run_log.h"
#include "host/record.h"
#include "host/song_log.h"
#include "host/update.h"
#include "host/vulkan_frontend.h"
#include "online/discord_status.h"
#include "save/save.h"
#include "dev/cheats.h"
#include "dev/scenario.h"
#include "dev/seed.h"
#include "dev/timing.h"
#include "host/audio.h"
#include "settings/settings.h"
#include "ps2_runtime.h"
#include "runtime/host_clock.h"
#include "runtime/ps2_disc_image.h"

#include <SDL3/SDL.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace
{
    // The log's last lines: a song still on, then the close.
    void closeLog()
    {
        gh2::song_log::quit();
        gh2::log::closed();
    }

    // file:///... with anything but unreserved characters and '/' escaped,
    // as macOS takes no space in a URL.
    std::string fileUrl(const std::filesystem::path &path)
    {
        std::string url = "file://";
        std::string generic = path.generic_string();
        if (generic.empty() || generic[0] != '/')
            generic = "/" + generic; // C:/... on Windows
        for (unsigned char c : generic)
        {
            if (std::isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~' || c == ':')
                url += static_cast<char>(c);
            else
            {
                char hex[4];
                std::snprintf(hex, sizeof(hex), "%%%02X", c);
                url += hex;
            }
        }
        return url;
    }

    // To stderr, and in a message box for a player, who has no terminal.
    int fail(const PS2Runtime::HostOptions &options, const std::string &message)
    {
        std::cerr << message << std::endl;
        if (!options.hidden)
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "GH Classic", message.c_str(), nullptr);
        return 1;
    }
}

int main(int argc, char *argv[])
{
    // --data, taken out before anything reads the data directory, --bind
    // included, which is handed what is left.
    std::vector<char *> args(argv, argv + argc);
    for (size_t i = 1; i + 1 < args.size(); ++i)
        if (std::string(args[i]) == "--data")
        {
            gh2::settings::useDataDir(args[i + 1]);
            args.erase(args.begin() + static_cast<std::ptrdiff_t>(i), args.begin() + static_cast<std::ptrdiff_t>(i) + 2);
            break;
        }
    argc = static_cast<int>(args.size());
    argv = args.data();

    if (argc >= 2 && std::string(argv[1]) == "--bind")
        return gh2::runBind(argc, argv);

    std::filesystem::path discPath;
    bool contentGiven = false;
    PS2Runtime::HostOptions hostOptions;
    gh2::RenderSize renderSize;
    double speed = 1.0;
    bool verbose = false;
    bool recording = false;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = argv[i];
        const bool hasValue = i + 1 < argc;
        if (arg == "--hidden")
            hostOptions.hidden = true;
        else if (arg == "--mute")
            hostOptions.mute = true;
        else if (arg == "--timing")
            gh2::timing::enable();
        else if (arg == "--verbose")
            verbose = true;
        else if (arg == "--present-mode" && hasValue)
        {
            // VkPresentModeKHR's own numbers.
            const std::string mode = argv[++i];
            gh2::timing::presentMode = mode == "immediate" ? 0 : mode == "mailbox" ? 1 : mode == "relaxed" ? 3 : 2;
        }
        else if (arg == "--fullscreen")
            gh2::timing::fullscreen = true;
        else if (arg == "--swap-images" && hasValue)
            gh2::timing::swapImages = std::atoi(argv[++i]);
        else if (arg == "--audio-device" && hasValue)
            gh2::setAudioDevice(argv[++i]);
        else if (arg == "--record" && hasValue)
        {
            gh2::record::setPath(argv[++i]);
            recording = true;
        }
        else if (arg == "--speed" && hasValue)
            speed = std::strtod(argv[++i], nullptr);
        else if (arg == "--fast-boot")
            gh2::fast_boot::enable();
        else if (arg == "--seed" && hasValue)
            gh2::seed::fix(std::atoi(argv[++i]));
        else if (arg == "--cheats")
        {
            gh2::cheats::enable();
            gh2::save::keepInMemory();
        }
        else if (arg == "--content" && hasValue)
        {
            if (!gh2::ark::addDisc(argv[++i]))
                return 1;
            contentGiven = true;
        }
        else if (arg.rfind("--content=", 0) == 0)
        {
            if (!gh2::ark::addDisc(arg.substr(std::strlen("--content="))))
                return 1;
            contentGiven = true;
        }
        else if (arg == "--mods" && hasValue)
        {
            if (!gh2::ark::addFolder(argv[++i]))
                return 1;
        }
#ifndef GHC_PLAYER_BUILD
        else if (arg == "--scenario" && hasValue)
        {
            if (!gh2::scenario::load(argv[++i]))
                return 1;
            gh2::leaveControllers();
        }
#endif
        else if (arg == "--settings" && hasValue)
            gh2::settings::usePath(argv[++i]);
        else if (arg == "--save" && hasValue)
            gh2::save::usePath(argv[++i]);
        else if (arg == "--import-card" && hasValue)
            gh2::save::importCard(argv[++i]);
        else if (arg == "--export-card" && hasValue)
            gh2::save::exportCard(argv[++i]);
        else if (arg == "--profiler")
            gh2::perf::logThisRun();
        else if (arg == "--shots" && hasValue)
            hostOptions.shotDir = argv[++i];
        else if (arg == "--shot-every" && hasValue)
            hostOptions.shotEvery = static_cast<uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        else if (arg == "--res" && hasValue)
        {
            const std::string res = argv[++i];
            if (res == "window")
                renderSize.mode = gh2::RenderSize::kWindow;
            else if (res == "native")
                renderSize.mode = gh2::RenderSize::kNative;
            else if (res == "480p" || res == "720p" || res == "1080p" || res == "1440p" || res == "2160p")
            {
                renderSize.mode = gh2::RenderSize::kHeight;
                renderSize.height = static_cast<uint32_t>(std::strtoul(res.c_str(), nullptr, 10));
            }
            else
            {
                std::cerr << "--res takes window, native, 480p, 720p, 1080p, 1440p or 2160p, not " << res
                          << std::endl;
                return 2;
            }
        }
        else if (!arg.empty() && arg[0] != '-' && discPath.empty())
            discPath = arg;
        else
        {
            std::cerr << "unknown argument: " << arg << std::endl;
            return 2;
        }
    }
    if (!hostOptions.shotDir.empty() && hostOptions.shotEvery == 0u)
        hostOptions.shotEvery = 60u;
    if (speed != 1.0)
    {
        // A window's swapchain and an audio device pace in real time.
        if (!(speed > 0.0) || !hostOptions.hidden || !hostOptions.mute)
        {
            std::cerr << "--speed takes a number above 0, with --hidden and --mute" << std::endl;
            return 2;
        }
        ps2x::host_clock::setSpeed(speed);
    }
    // A hidden, muted recording steps the game's clock a frame at a time
    // (runtime/host_clock.h), as fast as the machine makes them, so no
    // --speed.
    if ((recording || gh2::run_log::replaying()) && hostOptions.hidden && hostOptions.mute)
    {
        if (speed != 1.0)
        {
            std::cerr << "--record makes each frame as fast as it can, with no --speed" << std::endl;
            return 2;
        }
        ps2x::host_clock::step();
    }
    // After --settings, which names the file it is read from.
    if (!gh2::settings::authentic(gh2::settings::kBoot))
        gh2::fast_boot::enable();

    // Started from a file manager there is no terminal to read, so the output
    // goes to GHClassic.log beside the settings. Hidden runs keep theirs. On
    // Windows the game is a GUI program with no console at all, and isatty
    // takes the NUL device for one.
#ifdef _WIN32
    const bool terminal = false;
#else
    const bool terminal = isatty(fileno(stderr));
#endif
    if (!hostOptions.hidden && !terminal)
    {
        gh2::log::open(gh2::settings::userDataPath("GHClassic.log"));
        // A quit by exit() closes it as much as the window does.
        std::atexit(closeLog);
    }
    if (verbose)
        gh2::log::setVerbose();
    gh2::log::system();
    std::cerr << "[settings] " << gh2::settings::describe() << std::endl;

    // A player who takes a newer release is sent to it and not into this one.
    // RecompLauncher (RECOMPLAUNCHER=1) installs every release itself.
    const char *launcher = std::getenv("RECOMPLAUNCHER");
    const bool launched = launcher && std::string(launcher) == "1";
    if (!hostOptions.hidden && !launched && gh2::settings::get(gh2::settings::kCheckUpdates) && gh2::update::offer())
        return 0;

    // The disc, and this build's executable on it, before any window opens.
    if (discPath.empty())
    {
        discPath = gh2::disc::find();
        if (discPath.empty())
        {
            if (!hostOptions.hidden)
                SDL_OpenURL(fileUrl(gh2::disc::folder()).c_str());
            return fail(hostOptions, gh2::disc::missing());
        }
        // The other games' discs from beside it, unless the run named its own.
        if (!contentGiven)
            gh2::games::mount(gh2::disc::images());
    }
    std::string why;
    const std::vector<uint8_t> elf = gh2::disc::bootElf(discPath, why);
    if (elf.empty())
    {
        std::cerr << "[disc] " << discPath.string() << ": " << why << std::endl;
        return fail(hostOptions, gh2::disc::missing());
    }

    PS2Runtime runtime;
    runtime.setHostOptions(hostOptions);
    runtime.setHostFrontend(std::make_unique<gh2::VulkanFrontend>(renderSize));
    if (!runtime.initialize("Guitar Hero Classic"))
        return fail(hostOptions, "GH Classic could not open its window. It needs a GPU with Vulkan.");

    // The disc serves cdrom0: in place of the ELF's directory.
    PS2Runtime::IoPaths discPaths = PS2Runtime::getIoPaths();
    discPaths.cdImage = discPath;
    PS2Runtime::setIoPaths(discPaths);
    if (!ps2ConfiguredDisc())
        return fail(hostOptions, "could not open " + discPath.string());

    // loadELF takes a file, so the executable goes through a temporary one.
    const std::filesystem::path elfPath =
        std::filesystem::temp_directory_path() / ("GHClassic-" + std::to_string(std::random_device()()) + ".elf");
    {
        std::ofstream out(elfPath, std::ios::binary);
        out.write(reinterpret_cast<const char *>(elf.data()), static_cast<std::streamsize>(elf.size()));
    }
    const bool loaded = runtime.loadELF(elfPath.string());
    std::error_code removeError;
    std::filesystem::remove(elfPath, removeError);
    if (!loaded)
        return fail(hostOptions, "could not load the executable from " + discPath.string());

    gh2::discord_status::start(hostOptions.hidden);
    runtime.run();

    // Guest threads may still hold host resources; skip static destructors.
    closeLog();
    std::cout.flush();
    std::cerr.flush();
    std::_Exit(0);
}
