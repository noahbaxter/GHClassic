// The keyboard and every connected controller, read through SDL, each into
// a seat's PS2 guitar.
//
// Each poll reads every device into its actions (sdl_devices.cpp, the
// keyboard through its layout in layouts.cpp, a scenario's in
// scripted_devices.cpp), moves the seats by them (seats.cpp), or on the
// Controllers screen shows them there instead (device_screen.cpp), then
// gives each seat's port what its device holds. A seat reads one device and nothing else, so a
// controller nobody holds (a resting whammy, a drifting stick) never plays.
//
// The actions land on the RedOctane guitar's buttons (see pad.cpp for why the
// pad is one): frets R2 Circle Triangle Cross Square, the guitar slots in
// config/beatmatch_controller.dta; strum on the D-pad; star power on Select
// (force_mercury); tilt on L2, the mercury_switch GuitarController defaults
// to when the guitar config names none (kPad_L2 is 0, 0x2364d8); whammy on
// the left stick's Y pushed up, the half GetWhammyBar reads (0x236718).

#include "input.h"

#include "dev/run_log.h"
#include "dev/timing.h"
#include "host/bindings.h"
#include "host/device.h"
#include "host/device_screen.h"
#include "host/devices.h"
#include "host/layouts.h"
#include "host/menu_layer.h"
#include "host/owner.h"
#include "host/scripted_devices.h"
#include "host/sdl_devices.h"
#include "host/text_entry.h"
#include "host/seats.h"
#include "runtime/host_clock.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace gh2
{
    namespace
    {
        using namespace input;

        bool s_open = false;
        Seats s_seats; // the host thread's own
        std::atomic<bool> s_locked{false};     // a venue drawn
        std::atomic<bool> s_practicing{false}; // or practice's song up
        std::atomic<int> s_practiceSteps{0};   // arrow presses not yet taken
        bool s_arrowWas[2] = {};               // left and right, the host thread's

        // A song is up, holding the seats.
        bool songUp()
        {
            return s_locked.load(std::memory_order_relaxed) || s_practicing.load(std::memory_order_relaxed);
        }
        std::atomic<bool> s_playersStep{false};
        std::atomic<bool> s_menuJoins{false};
        std::atomic<bool> s_seatsHeld{false};
        std::atomic<int> s_dropSeat{-1};
        std::atomic<SongScreen> s_songScreen{SongScreen::kOther};
        // The seats as the last poll left them, for any thread.
        std::atomic<bool> s_away[kSeats] = {};   // a seated device not plugged in
        std::atomic<bool> s_filled[kSeats] = {}; // a device in it, for seatPlugged
        std::atomic<bool> s_standIn[kSeats] = {}; // the keyboard playing for one away
        // Its controller gone before the song: the keyboard stands in from
        // when GH2 sets the song up, so it never pauses for it.
        std::atomic<bool> s_goneBefore[kSeats] = {};
        std::atomic<uint32_t> s_trades{0};
        std::atomic<uint32_t> s_startSeats{0};

        std::mutex s_mutex;
        HostPad s_pads[kSeats];
        std::string s_seatNames[kSeats]; // for seatHas
        std::string s_seatLabels[kSeats];
        std::string s_seatDevices[kSeats]; // for seatDevice
        std::vector<Handover> s_handovers; // for takeHandovers
        bool s_seatPads[kSeats] = {};
        MenuControls s_menu;
        bool s_flying = false;
        HostFly s_fly, s_scriptedFly;
        uint64_t s_pressEventNs = 0; // the host thread's own

        // Each seat's menu buttons held as the game left a song playing for
        // a menu, which do nothing until let go: a fret held as the song
        // ended would pick on the results.
        uint16_t s_menuWait[kSeats] = {};
        // Each gamepad's left stick as a menu's up and down (menu_layer.h).
        std::map<DeviceId, StickLatch> s_stick;
        // Up and down held, as a seat's controller and the keyboard step on.
        NavRepeat s_navSeat[kSeats], s_navKeys;
        // On the game's clock, as GH2's own repeat is: a run at --speed
        // steps as fast as the game does, and a player's is real time.
        uint64_t gameMs()
        {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                             ps2x::host_clock::now().time_since_epoch())
                                             .count());
        }
        // The host thread's: the mode last poll, and the menu keys held as
        // the mode changed, which do nothing until let go: the Enter that
        // paused would pick Resume, the Escape that left the Controllers
        // screen would back out of the menu under it.
        Mode s_modeWas = Mode::kMenu;
        std::array<bool, SDL_SCANCODE_COUNT> s_keyWait{};
        // The keyboard: anything of its held last poll, and whether it plays
        // nothing until it lets go, the press that stood it in for a seat or
        // what it held as the mode changed; and whether it, not P1's seat,
        // last drove P1's menus.
        bool s_keyboardWas = false, s_keyboardQuiet = false, s_menuFromKeys = false;
        // The keyboard's mode line says pad, as the last poll outside a song
        // saw it.
        bool s_keyboardPad = false;

        // What is up, from what each part of the game says of it: the
        // Controllers screen over a song, a song over Multiplayer's screen.
        Mode currentMode()
        {
            if (controllersScreen())
                return Mode::kControllers;
            if (songUp())
                switch (s_songScreen.load(std::memory_order_relaxed))
                {
                case SongScreen::kPlaying:
                    return Mode::kPlaying;
                case SongScreen::kPaused:
                    return Mode::kPaused;
                default:
                    return Mode::kSong;
                }
            if (s_playersStep.load(std::memory_order_relaxed))
                return Mode::kPlayers;
            return s_menuJoins.load(std::memory_order_relaxed) ? Mode::kJoin : Mode::kMenu;
        }

        // Each action on a DualShock, as GH2's joypad layout takes it
        // (config/beatmatch_controller.dta, joypad): frets L2 L1 R1 R2 X,
        // star power on Select; tilt is a guitar's alone.
        constexpr uint16_t kJoypadButtons[kActionCount] = {
            pad::kL2, pad::kL1, pad::kR1, pad::kR2, pad::kCross, pad::kUp, pad::kDown, pad::kStart, pad::kSelect, 0, 0,
        };

        // The guitar's buttons, or with `joypad` a DualShock's.
        HostPad padOf(const std::array<float, kActionCount> &held, bool joypad = false)
        {
            HostPad pad;
            pad.joypad = joypad;
            for (int a = 0; a < kActionCount; ++a)
                if (held[a] > kHeld)
                    pad.pressed |= joypad ? kJoypadButtons[a] : kActions[a].button;
            pad.ly = static_cast<uint8_t>(std::lround(128.0f * (1.0f - held[kWhammy])));
            return pad;
        }

        // A guitar's buttons in a menu, green picking and red backing out;
        // with `joypad`, in a song's own menus GH2 reads as a DualShock's,
        // green as X and red as Triangle, the other frets nothing there.
        uint16_t menuButtons(uint16_t guitar, bool joypad)
        {
            if (!joypad)
                return guitar;
            constexpr uint16_t kFrets = pad::kR2 | pad::kCircle | pad::kTriangle | pad::kCross | pad::kSquare;
            return static_cast<uint16_t>((guitar & ~kFrets) | (guitar & pad::kR2 ? pad::kCross : 0) |
                                         (guitar & pad::kCircle ? pad::kTriangle : 0));
        }

        Read keyboardRead(const bool *keys)
        {
            Read r{DeviceId::keyboard(), "keyboard", DeviceKind::kKeyboard, "keyboard"};
            play(keyboardLayout(), Snapshot{}, keys, r.held);
            return r;
        }
    }

    void openInput()
    {
        // The controller keeps playing while the window is behind the
        // terminal that launched it.
        SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        {
            std::cerr << "[input] init: " << SDL_GetError() << std::endl;
            return;
        }
        loadLayouts();
        s_seats.restore(layoutFile().seats, gameMs() + 3000u);
        s_open = true;
        openDevices();
        claimControllers();
    }

    void pollInput(bool devicesChanged)
    {
        // A hidden run has no input open, but its scenario's devices play,
        // and its keys, as the keyboard.
        const bool *keys = nullptr;
        std::array<bool, SDL_SCANCODE_COUNT> scriptedKeys{};
        const bool keysScripted = input::scriptedKeys(scriptedKeys);
        // A scenario's SDL controllers play in any run, the player's only
        // in one with input open.
        const bool virtualChanged = syncVirtualControllers();
        if (!s_open && virtualChanged)
            openDevices(true);
        std::vector<Read> reads;
        const bool owner = s_open && ownsControllers();
        if (!s_open && keysScripted)
        {
            if (host::text_entry::quieting())
                host::text_entry::quiet(scriptedKeys.data());
            keys = scriptedKeys.data();
            reads.push_back(keyboardRead(keys));
        }
        if (s_open && (devicesChanged || virtualChanged))
            openDevices();
        if (!owner)
            readSdlDevices(true);
        if (s_open)
        {
            keys = SDL_GetKeyboardState(nullptr);
            if (keysScripted || host::text_entry::quieting())
            {
                for (int k = 0; k < SDL_SCANCODE_COUNT; ++k)
                    scriptedKeys[static_cast<size_t>(k)] = scriptedKeys[static_cast<size_t>(k)] || keys[k];
                if (host::text_entry::quieting())
                    host::text_entry::quiet(scriptedKeys.data());
                keys = scriptedKeys.data();
            }
            if (owner)
            {
                reads.push_back(keyboardRead(keys));
                readSdlDevices();
            }
        }
        syncScriptedDevices();
        // A window without the controllers reads none of SDL's, but a
        // scenario's. What each presses in a menu: a gamepad's fixed
        // controls, anything else its layout's (menu_layer.h).
        std::map<DeviceId, uint16_t> menuOf;
        for (Device &d : devices())
            if (d.id.backend != DeviceId::kSdl || owner || d.isVirtual)
            {
                nameControls(d);
                Read r{d.id, d.name, d.kind, d.label};
                play(d.profile, d.now, keys, r.held);
                reads.push_back(r);
                menuOf[d.id] = d.kind == DeviceKind::kGamepad && hasMenuLayer(d.now)
                                   ? gamepadMenuButtons(d.now, s_stick[d.id])
                                   : padOf(r.held).pressed;
            }
        for (Read &r : reads)
            r.buttons = padOf(r.held).pressed;

        // On the Controllers screen devices only show there. Leaving it,
        // nothing held there plays until let go: red held to leave would
        // back out of the menu under it.
        const Mode mode = currentMode();
        if (mode == Mode::kControllers)
            screenPoll(reads, keys, s_modeWas != Mode::kControllers, s_seats, gameMs());
        s_seats.leave(s_dropSeat.exchange(-1, std::memory_order_relaxed));
        s_seats.seat(reads, mode, gameMs(), s_seatsHeld.load(std::memory_order_relaxed));
        if (s_modeWas == Mode::kControllers && mode != Mode::kControllers)
            s_seats.letGoAll();

        // A window without the controllers reads none, and pauses for none.
        s_seats.follow(reads, s_open && !owner);
        // Each seat's device this poll, none while it is away.
        const Read *seated[kSeats] = {};
        for (const Read &r : reads)
            if (const int seat = s_seats.seatOf(r.id); seat >= 0)
                seated[seat] = &r;

        // What each player plays a song on, for scores filed by it later.
        if (inSong(mode) && !inSong(s_modeWas))
            for (int seat = 0; seat < kSeats; ++seat)
                if (seated[seat])
                    std::cerr << "[input] song: P" << seat + 1 << " on " << kindName(seated[seat]->kind) << std::endl;

        // Each seat's mode, pad or guitar, as its controller sits (seats.h).
        // GH2 reads a seat in pad mode as a DualShock only in a song: its
        // menus answer the guitar whatever holds it.
        s_seats.setModes(reads, songUp());
        // The keyboard alone in P1's seat plays by its own mode line, kept
        // through a song as a seat's is.
        if (!songUp() && keyboardPlaysPad() != s_keyboardPad)
        {
            s_keyboardPad = !s_keyboardPad;
            std::cerr << "[input] keyboard: " << (s_keyboardPad ? "pad" : "guitar") << " mode" << std::endl;
        }
        // A device just seated, or just off the Controllers screen, plays
        // from when it lets go of what it held. Anywhere but a song playing
        // it is in a menu, where its green picks and red backs out, a song's
        // own menus too. Up and down step but on the breakdown (input.h).
        const bool stepped = s_songScreen.load(std::memory_order_relaxed) != SongScreen::kBreakdown;
        HostPad pads[kSeats];
        for (int seat = 0; seat < kSeats; ++seat)
        {
            const bool keyboardAlone = seat == 0 && s_seats[0].none() && s_keyboardPad;
            const bool joypad = (s_seats.pad(seat) || keyboardAlone || (seat == 0 && run_log::replayingGamepad())) && songUp();
            if (seated[seat] && !s_seats.holding(*seated[seat]))
            {
                pads[seat] = padOf(seated[seat]->held, joypad);
                if (mode != Mode::kPlaying)
                {
                    uint16_t menu = menuOf[seated[seat]->id];
                    if (stepped)
                        menu = navRepeat(menu, gameMs(), s_navSeat[seat]);
                    if (s_modeWas == Mode::kPlaying)
                        s_menuWait[seat] = menu;
                    s_menuWait[seat] &= menu;
                    pads[seat].pressed = menuButtons(static_cast<uint16_t>(menu & ~s_menuWait[seat]), joypad);
                }
            }
            pads[seat].joypad = joypad;
        }

        // P1's seat pressed something in a menu itself: its prompts again.
        if (pads[0].pressed != 0u)
            s_menuFromKeys = false;
        // The keyboard drives P1, or mid-song the first seat whose controller
        // is gone, whose pause it is. A press there stands it in for that
        // controller until it is back, and plays nothing itself.
        int to = 0;
        if (inSong(mode))
            for (int seat = 0; seat < kPlayers; ++seat)
                if (s_seats.away(seat))
                {
                    to = seat;
                    break;
                }
        for (int seat = 0; seat < kSeats; ++seat)
        {
            if (!inSong(mode))
                s_goneBefore[seat].store(seat < kPlayers && s_seats.away(seat), std::memory_order_relaxed);
            if (!inSong(mode) || !s_seats.away(seat))
                s_standIn[seat].store(false, std::memory_order_relaxed);
            else if (s_goneBefore[seat].load(std::memory_order_relaxed))
                s_standIn[seat].store(true, std::memory_order_relaxed);
        }
        // The keyboard in a menu, on the port it drives, reads its menu keys
        // and never its layout (menu_layer.h). In a song its layout plays and
        // only Esc (as Start) is one of these.
        const std::vector<MenuKey> menuKeys = keyboardMenuKeys();
        for (const Read &r : reads)
            if (r.keyboard())
            {
                bool any = std::any_of(r.held.begin(), r.held.end(), [](float h) { return h > kHeld; });
                for (const MenuKey &k : menuKeys)
                    any = any || keys[k.key];
                if (any && !s_keyboardWas && inSong(mode) && s_seats.away(to) &&
                    !s_standIn[to].load(std::memory_order_relaxed))
                {
                    s_standIn[to].store(true, std::memory_order_relaxed);
                    s_keyboardQuiet = true;
                    std::cerr << "[input] P" << to + 1 << ": keyboard, standing in" << std::endl;
                }
                // A fresh press on P1's menus: the help bar names its keys.
                if (any && !s_keyboardWas && to == 0)
                    s_menuFromKeys = true;
                s_keyboardWas = any;
                // Nor does what it holds as the mode changes: the Enter that
                // resumed would pause again, as Start.
                if (any && mode != s_modeWas)
                    s_keyboardQuiet = true;
                if (!any)
                    s_keyboardQuiet = false;
                if (s_keyboardQuiet)
                    break;

                // Its layout in a song playing; in a menu only its menu keys.
                HostPad &port = pads[to];
                if (mode == Mode::kPlaying)
                {
                    const HostPad own = padOf(r.held, port.joypad);
                    port.pressed |= own.pressed;
                    port.ly = std::min(port.ly, own.ly);
                }
                // Its menu keys. In a song playing only its Esc, as Start,
                // and in the song's pause menu Esc is Start too. Up and down
                // repeat sooner (menu_layer.h).
                uint16_t nav = 0;
                for (const MenuKey &k : menuKeys)
                {
                    const bool esc = k.key == SDL_SCANCODE_ESCAPE;
                    if (mode != s_modeWas && keys[k.key])
                        s_keyWait[k.key] = true;
                    if (mode == Mode::kPlaying && !esc)
                        continue;
                    if (!keys[k.key])
                        s_keyWait[k.key] = false;
                    else if (!s_keyWait[k.key])
                    {
                        // And on the splash, green's key (Enter) is Start.
                        const bool splashGreen = s_songScreen.load(std::memory_order_relaxed) == SongScreen::kSplash &&
                                                 k.bit == kActions[kGreen].button;
                        const uint16_t bit = (esc && (mode == Mode::kPlaying || mode == Mode::kPaused)) || splashGreen
                                                 ? static_cast<uint16_t>(pad::kStart)
                                                 : menuButtons(k.bit, port.joypad);
                        (k.bit == pad::kUp || k.bit == pad::kDown ? nav : port.pressed) |= bit;
                    }
                }
                port.pressed |= stepped ? navRepeat(nav, gameMs(), s_navKeys) : nav;
            }
        s_modeWas = mode;
        if (mode == Mode::kControllers)
            for (HostPad &pad : pads)
                pad = HostPad{.joypad = pad.joypad};

        // A window without the controllers, a scripted one's among them,
        // leaves last run's seats alone.
        if (owner)
            if (const auto saved = s_seats.takeSaved(); saved && !writeSeats(bindingFilePath(), *saved))
                std::cerr << "[input] could not write " << bindingFilePath() << std::endl;
        for (int seat = 0; seat < kSeats; ++seat)
        {
            s_away[seat].store(s_seats.away(seat), std::memory_order_relaxed);
            s_filled[seat].store(!s_seats[seat].none(), std::memory_order_relaxed);
        }
        s_trades.store(s_seats.trades(), std::memory_order_relaxed);
        s_startSeats.store(s_seats.startSeats(), std::memory_order_relaxed);

        // Read every poll, so the travel from before a flight is not its
        // first step.
        float mouseX = 0.0f, mouseY = 0.0f;
        if (s_open)
            SDL_GetRelativeMouseState(&mouseX, &mouseY);
        MenuControls menu;
        // The keyboard, last to drive P1, never takes the seat: its keys
        // shown while it is what was used.
        const Device *p1 = seated[0] && !s_menuFromKeys ? deviceById(seated[0]->id) : nullptr;
        if (p1)
            menu.kind = p1->kind;
        // The help bar names what a menu reads: the fixed controls of a
        // gamepad or the keyboard, else the guitar's layout.
        if (!p1)
            menu.shown = keyboardMenuShown();
        else if (p1->kind == DeviceKind::kGamepad && hasMenuLayer(p1->now))
            menu.shown = gamepadMenuShown(p1->gamepad);
        else
            for (int a = 0; a < kActionCount; ++a)
                if (!p1->profile[static_cast<size_t>(a)].empty())
                    menu.shown[static_cast<size_t>(a)] = shown(p1->gamepad, p1->profile[static_cast<size_t>(a)].front());
        std::lock_guard<std::mutex> lock(s_mutex);
        s_menu = menu;
        const std::array<std::string, kSeats> devicesWas = std::to_array(s_seatDevices);
        for (int seat = 0; seat < kSeats; ++seat)
        {
            const bool keyboard = !seated[seat] && (s_standIn[seat].load(std::memory_order_relaxed) ||
                                                    (seat == 0 && s_seats[0].none()));
            s_seatNames[seat] = seated[seat] ? seated[seat]->name : keyboard ? "keyboard" : "";
            s_seatLabels[seat] = seated[seat] ? seated[seat]->label : keyboard ? "keyboard" : "";
            s_seatDevices[seat] = !s_seats[seat].none() ? s_seats[seat].text()
                                  : seat == 0         ? DeviceId::keyboard().text()
                                                      : "";
            s_seatPads[seat] = s_seats.pad(seat);
            // Another device in a seat straight from one, not from another
            // seat: the seat's player on another controller, who stays who
            // they are (takeHandovers). A seat traded is its players moving.
            const std::string &was = devicesWas[static_cast<size_t>(seat)], &now = s_seatDevices[seat];
            if (!was.empty() && !now.empty() && was != now &&
                std::find(devicesWas.begin(), devicesWas.end(), now) == devicesWas.end() && s_handovers.size() < 64)
                s_handovers.push_back({was, now});
        }
        // Stamped halfway between this poll and the last: right on average.
        static uint64_t polledBefore = 0;
        const uint64_t polledNs = SDL_GetTicksNS();
        const uint64_t changedNs = polledBefore ? polledBefore + (polledNs - polledBefore) / 2u : polledNs;
        polledBefore = polledNs;
        for (int seat = 0; seat < kSeats; ++seat)
        {
            pads[seat].changes = s_pads[seat].changes;
            pads[seat].changeCount = s_pads[seat].changeCount;
            pads[seat].polledNs = polledNs;
            if (pads[seat].pressed != s_pads[seat].pressed)
                pads[seat].changes[pads[seat].changeCount++ % HostPad::kChanges] = {changedNs, pads[seat].pressed};
        }
        HostPad &pad = pads[0];
        pad.pressCount = s_pads[0].pressCount;
        pad.pressEventNs = s_pads[0].pressEventNs;
        pad.pressPollNs = s_pads[0].pressPollNs;
        if (timing::on() && (pad.pressed & ~s_pads[0].pressed))
        {
            ++pad.pressCount;
            pad.pressPollNs = timing::now();
            // An event from before the last poll is another press's.
            pad.pressEventNs = s_pressEventNs > s_pads[0].pressPollNs ? s_pressEventNs : 0u;
            if (pad.pressEventNs != 0u)
                timing::span(timing::kEventToPoll, pad.pressEventNs, pad.pressPollNs);
        }
        std::copy(std::begin(pads), std::end(pads), std::begin(s_pads));
        // Practice's speed stepped on the arrows as it plays, which no
        // layout plays: each press one step (takePracticeSteps).
        if (keys)
            for (int i = 0; i < 2; ++i)
            {
                const bool down = keys[i == 0 ? SDL_SCANCODE_LEFT : SDL_SCANCODE_RIGHT];
                if (down && !s_arrowWas[i] && mode == Mode::kPlaying && s_practicing.load(std::memory_order_relaxed))
                    s_practiceSteps.fetch_add(i == 0 ? -1 : 1, std::memory_order_relaxed);
                s_arrowWas[i] = down;
            }
        if (s_flying && keys)
        {
            s_fly.right = (keys[SDL_SCANCODE_D] ? 1.0f : 0.0f) - (keys[SDL_SCANCODE_A] ? 1.0f : 0.0f);
            s_fly.forward = (keys[SDL_SCANCODE_W] ? 1.0f : 0.0f) - (keys[SDL_SCANCODE_S] ? 1.0f : 0.0f);
            s_fly.fast = keys[SDL_SCANCODE_LSHIFT];
            s_fly.rollLeft = keys[SDL_SCANCODE_Q];
            s_fly.rollRight = keys[SDL_SCANCODE_E];
            s_fly.mouseX += mouseX;
            s_fly.mouseY += mouseY;
        }
    }

    void notePressEvent(uint64_t ns)
    {
        s_pressEventNs = ns;
    }

    void closeInput()
    {
        if (!s_open)
            return;
        closeDevices();
        SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
        s_open = false;
        std::lock_guard<std::mutex> lock(s_mutex);
        std::fill(std::begin(s_pads), std::end(s_pads), HostPad{});
    }

    HostPad hostPad(int seat)
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return seat >= 0 && seat < kSeats ? s_pads[seat] : HostPad{};
    }

    bool seatPlugged(int seat)
    {
        if (seat < 0 || seat >= kSeats)
            return false;
        // A seated device gone mid-song: GH2 pauses for it until it is back,
        // or the keyboard stands in. Outside one the next press takes the
        // seat instead.
        if (songUp() && s_away[seat].load(std::memory_order_relaxed))
            return s_standIn[seat].load(std::memory_order_relaxed) ||
                   s_goneBefore[seat].load(std::memory_order_relaxed);
        // P1's port always reads a guitar, so a menu answers before anyone
        // has pressed; the rest read one once a player sits there, which is
        // when GH2 offers Multiplayer.
        return seat == 0 || s_filled[seat].load(std::memory_order_relaxed);
    }

    void lockSeats(bool locked)
    {
        s_locked.store(locked, std::memory_order_relaxed);
    }

    void practicing(bool on)
    {
        s_practicing.store(on, std::memory_order_relaxed);
    }

    int takePracticeSteps()
    {
        return s_practiceSteps.exchange(0, std::memory_order_relaxed);
    }

    void songScreen(SongScreen screen)
    {
        s_songScreen.store(screen, std::memory_order_relaxed);
    }

    bool seatHas(int seat, const std::string &name)
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return seat >= 0 && seat < kSeats && !name.empty() && s_seatNames[seat] == name;
    }

    input::MenuControls input::menuControls()
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return s_menu;
    }

    std::string seatLabel(int seat)
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return seat >= 0 && seat < kSeats ? s_seatLabels[seat] : std::string();
    }

    std::string seatDevice(int seat)
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return seat >= 0 && seat < kSeats ? s_seatDevices[seat] : std::string();
    }

    std::vector<Handover> takeHandovers()
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return std::exchange(s_handovers, {});
    }

    bool seatPad(int seat)
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return seat >= 0 && seat < kSeats && s_seatPads[seat];
    }

    void setPlayersStep(bool on)
    {
        s_playersStep.store(on, std::memory_order_relaxed);
    }

    void setMenuJoins(bool on)
    {
        s_menuJoins.store(on, std::memory_order_relaxed);
    }

    uint32_t seatTrades()
    {
        return s_trades.load(std::memory_order_relaxed);
    }

    void holdSeats(bool held)
    {
        s_seatsHeld.store(held, std::memory_order_relaxed);
    }

    void dropSeat(int seat)
    {
        s_dropSeat.store(seat, std::memory_order_relaxed);
    }

    uint32_t startSeats()
    {
        return s_startSeats.load(std::memory_order_relaxed);
    }

    void setFlying(bool flying)
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_flying = flying;
        s_fly = HostFly{};
    }

    bool flying()
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        return s_flying;
    }

    HostFly takeFly()
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        HostFly fly = s_fly;
        fly.right = std::clamp(fly.right + s_scriptedFly.right, -1.0f, 1.0f);
        fly.forward = std::clamp(fly.forward + s_scriptedFly.forward, -1.0f, 1.0f);
        fly.mouseX += s_scriptedFly.mouseX;
        fly.mouseY += s_scriptedFly.mouseY;
        fly.fast |= s_scriptedFly.fast;
        fly.rollLeft |= s_scriptedFly.rollLeft;
        fly.rollRight |= s_scriptedFly.rollRight;
        s_fly.mouseX = s_fly.mouseY = 0.0f;
        s_scriptedFly.mouseX = s_scriptedFly.mouseY = 0.0f;
        return fly;
    }

    void setScriptedFly(const HostFly &fly)
    {
        std::lock_guard<std::mutex> lock(s_mutex);
        s_scriptedFly = fly;
    }
}
