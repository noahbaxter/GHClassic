> [!NOTE]
> GH Classic is in active development. Expect bugs, missing features and things changing between releases.

# Guitar Hero Classic

![Guitar Hero II running in GH Classic](assets/gameplay.gif)

**Guitar Hero Classic** is a modded recompilation of Guitar Hero II for the PS2 that runs natively on Windows, macOS and Linux. It aims to create the most streamlined experience for playing all 3 of the classic Harmonix Guitar Hero games in a single package with minimal setup required.

[![Join the Discord](https://img.shields.io/badge/Join_the_Discord-5865F2?logo=discord&logoColor=white&style=for-the-badge)](https://discord.gg/EtQcnHqn3)

## Features

- Fully playable campaigns for Guitar Hero, Guitar Hero 2 (both on PS2 and Xbox 360) and GH80s
- Swap between the note engine of GH2, or GH1 if you really hate yourself
- Online leaderboards
- Quickplay mixing featuring every song from every game, for every character skin, with every guitar, in every venue
- Custom songs from Clone Hero charts, with taps, opens, extended sustains and a generated band and venue
- Practice mode and song speedups for every song
- Player profiles and local multiplayer
- Custom Vulkan rendering engine lets you play with the PS2's original look, the Xbox 360's, or anything in between
- Any resolution, uncapped frame rate, plus MSAA, TAA, and mipmaps
- Modern QOL improvements like note streaks, custom note speed and highway lengths, independent A/V sync, and more!
- Autodetects guitar, gamepad, and keyboard controls
- Photo mode

## Requirements
- Legally obtained disc images for the following games in `.chd`, `.iso` or `.bin`:
  - **Required:**
    - Guitar Hero II (PS2), USA (SLUS-21447) or Europe/Australia (SLES-54442)
  - **Optional, any region:**
    - Guitar Hero (PS2)
    - Guitar Hero II (360)
    - Guitar Hero Encore: Rocks the 80s (PS2)
- A GPU with Vulkan support

## Install

Grab the latest [Releases](https://github.com/noahbaxter/GHClassic/releases).

- **Windows and Linux:** unzip the portable folder install anywhere and put your disc images in the `PUT_DISC_HERE` folder beside the game. Windows will show a SmartScreen prompt the first time since the exe is unsigned: More info, then Run anyway.
- **macOS:** open the disk image and drag GH Classic to Applications. Run it once and it opens the folder your disc images go in (`~/Library/Application Support/GHClassic/PUT_DISC_HERE`).

### Game files

Everything GHC needs is stored in one folder. Windows and Linux are portable installs, so just place the extracted zip anywhere you want. On macOS it's at `~/Library/Application Support/GHClassic`.

| Item             | Description                               |
| ---------------- | ----------------------------------------- |
| `PUT_DISC_HERE/` | Your disc images                          |
| `settings.ini`   | Every setting, includes some not in menus |
| `input.ini`      | Controller bindings                       |
| `save.bin`       | Profiles, scores and every band's progress |
| `state.ini`      | Last picked song, setlist and menus       |
| `songs/`         | Custom song index, and `badsongs.txt` listing charts that failed to load |
| `GHClassic.log`  | The last session's log, for bug reports   |

## Controls

|            | Keyboard            | Gamepad           |
| ---------- | ------------------- | ----------------- |
| Frets      | `1` `2` `3` `4` `5` | L2 L1 R1 R2 Cross |
| Strum      | Up, Down            | D-pad up, down    |
| Start      | Enter               | Start             |
| Star power | Right Shift         | Select            |
| Whammy     |                     | Left stick up     |

### Menus

|                     | Keyboard     | Gamepad                    |
| ------------------- | ------------ | -------------------------- |
| Move                | Up, Down     | D-pad/left stick up, down  |
| Select (green)      | Enter, Space | A                          |
| Back (red)          | Esc          | B                          |
| Yellow              | `3`          | Y                          |
| Blue                | `4`          | X                          |
| Orange              | `5`          | LB                         |
| Start               | Tab          | Start                      |
| Select (star power) | Shift        | Back                       |

Menu controls can be rebound in `input.ini` under `[menu keyboard]` and `[menu gamepad]`.

Any device can play in pad mode, where a fret press strums on its own, from the Controllers screen's MODE row (Options > Settings), keyboard included.

Certain guitars with built-in profiles should auto detect: PS3, Wii (through a raphnet adapter), Xbox 360, Rock Band 4 and World Tour PC. Anything else can be remapped in-game.

There's also `input.ini` that lists every device's current bindings, which sits beside the game on Windows and Linux, and in `~/Library/Application Support/GHClassic` on macOS.
Fullscreen is `Cmd+F` on macOS, `F11` elsewhere.

## FAQ

**Is this an emulator?**

Nope, it's the original Guitar Hero II for PS2 recompiled to run natively on your computer, plus a mod that merges all the classic games into one. This repository does not contain any game assets so you must bring your legally ripped disc images.

**Why is this better than an emulator?**

Because GHC is a native executable for macOS, Windows and Linux, it can bypass many limitations of the PS2 hardware (even when emulated). Inputs are read every 1ms regardless of the now uncapped framerate, it supports any resolution, and most loading screens have been fully removed. It also enables me to create several features that would be impossible with a simple romhack like online leaderboards, drop in custom songs with automatic venue animations, the mixing and matching of songs, characters and venues from multiple games, and more.

**Which games can you play? What games will you add?**

GHC requires GH2 but it also supports GH1, GH2 for Xbox 360 and GH80s if you provide the extra disc images. In the future I plan to support GH3 and possibly Aerosmith. I have no plans to support GHWT and later or any of the Rock Band games at this time.

**Did you use AI?**

Yes, most of the code was written with coding agents. All of it has been reviewed by me and my goal is to keep a human readable and maintainable codebase. No art or audio assets are generative AI. All text that anyone would read here or in game was written by me.

**How were new art assets created or modified?**

The majority of art assets are read off the disc and left as is. Some new assets have been modified with GIMP, traced as SVGs, or generated/modified through PIL scripts.

## Building from source

Needs Git, Python 3.11+, and Xcode Command Line Tools on macOS. Linux also needs a C++ compiler and SDL's build headers (Fedora below; on Bazzite or SteamOS, build in a distrobox).

```sh
git clone --recurse-submodules https://github.com/noahbaxter/GHClassic.git && cd GHClassic
scripts/play.sh "/path/to/Guitar Hero II (USA).iso"   # scripts\play.cmd on Windows
```

What it's built from, and what to update when, is in [DEPENDENCIES.md](DEPENDENCIES.md).

<details><summary>Linux packages (Fedora)</summary>

```sh
sudo dnf install gcc-c++ libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXfixes-devel libXi-devel libXScrnSaver-devel libXtst-devel libXinerama-devel libxkbcommon-devel wayland-devel wayland-protocols-devel mesa-libGL-devel mesa-libEGL-devel libdrm-devel mesa-libgbm-devel libdecor-devel alsa-lib-devel pulseaudio-libs-devel pipewire-devel dbus-devel ibus-devel systemd-devel libusb1-devel
```
</details>

## Credits

This project is built on top of a lot of excellent work by others. Please give most of the credit to these fine folk.

- [PS2Recomp](https://github.com/ran-j/PS2Recomp) ([fork](https://github.com/noahbaxter/PS2Recomp/tree/ghrecomp))
- [luisfelipe1004](https://github.com/luisfelipe1004): [performance patches](https://github.com/noahbaxter/GHClassic/compare/a04cdbfc...d3485bef) for steady frame pacing
- Project Deluge: debug builds of GH1, GH2 and Rocks the 80s that the function names come from, matched onto the retail executable
- [MiloHax](https://github.com/hmxmilohax): those builds collected ([milo-executable-library](https://github.com/hmxmilohax/milo-executable-library)), menu script references ([milo-script-library](https://github.com/hmxmilohax/milo-script-library)), and [gh2-calibration-fix](https://github.com/hmxmilohax/gh2-calibration-fix)
- [PCSX2](https://github.com/PCSX2/pcsx2) and [psx-spx](https://psx-spx.consoledev.net/): SPU2 reference code/reverb coefficients
- [ps2tek](https://github.com/PSI-Rockin/ps2tek): PS2 hardware reference
- [ps2sdk](https://github.com/ps2dev/ps2sdk) and mymc: memory card format, sound library names
- [libchdr](https://github.com/rtissera/libchdr): reading `.chd` disc images
- [Redump](http://redump.org/): disc hashes the images are checked against
- ["Silent Hill 3 Ps2 Game cover"](https://skfb.ly/oR9ZT) by eyewideasca, [CC-BY 4.0](https://creativecommons.org/licenses/by/4.0/): the campaign picker's game case
- [generalrose](https://www.steamgriddb.com/grid/681069) and [David0Mario](https://www.steamgriddb.com/logo/59969) on SteamGridDB: the icon's GH2 cover art and GH1 logo
- [Staszek Szybki Jest](https://commons.wikimedia.org/wiki/File:Simple_gold_crown.svg) on Wikimedia Commons: the full combo crown (public domain)
- [TMS7-Production](https://www.deviantart.com/tms7-production/art/Project-DDR-Judgements-1372219855) on DeviantArt: inspiration for the DDR-like judgement popups

## License

GPL-3.0, see [LICENSE](LICENSE).

This is an unofficial fan project, not affiliated with or endorsed by Activision, Harmonix or RedOctane. Guitar Hero and all related names, marks and games belong to their owners. This repository does not include any game assets. You need your own copy of the game to build or play it.