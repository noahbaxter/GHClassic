#!/usr/bin/env python3
"""Every settings page and settings list, each screen once with the states that
show it, on labelled sheets in review/<branch>/<date>_<time>_settings/.

    tools/settings_sheets.py [--res 1080p]

Two hidden, muted boots side by side walk them all, one controller's pages
(settings_sheets/walk.dta) and two's (walk_two.dta), on the game's clock
stepped a frame at a time, so two runs of one build come out alike. Needs a
built game and the GH1 disc. A sheet is four screens. The walk jumps straight to each screen: it shows how a page lays out,
not that its buttons work.
"""
import argparse
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import ghc

HERE = Path(__file__).resolve().parent
LOOKS = [("gh2", "GH2"), ("gh1", "GH1")]
# Each group's pages, in the walk's shot names, two to a sheet.
SONG = [("pause", "Pause menu"), ("settings", "Settings list"), ("audio", "Audio"), ("video", "Video"),
        ("hud", "HUD"), ("highway", "Highway"), ("controllers", "Controllers"), ("lag", "Calibration")]
GROUPS = [
    ("main_menu", "Main menu", "main",
     [("options", "Options"), ("settings", "Options, settings list"), ("audio", "Audio"), ("video", "Video"),
      ("gameplay", "Gameplay"), ("hud", "HUD"), ("highway", "Highway"), ("controllers", "Controllers"),
      ("lag", "Calibration"), ("start_menu", "Select (profile) menu"), ("profiles", "Profile list")]),
    ("quickplay", "Quickplay, in song", "quickplay", SONG),
    ("career", "Career, in song", "career", SONG),
    ("practice", "Practice", "practice",
     [("pause", "Pause menu"), ("settings", "Settings list"), ("audio", "Audio"), ("video", "Video"),
      ("hud", "HUD"), ("highway", "Highway"), ("page", "Practice page"), ("controllers", "Controllers"),
      ("lag", "Calibration")]),
    ("two_players", "Two players, P2 pausing", "two", SONG + [
        ("hud_menu", "P2's HUD, from the main menu"), ("highway_menu", "P2's Highway, from the main menu"),
        ("start_menu", "P2's Start menu")]),
]
MODES = {"main": "main menu", "quickplay": "quickplay", "career": "career", "practice": "practice",
         "two": "two players"}
TAKEN = {(prefix, page) for _, _, prefix, pages in GROUPS for page, _ in pages}
# The sheets: the menus out of a song, then a song's.
SECTIONS = [
    ("main_menu", ["main"], GROUPS[0][3]),
    ("in_song", ["quickplay", "career", "practice", "two"],
     [("pause", "Pause menu"), ("settings", "Settings list"), ("audio", "Audio"), ("video", "Video"),
      ("hud", "HUD"), ("highway", "Highway"), ("page", "Practice page"), ("controllers", "Controllers"),
      ("lag", "Calibration"), ("start_menu", "P2's Select menu")]),
]


def looks_alike(shots, keys, by_venue):
    """The shots in keys, (prefix, look) each, gathered into the ones that
    show one screen: by the middle of the picture, where the page is, or for a
    page drawn over the venue (by_venue) by look and player count."""
    from PIL import Image, ImageChops, ImageStat

    found = []
    for prefix, look, png in keys:
        if by_venue:
            mark = (look, prefix == "two")
            same = next((f for f in found if f[0] == mark), None)
        else:
            im = Image.open(png).convert("L")
            w, h = im.size
            mark = im.crop((w * 3 // 10, h * 17 // 100, w * 7 // 10, h * 8 // 10)).resize((192, 108))
            same = next((f for f in found if ImageStat.Stat(ImageChops.difference(mark, f[0])).mean[0] < 6), None)
        if same:
            same[1].append((prefix, look, png))
        else:
            found.append((mark, [(prefix, look, png)]))
    return [members for _, members in found]


def states(members):
    """Where a screen shows, as "GH2 and GH1: quickplay, career"."""
    where = {}
    for prefix, look, _ in members:
        where.setdefault(prefix, []).append(look.upper())
    by_looks = {}
    for prefix, looks in where.items():
        by_looks.setdefault(" and ".join(sorted(set(looks), reverse=True)), []).append(MODES[prefix])
    return "; ".join(f"{looks}: {', '.join(modes)}" for looks, modes in by_looks.items())


def sheets(shots, out):
    """Each screen once, captioned with every state that shows it, four to a
    sheet; the names of any the walk did not take."""
    from PIL import Image, ImageDraw, ImageFont

    missing = []
    count = 0
    for slug, prefixes, pages in SECTIONS:
        panels = []
        for page, name in pages:
            keys = []
            for prefix in prefixes:
                if (prefix, page) not in TAKEN:
                    continue
                for look, _ in LOOKS:
                    png = shots / f"{prefix}-{page}-{look}.png"
                    if png.exists():
                        keys.append((prefix, look, png))
                    else:
                        missing.append(png.stem)
            for members in looks_alike(shots, keys, page in ("highway", "hud") and slug == "in_song"):
                panels.append((name, members))
        for n in range(0, len(panels), 4):
            four = panels[n:n + 4]
            images = [Image.open(members[0][2]).convert("RGB") for _, members in four]
            w, h = images[0].size
            gap, caption = 16, h // 9
            sheet = Image.new("RGB", (2 * w + 3 * gap, (len(four) + 1) // 2 * (h + caption + gap) + gap),
                              (40, 40, 40))
            draw = ImageDraw.Draw(sheet)
            title = ImageFont.load_default(size=caption * 4 // 10)
            small = ImageFont.load_default(size=caption * 3 // 10)
            for i, ((name, members), image) in enumerate(zip(four, images)):
                x, y = gap + i % 2 * (w + gap), gap + i // 2 * (h + caption + gap)
                sheet.paste(image, (x, y))
                draw.text((x + w // 2, y + h + caption // 4), name, font=title, fill=(255, 220, 60), anchor="mm")
                draw.text((x + w // 2, y + h + caption * 7 // 10), states(members), font=small,
                          fill=(255, 255, 255), anchor="mm")
            sheet.save(out / f"{slug}_{n // 4 + 1}.png")
            count += 1
    return count, missing


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--res", default="1080p")
    args = parser.parse_args()
    ghc.ensure_venv()
    if Path(sys.prefix).resolve() != ghc.VENV.resolve():
        return subprocess.run([str(ghc.VENV_PYTHON), __file__, *sys.argv[1:]]).returncode

    stamp = time.strftime("%Y-%m-%d_%H%M%S")
    started = time.time()

    def walk(name):
        out = ghc.ROOT / "runs" / f"{stamp}_settings_{name}"
        ghc.arm(out, HERE / "settings_sheets" / f"{name}.dta", None, 900, shot_every=1 << 30, res=args.res,
                env=env, record=out / "clips")
        log = (out / "run.log").read_text(errors="replace")
        bad = re.findall(r"\[scenario\] ((?:FAIL|STALL|SKIP).*)", log)
        if not re.search(r"^\[scenario\] \S+ s: \(quit\)", log, re.M):
            bad.append("ended before its last step")
        return out, [f"{name}: {line} (log {out / 'run.log'})" for line in bad]

    # Before going parallel: finding the disc can build libchdr.
    env = ghc.tool_env()
    ghc.find_disc(env)
    with ThreadPoolExecutor(2) as pool:
        runs = list(pool.map(walk, ["walk", "walk_two"]))

    shots = runs[0][0] / "shots"
    for png in (runs[1][0] / "shots").glob("*.png"):
        png.replace(shots / png.name)
    bad = [line for _, lines in runs for line in lines]
    folder = ghc.review_set("settings")
    count, missing = sheets(shots, folder)
    print(f"{round(time.time() - started)}s, {count} sheets in {folder}")
    if missing:
        print("not taken:", " ".join(missing))
    for line in bad:
        print(line)
    return 1 if bad or missing else 0


if __name__ == "__main__":
    sys.exit(main())
