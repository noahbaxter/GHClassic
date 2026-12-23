#!/usr/bin/env python3
"""Every popup the HUD shows, with the judgement label held at its largest and
the widest ms numbers up, on labelled sheets in review/<branch>/<date>_<time>_popups/.

    tools/popup_sheets.py [--res 1080p]

One hidden, muted boot a mode, look and aspect, four side by side, on the
game's clock stepped a frame at a time. Needs a built game and the GH1 disc. A
sheet is one popup in one look and aspect, a mode a panel. Each popup is shot
once, mid animation, and forced by script: it shows what covers what, not when
the game shows it.
"""
import argparse
import re
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import ghc

# Each mode's name and players.
MODES = [("quickplay", "One player", 1), ("multi_vs", "Face-Off", 2), ("multi_fo", "Pro Face-Off", 2),
         ("multi_coop", "Co-op", 2)]
LOOKS = [("gh2", "GH2"), ("gh1", "GH1"), ("gh80s", "80s")]
ASPECTS = [("16x9", "16:9"), ("4x3", "4:3")]
# In the order a boot forces them: the two that end the song last.
POPUPS = [("ready", "Star power ready", 0.2), ("streak", "Note streak", 0.5), ("deployed", "Star power deployed", 1.0),
          ("no_fail", "Song failed, no fail on", 0.5), ("win", "You rock", 0.5), ("failed", "Song failed", 0.5)]


def forced(mode, players):
    """Each popup's script."""
    coop = mode == "multi_coop"
    seats = ["kPlayerShared"] if coop else [str(p) for p in range(players)]
    if coop:
        streak = "{set $note_streak_band 1000}{note_streak_show kPlayerShared note_streak_band}"
    else:
        streak = "".join(f"{{set $note_streak_{p} 1000}}{{note_streak_show {p} {{note_streak_token note_streak_{p}}}}}"
                         for p in range(players))
    devices = ("guitar", "guitar2")[:players]
    # Co-op's deploys with both guitars up together.
    deployed = ("".join(f"{{player{p} fill_star_power}}" for p in range(players)) + "\n(wait 0.3)\n"
                + "".join(f"(hold {d} star_power)" for d in devices) + "(wait 0.2)"
                + "".join(f"(release {d} star_power)" for d in devices))
    failed = "{hud show_message kPlayerShared song_failed}"
    return {
        "ready": "".join(f"{{hud show_message {s} star_ready}}" for s in seats),
        "streak": streak,
        "deployed": deployed,
        "no_fail": failed,
        # As hud_panel.dta's game_won_msg and game_lost do them.
        "win": "{hud on_game_over}{hud set_win_showing TRUE}",
        "failed": "{hud set_win_showing FALSE}{hud on_game_over}" + failed,
    }


def scenario(mode, players, look, aspect):
    lines = [f"#include {ghc.ROOT}/scenarios/common/first_boot.dta", "(needs gh1)", "(record off)",
             "(setting judgement_ms true)", "(setting note_streak true)"]
    if aspect == "4x3":
        lines.append("(setting widescreen false)")
    lines += ["(device guitar)"] + (["(device guitar2)"] if players == 2 else [])
    lines += ["(press green guitar)", "(wait 0.5)", '{ghc_profile make 0 "Alpha"}']
    if players == 2:
        lines += ["{ui goto_screen multi_screen}", "(wait_screen multi_screen)", "(press start guitar2)",
                  "(wait 0.5)", "(press red guitar2)", "(wait 0.5)", '{ghc_profile make 1 "Beta"}',
                  "{ui goto_screen main_screen}", "(wait_screen main_screen)"]
    lines += ["{quickplay song_defaults 0}", f"{{quickplay in_song_ui {look}}}", "{campaigns venues_from gh2}",
              f"{{gamecfg set mode {mode}}}", f"{{game set_num_players {players}}}",
              "{game set_song shoutatthedevil}"]
    for p in range(players):
        lines += [f"{{ghc_judgements shown {p} TRUE}}", f"{{{{game get_player_config {p}}} set_difficulty expert}}",
                  f"{{{{game get_player_config {p}}} set autoplay TRUE}}"]
    lines += ["{game set_quickplay}", "{ui goto_screen loading_screen}", "(wait_screen game_screen 120)",
              "(wait_until {> {taskmgr seconds} 30} 90)", "{ghc_judgements hold judgement_1 -99.9}", "(wait 1)"]
    scripts = forced(mode, players)
    for name, _, at in POPUPS:
        lines += [scripts[name], f"(wait {at})", f"(shot {name})", "(wait 5)"]
    return "\n".join(lines + ["(quit)"]) + "\n"


def sheets(runs, out):
    """Sheets of the runs' shots into out; the names of any not taken."""
    from PIL import Image, ImageDraw, ImageFont

    missing = []
    count = 0
    for popup, title, _ in POPUPS:
        for aspect, aspect_name in ASPECTS:
            for look, look_name in LOOKS:
                images = []
                for mode, mode_name, _ in MODES:
                    png = runs / f"{mode}-{look}-{aspect}" / "shots" / f"{popup}.png"
                    if png.exists():
                        images.append((mode_name, Image.open(png).convert("RGB")))
                    else:
                        missing.append(f"{mode}-{look}-{aspect}/{popup}")
                if not images:
                    continue
                w, h = images[0][1].size
                gap, caption = 16, h // 18
                sheet = Image.new("RGB", (2 * w + 3 * gap, 2 * (h + caption + gap) + gap), (40, 40, 40))
                draw = ImageDraw.Draw(sheet)
                font = ImageFont.load_default(size=caption * 2 // 3)
                for i, (mode_name, image) in enumerate(images):
                    x, y = gap + i % 2 * (w + gap), gap + i // 2 * (h + caption + gap)
                    sheet.paste(image, (x, y))
                    draw.text((x + w // 2, y + h + caption // 2),
                              f"{title}: {mode_name} ({look_name} HUD, {aspect_name})",
                              font=font, fill=(255, 255, 255), anchor="mm")
                sheet.save(out / f"{popup}_{aspect}_{look}.png")
                count += 1
    return count, missing


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--res", default="1080p")
    args = parser.parse_args()
    ghc.ensure_venv()
    if Path(sys.prefix).resolve() != ghc.VENV.resolve():
        return subprocess.run([str(ghc.VENV_PYTHON), __file__, *sys.argv[1:]]).returncode

    started = time.time()
    runs = ghc.ROOT / "runs" / f"{time.strftime('%Y-%m-%d_%H%M%S')}_popups"
    runs.mkdir(parents=True)
    # Before going parallel: finding the disc can build libchdr.
    env = ghc.tool_env()
    ghc.find_disc(env)

    def boot(combo):
        (mode, _, players), (look, _), (aspect, _) = combo
        name = f"{mode}-{look}-{aspect}"
        script = runs / f"{name}.dta"
        script.write_text(scenario(mode, players, look, aspect))
        out = runs / name
        ghc.arm(out, script, None, 900, shot_every=1 << 30, res=args.res, env=env, record=out / "clips")
        log = (out / "run.log").read_text(errors="replace")
        bad = re.findall(r"\[scenario\] ((?:FAIL|STALL|SKIP).*)", log)
        if not re.search(r"^\[scenario\] \S+ s: \(quit\)", log, re.M):
            bad.append("ended before its last step")
        return [f"{name}: {line} (log {out / 'run.log'})" for line in bad]

    with ThreadPoolExecutor(4) as pool:
        bad = [line for lines in pool.map(boot, [(m, l, a) for m in MODES for l in LOOKS for a in ASPECTS])
               for line in lines]
    folder = ghc.review_set("popups")
    count, missing = sheets(runs, folder)
    print(f"{round(time.time() - started)}s, {count} sheets in {folder}")
    if missing:
        print("not taken:", " ".join(missing))
    for line in bad:
        print(line)
    return 1 if bad or missing else 0


if __name__ == "__main__":
    sys.exit(main())
