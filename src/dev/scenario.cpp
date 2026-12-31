#include "dev/scenario.h"

#include "content/games.h"
#include "disc/disc_reads.h"
#include "dev/transplant.h"
#include "frame_step.h"
#include "dev/draw_dump.h"
#include "ps2_runtime_macros.h"
#include "guest.h"
#include "hook.h"
#include "host/input.h"
#include "host/pad.h"
#include "host/record.h"
#include "host/vulkan_frontend.h"
#include "milo/layout.h"
#include "movie/movie.h"
#include "render/frame.h"
#include "script.h"
#include "synth/synth.h"

#include <SDL3/SDL.h>

#include "ps2_runtime.h"
#include "runtime/ee_scheduler.h"
#include "runtime/host_clock.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <thread>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <vector>

namespace gh2::scenario
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        constexpr uint32_t kString = 0x12u;
        constexpr int kTimeout = 30; // seconds

        // A control a press or hold names: an action (green, strum's up and
        // down, start, tilt...) as its libpad bit, or a raw button by number
        // on a (device), button6.
        void control(const std::string &name, uint16_t &bits, std::vector<int> &buttons)
        {
            if (name.size() > 6 && name.rfind("button", 0) == 0)
                buttons.push_back(std::atoi(name.c_str() + 6));
            else
                bits |= padButton(name);
        }

        std::string s_text;
        uint32_t s_steps = 0u; // the parsed file, a DataArray
        int s_next = 0, s_mark = 0;
        Clock::time_point s_start;
        Clock::time_point s_until;    // a wait's end
        bool s_pressed = false;       // a press's button still held
        Clock::time_point s_release;  // and when it lets go
        std::string s_pressDevice;    // on that (device), when named, else P1's port,
        int s_pressKey = 0;           // or that key, a (key) step's
        std::vector<int> s_heldKeys;  // a (keys) step's, held until the next
        std::string s_screen;         // a wait_screen's screen
        uint32_t s_condition = 0u;    // a wait_until's step array
        uint32_t s_starPower = 0u;    // a star_power's step array, checked each poll
        bool s_shooting = false;      // a shot's frame not yet written
        Clock::time_point s_deadline; // and when either fails
        int s_timeout = kTimeout;     // that deadline's seconds, to report
        std::atomic<bool> s_done{false};
        bool s_frozen = false;  // a freeze holds TaskMgr's clocks
        float s_uiSeconds = 0.0f, s_seconds = 0.0f, s_beat = 0.0f; // at these
        // A clock steps the UI clock 1/64 s a poll: a step floats hold exactly,
        // so the PS2's rounding and the host's give the same times.
        bool s_clock = false;
        float s_clockBase = 0.0f;
        int s_clockPolls = 0;
        const Addresses *s_addresses = nullptr;
        std::string s_transplantName; // a transplant's shot and dump
        int s_transplantPolls = 0;    // polls since it

        // Steps wait in game time, which --speed runs faster than real. The
        // timeouts stay real: a game behind its clock is not hung. A stepped
        // clock's (a recording's) game is never behind it, only slow, so
        // there they are game time, as is the watchdog's.
        Clock::time_point now() { return ps2x::host_clock::now(); }
        Clock::time_point timeoutNow() { return ps2x::host_clock::stepped() ? now() : Clock::now(); }

        double seconds()
        {
            return std::chrono::duration<double>(now() - s_start).count();
        }

        void quit()
        {
            SDL_Event event{};
            event.type = SDL_EVENT_QUIT;
            SDL_PushEvent(&event);
            s_done = true;
        }

        // A line "#include <file>" is replaced by that file, beside this one.
        // The game's parser would look for it on the disc.
        bool read(const std::filesystem::path &path, std::string &out)
        {
            std::ifstream in(path);
            if (!in)
            {
                std::cerr << "[scenario] cannot read " << path.string() << std::endl;
                return false;
            }
            std::string line;
            while (std::getline(in, line))
            {
                if (line.rfind("#include ", 0) == 0)
                {
                    if (!read(path.parent_path() / line.substr(9), out))
                        return false;
                }
                else
                    out += line + "\n";
            }
            return true;
        }

        std::string text(uint8_t *rdram, const script::Node &node)
        {
            switch (node.type)
            {
            case script::kInt:
                return std::to_string(static_cast<int32_t>(node.value));
            case script::kFloat:
            {
                float f;
                std::memcpy(&f, &node.value, sizeof(f));
                return std::to_string(f);
            }
            case script::kSymbol:
                return node.value ? reinterpret_cast<const char *>(getMemPtr(rdram, node.value)) : "";
            case kString:
            {
                // A string node holds a DataArray whose first word is the text.
                const uint32_t chars = node.value ? gh2::load<uint32_t>(rdram, node.value) : 0u;
                return chars ? reinterpret_cast<const char *>(getMemPtr(rdram, chars)) : "";
            }
            case script::kArray:
                return "<array>";
            default:
                return "<type " + std::to_string(node.type) + ">";
            }
        }

        // The current screen's name, or "" during a transition or with none.
        std::string currentScreen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            static uint32_t probe = 0u;
            if (probe == 0u)
                probe = script::parse(rdram, ctx, runtime,
                                      "{if_else {|| {ui in_transition} {! {ui current_screen}}} \"\" "
                                      "{{ui current_screen} name}}");
            const script::Call call{rdram, ctx, runtime, probe};
            return text(rdram, call.arg(0));
        }

        // That Player's guitar tilted up and back, as its mercury switch
        // reads it: star power deploys if it is ready and not in use
        // (Player::SetMercurySwitch, 0x111940). Script finds a Player by its
        // Hmx::Object, a virtual base 0x120 in, which the Player's first word
        // points to (Player's constructor, debug 0x1125e8).
        void tilt(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime, uint32_t object)
        {
            const uint32_t player = object - 0x120u;
            if (object < 0x120u || gh2::load<uint32_t>(rdram, player) != object)
                return;
            runtime->callGuestFunction(rdram, ctx, s_addresses->playerSetMercurySwitch, {player, 1u});
            runtime->callGuestFunction(rdram, ctx, s_addresses->playerSetMercurySwitch, {player, 0u});
        }

        // Runs steps until one waits.
        void step(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const script::Call steps{rdram, ctx, runtime, s_steps};
            if (s_starPower != 0u)
            {
                const script::Call armed{rdram, ctx, runtime, s_starPower};
                const script::Node when = armed.arg(2);
                if (when.type != script::kInt || when.value != 0u)
                    tilt(rdram, ctx, runtime, armed.object(1));
            }
            if (s_shooting)
            {
                if (shotPending() || drawDumpPending())
                    return;
                s_shooting = false;
            }
            if (!s_screen.empty())
            {
                const std::string current = currentScreen(rdram, ctx, runtime);
                if (current != s_screen)
                {
                    if (timeoutNow() > s_deadline)
                    {
                        std::cerr << "[scenario] FAIL: no " << s_screen << " after " << s_timeout << " s, on '"
                                  << current << "'" << std::endl;
                        quit();
                    }
                    return;
                }
                s_screen.clear();
            }
            if (s_condition != 0u)
            {
                const script::Call condition{rdram, ctx, runtime, s_condition};
                const script::Node value = condition.arg(1);
                if (value.type == script::kInt && value.value == 0u)
                {
                    if (timeoutNow() > s_deadline)
                    {
                        std::cerr << "[scenario] FAIL: wait_until still false after " << s_timeout << " s"
                                  << std::endl;
                        quit();
                    }
                    return;
                }
                s_condition = 0u;
            }
            if (s_pressed && now() >= s_release)
            {
                if (s_pressKey != 0)
                    setScriptedKey(s_pressKey, false);
                else if (s_pressDevice.empty())
                    setScriptedPad(0u);
                else if (hasVirtualController(s_pressDevice))
                    setVirtualController(s_pressDevice, {});
                else
                    setScriptedDevice(s_pressDevice, 0u);
                s_pressed = false;
            }
            if (now() < s_until)
                return;

            while (s_next < steps.size())
            {
                const int i = s_next++;
                const script::Node node = steps.arg(i); // evaluates a command
                if (node.type != script::kArray)
                    continue;
                const script::Call array{rdram, ctx, runtime, node.value};
                const std::string verb = array.symbol(0);
                std::cerr << "[scenario] " << seconds() << " s: (" << verb << ")" << std::endl;
                if (verb == "wait")
                {
                    s_until = now() + std::chrono::milliseconds(static_cast<int>(array.number(1) * 1000.0f));
                    return;
                }
                if (verb == "key")
                {
                    // A key by SDL's name (Tab, Return, Escape, Up, a digit),
                    // held as a press is.
                    const std::string name = array.symbol(1).empty()
                                                 ? std::to_string(static_cast<int>(array.number(1)))
                                                 : array.symbol(1);
                    s_pressKey = SDL_GetScancodeFromName(name.c_str());
                    if (s_pressKey == SDL_SCANCODE_UNKNOWN)
                    {
                        std::cerr << "[scenario] FAIL: no key " << name << std::endl;
                        quit();
                        return;
                    }
                    setScriptedKey(s_pressKey, true);
                    s_pressed = true;
                    // Held that many seconds, else let go as a tap is.
                    const int heldMs = array.size() > 2 ? static_cast<int>(array.number(2) * 1000.0f) : 150;
                    s_release = now() + std::chrono::milliseconds(heldMs);
                    s_until = now() + std::chrono::milliseconds(heldMs + 250);
                    return;
                }
                if (verb == "keys")
                {
                    for (int key : s_heldKeys)
                        setScriptedKey(key, false);
                    s_heldKeys.clear();
                    for (int k = 1; k < array.size(); ++k)
                    {
                        // A digit's key reads as its number, and a name with a
                        // space ("Right Shift") as a string.
                        std::string name = array.symbol(k);
                        if (name.empty())
                        {
                            name = text(rdram, array.arg(k));
                            char *end = nullptr;
                            const double number = std::strtod(name.c_str(), &end);
                            if (end != name.c_str() && *end == '\0')
                                name = std::to_string(static_cast<int>(number));
                        }
                        const int key = SDL_GetScancodeFromName(name.c_str());
                        if (key == SDL_SCANCODE_UNKNOWN)
                        {
                            std::cerr << "[scenario] FAIL: no key " << name << std::endl;
                            quit();
                            return;
                        }
                        setScriptedKey(key, true);
                        s_heldKeys.push_back(key);
                    }
                    s_until = now() + std::chrono::milliseconds(100);
                    return;
                }
                if (verb == "press")
                {
                    s_pressKey = 0;
                    // Held long enough for the pad to be read, then let go
                    // before the next step. On P1's port, or by a (device)
                    // named, through its layout and the seat rules.
                    uint16_t bits = 0;
                    std::vector<int> buttons;
                    control(array.symbol(1), bits, buttons);
                    s_pressDevice = array.size() > 2 ? array.symbol(2) : "";
                    if (s_pressDevice.empty())
                        setScriptedPad(bits);
                    else if (hasVirtualController(s_pressDevice))
                        setVirtualController(s_pressDevice, {array.symbol(1)});
                    else
                        setScriptedDevice(s_pressDevice, bits, buttons);
                    s_pressed = true;
                    s_release = now() + std::chrono::milliseconds(150);
                    s_until = now() + std::chrono::milliseconds(400);
                    return;
                }
                if (verb == "hold" && !array.symbol(1).empty())
                {
                    // A (device), by name, holding those controls until its
                    // next hold; none lets go. (hold <libpad bits>) is P1's.
                    uint16_t bits = 0;
                    std::vector<int> buttons;
                    std::vector<std::string> raw;
                    for (int j = 2; j < array.size(); ++j)
                    {
                        control(array.symbol(j), bits, buttons);
                        raw.push_back(array.symbol(j));
                    }
                    if (hasVirtualController(array.symbol(1)))
                        setVirtualController(array.symbol(1), raw);
                    else
                        setScriptedDevice(array.symbol(1), bits, buttons);
                    s_until = now() + std::chrono::milliseconds(200);
                    return;
                }
                if (verb == "wait_screen" || verb == "wait_until")
                {
                    if (verb == "wait_screen")
                        s_screen = array.symbol(1);
                    else
                        s_condition = node.value;
                    s_timeout = array.size() > 2 ? static_cast<int>(array.number(2)) : kTimeout;
                    s_deadline = timeoutNow() +std::chrono::seconds(s_timeout);
                    return;
                }
                if (verb == "star_power")
                    s_starPower = array.size() > 2 ? node.value : 0u;
                else if (verb == "print")
                {
                    std::string line;
                    for (int j = 1; j < array.size(); ++j)
                        line += (j > 1 ? " " : "") + text(rdram, array.arg(j));
                    std::cerr << "[scenario] " << line << std::endl;
                }
                else if (verb == "expect")
                {
                    const std::string got = text(rdram, array.arg(1));
                    const std::string wanted = text(rdram, array.arg(2));
                    // With a tolerance, numbers within it; else the same text.
                    const bool ok = array.size() > 3
                                        ? std::fabs(std::strtod(got.c_str(), nullptr) -
                                                    std::strtod(wanted.c_str(), nullptr)) <= array.number(3)
                                        : got == wanted;
                    if (!ok)
                    {
                        std::cerr << "[scenario] FAIL: expected " << wanted << ", got " << got << std::endl;
                        quit();
                        return;
                    }
                    std::cerr << "[scenario] ok " << got << std::endl;
                }
                else if (verb == "hold")
                    // Pad buttons held until the next (hold), libpad bits: (hold 0) lets go.
                    setScriptedPad(static_cast<uint16_t>(array.number(1)));
                else if (verb == "whammy")
                    // The whammy held this far down, 0 to 1, until the next (whammy).
                    setScriptedWhammy(array.number(1));
                else if (verb == "fly")
                    // The free camera's keys held until the next (fly), right and forward
                    // from -1 to 1, and the mouse moved once, pixels right and down. Then,
                    // where given, 1 for each of shift, Q and E held.
                    setScriptedFly({array.number(1), array.number(2), array.number(3), array.number(4),
                                    array.size() > 5 && array.number(5) != 0.0f,
                                    array.size() > 6 && array.number(6) != 0.0f,
                                    array.size() > 7 && array.number(7) != 0.0f});
                else if (verb == "stall")
                    // A hitch: the game thread stops while audio plays on.
                    std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(array.number(1) * 1000.0f)));
                else if (verb == "slow_disc")
                    // From now on a disc read takes this many seconds longer, once every so many KB.
                    disc_reads::slow(static_cast<int>(array.number(1) * 1000.0f),
                                     static_cast<size_t>(array.number(2)) * 1024u);
                else if (verb == "still")
                    freezeFrameSteps();
                else if (verb == "freeze")
                {
                    s_uiSeconds = array.number(1);
                    s_seconds = array.number(2);
                    s_beat = array.number(3);
                    s_frozen = true;
                    freezeFrameSteps();
                    // GamePanel leaves these alone while paused: current and last, at TaskMgr +0x28.
                    const uint32_t timers = gh2::load<uint32_t>(rdram, s_addresses->theTaskMgr + 0x28u);
                    for (uint32_t at : {0xcu, 0x10u})
                    {
                        gh2::store<float>(rdram, timers + at, s_seconds);
                        gh2::store<float>(rdram, timers + 0x14u + at, s_beat);
                    }
                }
                else if (verb == "clock")
                {
                    s_clockBase = array.number(1);
                    s_clockPolls = 0;
                    s_clock = true;
                }
                else if (verb == "shot")
                {
                    // Nothing more runs until that frame is written. Its name
                    // a word, or what an expression makes ({sprint ...}).
                    requestShot(text(rdram, array.arg(1)));
                    s_shooting = true;
                    return;
                }
                else if (verb == "device")
                    // A controller that is not there, by name; its presses go
                    // through the seat rules. Read from the file at boot too.
                    addScriptedDevice(array.symbol(1));
                else if (verb == "menu_bind")
                    // (menu_bind keyboard|gamepad <action> "<controls>"): a
                    // line of input.ini's [menu keyboard] or [menu gamepad],
                    // for this run alone.
                    bindScriptedMenu(array.symbol(1) == "keyboard", array.symbol(2), text(rdram, array.arg(3)));
                else if (verb == "controller")
                {
                    // One plugged into SDL as a real one is: "vendor:product"
                    // in hex, then pad (SDL's gamepad layout), guitar or
                    // joystick.
                    const std::string ids = text(rdram, array.arg(2));
                    const std::string type = array.symbol(3);
                    addVirtualController(array.symbol(1),
                                         static_cast<uint16_t>(std::strtoul(ids.c_str(), nullptr, 16)),
                                         static_cast<uint16_t>(std::strtoul(ids.c_str() + ids.find(':') + 1, nullptr, 16)),
                                         type == "pad"      ? SDL_JOYSTICK_TYPE_GAMEPAD
                                         : type == "guitar" ? SDL_JOYSTICK_TYPE_GUITAR
                                                            : SDL_JOYSTICK_TYPE_UNKNOWN);
                }
                else if (verb == "unplug")
                {
                    // That (device) or (controller) pulled out; the same step
                    // again plugs it back.
                    removeScriptedDevice(array.symbol(1));
                    removeVirtualController(array.symbol(1));
                }
                else if (verb == "record")
                {
                    const std::string state = array.symbol(1);
                    if (state == "on")
                        record::start(array.size() > 2 ? array.symbol(2) : "");
                    else if (state == "off")
                        record::stop();
                    else
                    {
                        std::cerr << "[scenario] FAIL: (record " << state << "), not on or off" << std::endl;
                        quit();
                        return;
                    }
                }
                else if (verb == "poke")
                {
                    // A word of the object the first argument evaluates to: an int or a float's bits.
                    const uint32_t object = array.arg(1).value;
                    if (object != 0u)
                        gh2::store<uint32_t>(rdram, object + static_cast<uint32_t>(static_cast<int32_t>(array.number(2))),
                                             array.arg(3).value);
                }
                else if (verb == "transplant")
                {
                    // Copied out first: both are in the memory about to go.
                    const std::string path = text(rdram, array.arg(1));
                    s_transplantName = array.symbol(2);
                    if (!transplant::load(rdram, path))
                    {
                        std::cerr << "[scenario] FAIL: transplant" << std::endl;
                        quit();
                    }
                    // The first frame drawn from it: later ones lack what a
                    // poll would have set up again.
                    requestDrawDump(s_transplantName, building().serial + 1u);
                    return;
                }
                else if (verb == "peek")
                {
                    const uint32_t object = array.arg(1).value;
                    const uint32_t word =
                        object != 0u ? gh2::load<uint32_t>(
                                           rdram, object + static_cast<uint32_t>(static_cast<int32_t>(array.number(2))))
                                     : 0u;
                    float f;
                    std::memcpy(&f, &word, sizeof(f));
                    std::cerr << "[scenario] peek " << word << " " << f << std::endl;
                }
                else if (verb == "cam")
                {
                    // A Cam's world transform, three rows then where it is,
                    // and its y fov. A script names its Hmx::Object, which
                    // the RndCam's first word points to from 0x320 bytes at
                    // most before it.
                    const uint32_t object = array.arg(2).value;
                    uint32_t cam = 0u;
                    for (uint32_t back = 4u; object > 0x320u && back <= 0x320u; back += 4u)
                        if (gh2::load<uint32_t>(rdram, object - back) == object)
                            cam = object - back;
                    std::cerr << "[scenario] cam " << array.symbol(1);
                    for (uint32_t i = 0; cam != 0u && i < 16u; ++i)
                        if (i % 4u != 3u)
                            std::cerr << " " << gh2::load<float>(rdram, cam + milo::transformable::kWorld + i * 4u);
                    if (cam != 0u)
                        std::cerr << " " << gh2::load<float>(rdram, cam + milo::camera::kYFov);
                    std::cerr << std::endl;
                }
                else if (verb == "dump")
                {
                    // A frame built whole after this, so its draws have
                    // their names.
                    requestDrawDump(array.symbol(1), building().serial + 1u);
                    s_shooting = true;
                    return;
                }
                else if (verb == "songs" || verb == "setting")
                {
                    // Read by ghc.py before the run, as the folders setting
                    // or the one named.
                }
                else if (verb == "needs")
                {
                    std::string missing;
                    for (int j = 1; j < array.size(); ++j)
                        if (!games::mounted(array.symbol(j)))
                            missing += (missing.empty() ? "" : " ") + array.symbol(j);
                    if (!missing.empty())
                    {
                        std::cerr << "[scenario] SKIP: needs " << missing << std::endl;
                        quit();
                        return;
                    }
                }
                else if (verb == "mark")
                    s_mark = s_next;
                else if (verb == "again")
                    s_next = s_mark;
                else if (verb == "quit")
                {
                    quit();
                    return;
                }
                else
                    std::cerr << "[scenario] unknown step (" << verb << ")" << std::endl;
            }
            std::cerr << "[scenario] done at " << seconds() << " s" << std::endl;
            s_done = true;
        }

        std::atomic<int64_t> s_lastPoll{0}; // timeoutNow()'s ticks
        std::atomic<PS2Runtime *> s_runtime{nullptr};
        std::atomic<uint8_t *> s_rdram{nullptr};

        // The UI stops polling when the game thread blocks: say on what,
        // once, from the kernel's own view of its threads, and end the run.
        void watchdog()
        {
            static const char *const kStatus[] = {"running", "ready", "waiting", "waiting-suspended", "suspended",
                                                  "dormant"};
            static const char *const kWait[] = {"", "sleep", "sema", "eventflag", "vsync", "external", "mpeg"};
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                PS2Runtime *runtime = s_runtime.load();
                if (s_done || !runtime)
                    continue;
                // A movie holds the game thread for its whole length.
                if (moviePlaying())
                {
                    s_lastPoll = timeoutNow().time_since_epoch().count();
                    continue;
                }
                const auto idle = timeoutNow() -Clock::time_point(Clock::duration(s_lastPoll.load()));
                // Boot and screen loads pause it a few seconds.
                if (idle < std::chrono::seconds(60))
                    continue;
                const EeKernelSnapshot snapshot = runtime->eeScheduler().snapshot();
                std::cerr << "[scenario] STALL: no UI poll for 60 s at " << seconds() << " s" << std::endl;
                for (const EeThreadSnapshot &t : snapshot.threads)
                    std::cerr << std::hex << "[scenario]   thread " << std::dec << t.id << " "
                              << kStatus[static_cast<int>(t.status)] << " " << kWait[static_cast<int>(t.waitReason)]
                              << " " << t.waitId << std::hex << " pc 0x" << t.pc << " ra 0x" << t.ra << std::dec
                              << std::endl;
                // A running thread's stack, nearest first: the words that
                // point into code, as a rough backtrace, and each script
                // array there by its leading symbols.
                for (const EeThreadSnapshot &t : snapshot.threads)
                {
                    uint8_t *rdram = s_rdram.load();
                    if (t.status != EeThreadStatus::Running || !rdram || t.sp == 0u)
                        continue;
                    std::cerr << "[scenario]   stack" << std::hex;
                    int shown = 0;
                    for (uint32_t at = t.sp; at < t.sp + 0x1000u && shown < 24; at += 4u)
                        if (const uint32_t word = gh2::load<uint32_t>(rdram, at);
                            word >= 0x100000u && word < 0x3d0000u && (word & 3u) == 0u)
                            std::cerr << " 0x" << word, ++shown;
                    std::cerr << std::dec << std::endl;
                    shown = 0;
                    for (uint32_t at = t.sp; at < t.sp + 0x1000u && shown < 12; at += 4u)
                    {
                        const uint32_t array = gh2::load<uint32_t>(rdram, at);
                        if (array < 0x400000u || array >= 0x2000000u || (array & 3u))
                            continue;
                        const uint32_t nodes = gh2::load<uint32_t>(rdram, array);
                        const int count = gh2::load<int16_t>(rdram, array + 8u);
                        if (nodes < 0x400000u || nodes >= 0x2000000u || (nodes & 3u) || count < 1 || count > 64 ||
                            gh2::load<uint32_t>(rdram, nodes + 4u) != script::kSymbol)
                            continue;
                        std::cerr << "[scenario]   script {";
                        for (int i = 0; i < count && i < 4; ++i)
                        {
                            const uint32_t value = gh2::load<uint32_t>(rdram, nodes + 8u * i);
                            if (gh2::load<uint32_t>(rdram, nodes + 8u * i + 4u) != script::kSymbol || value < 0x100000u ||
                                value >= 0x2000000u)
                                break;
                            const char *text = reinterpret_cast<const char *>(getMemPtr(rdram, value));
                            std::cerr << " " << std::string(text, strnlen(text, 40));
                        }
                        std::cerr << " ...}" << std::endl;
                        ++shown;
                    }
                }
                for (const EeSemaphoreSnapshot &s : snapshot.semaphores)
                    std::cerr << "[scenario]   sema " << s.id << " count " << s.count << std::endl;
                s_done = true;
                quit();
                return;
            }
        }

        struct UiSecondsTag;
        void onSetUISeconds(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (s_clock)
            {
                const float stepped = s_clockBase + static_cast<float>(s_clockPolls) / 64.0f;
                ctx->f[12] = s_frozen ? std::min(stepped, s_uiSeconds) : stepped;
            }
            else if (s_frozen)
                ctx->f[12] = s_uiSeconds;
        }

        struct SecondsBeatTag;
        void onSetSecondsBeat(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            if (!s_frozen)
                return;
            ctx->f[12] = s_seconds;
            ctx->f[13] = s_beat;
        }

        void onUiPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            if (s_done || s_text.empty())
                return;
            s_lastPoll = timeoutNow().time_since_epoch().count();
            s_runtime = runtime;
            s_rdram = rdram;
            ++s_clockPolls;
            if (transplant::active())
            {
                // The steps were in the memory replaced. What is left is the
                // frame it draws: a shot and a dump of it, then out.
                ++s_transplantPolls;
                if (s_transplantPolls == 3)
                    requestShot(s_transplantName);
                else if (s_transplantPolls > 3 && !shotPending() && !drawDumpPending())
                {
                    quit();
                }
                return;
            }
            const R5900Context saved = *ctx;
            if (s_steps == 0u)
            {
                s_start = now();
                s_steps = script::parse(rdram, ctx, runtime, s_text);
                if (s_steps == 0u)
                {
                    std::cerr << "[scenario] FAIL: parse error" << std::endl;
                    quit();
                }
            }
            if (s_steps != 0u)
                step(rdram, ctx, runtime);
            *ctx = saved;
        }

        // UIManager::Poll, which another run's memory must not go through.
        PS2Runtime::RecompiledFunction s_poll = nullptr;
        void uiPoll(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            onUiPoll(rdram, ctx, runtime);
            if (transplant::active())
                ctx->pc = GPR_U32(ctx, 31);
            else
                s_poll(rdram, ctx, runtime);
        }
    }

    bool load(const std::string &path)
    {
        s_text.clear();
        if (!read(path, s_text))
            return false;
        // One with (record) steps records only their clips: none until the
        // first. Its steps are parsed later, by the game, so it is found here
        // by the text, outside ; comments.
        // Its (device) controllers are plugged in from the start too, as the
        // game looks for its pads at boot.
        std::istringstream lines(s_text);
        bool recording = false;
        for (std::string line; std::getline(lines, line);)
        {
            const std::string code = line.substr(0, line.find(';'));
            if (!recording && code.find("(record ") != std::string::npos)
            {
                record::stop();
                recording = true;
            }
            for (size_t at = code.find("(device "); at != std::string::npos; at = code.find("(device ", at + 1))
            {
                std::istringstream words(code.substr(at + 8));
                std::string name;
                if (words >> name)
                    addScriptedDevice(name.substr(0, name.find(')')));
            }
        }
        return true;
    }

    void install(PS2Runtime &runtime, const Addresses &addresses)
    {
        // {ghc_log ...}: each value and its type, to stderr. The game's own
        // print goes nowhere in a ship build.
        script::addCommand("ghc_log", [](const script::Call &call) -> script::Node {
            std::string line;
            for (int i = 1; i < call.size(); ++i)
            {
                const script::Node node = call.arg(i);
                line += (i > 1 ? " " : "") + text(call.rdram, node) + ":" + std::to_string(node.type);
            }
            std::cerr << "[script] " << line << std::endl;
            return {};
        });
        // {ghc_loudest}: the loudest the mix has been since the last one, in
        // thousandths of full scale: a [sound] is a cue asked for, this one heard.
        script::addCommand("ghc_loudest", [](const script::Call &) -> script::Node {
            return {static_cast<uint32_t>(synth::takePeak() * 1000.0f), script::kInt};
        });
        // {ghc_ahead_left}: the draws of a song loading behind the menus the
        // renderer has yet to upload, -1 with none loading (render/frame.h).
        // {ghc_most_made}: the most meshes and textures one frame drawing a
        // venue has uploaded since the last one asked.
        script::addCommand("ghc_ahead_left", [](const script::Call &) -> script::Node {
            return {ahead() ? static_cast<uint32_t>(aheadLeft(ahead().get())) : static_cast<uint32_t>(-1), script::kInt};
        });
        script::addCommand("ghc_most_made", [](const script::Call &) -> script::Node {
            return {mostMade().exchange(0u), script::kInt};
        });
        // {ghc_star_power player0}: that player's guitar tilted, star power
        // deployed if ready.
        script::addCommand("ghc_star_power", [](const script::Call &call) -> script::Node {
            tilt(call.rdram, call.ctx, call.runtime, call.object(1));
            return {};
        });
        s_addresses = &addresses;
        s_poll = runtime.lookupFunction(addresses.uiManagerPoll);
        runtime.replaceFunction(addresses.uiManagerPoll, &uiPoll);
        EntryHook<UiSecondsTag>::install(runtime, addresses.taskMgrSetUISeconds, onSetUISeconds);
        EntryHook<SecondsBeatTag>::install(runtime, addresses.taskMgrSetSecondsBeat, onSetSecondsBeat);
        if (!s_text.empty())
        {
            // Each sound cue as it plays, by name, as [sound] lines: what a
            // press in a menu made heard.
            struct SequencePlayTag;
            EntryHook<SequencePlayTag>::install(runtime, addresses.sequencePlay, [](uint8_t *rdram, R5900Context *ctx, PS2Runtime *) {
                const uint32_t seq = GPR_U32(ctx, 4);
                uint32_t name = ::gh2::load<uint32_t>(rdram, seq + milo::object::kName);
                if (name == 0u || name >= 0x2000000u)
                    name = ::gh2::load<uint32_t>(rdram, ::gh2::load<uint32_t>(rdram, seq) + milo::object::kName);
                std::cerr << "[sound] "
                          << (name != 0u && name < 0x2000000u ? reinterpret_cast<const char *>(rdram + name) : "?")
                          << std::endl;
            });
            std::thread(watchdog).detach();
        }
    }
}
