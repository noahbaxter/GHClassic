#!/usr/bin/env python3
"""Draw the instruments' and controllers' icons and the profile poster's
podium, assets/<name>.svg or .png, as the PS2 bitmaps their Texes take.

    tools/procedural/instrument_icons.py [--side 128] [--preview]

Each is rendered whole at the side, in its own ink, beside it as a .bin: a
bitmap as crown.py encodes one.
"""
import argparse
import io
from pathlib import Path

import resvg_py
from PIL import Image

from crown import encode

ROOT = Path(__file__).resolve().parents[2]
DIR = ROOT / "assets"
NAMES = ("instruments/guitar", "instruments/bass", "instruments/drums", "instruments/vocals",
         "board/guitar", "board/gamepad", "board/keyboard", "board/box", "board/box_on", "board/podium")


def draw(name, side):
    if (DIR / f"{name}.png").exists():
        return Image.open(DIR / f"{name}.png").convert("RGBA").resize((side, side), Image.LANCZOS)
    png = resvg_py.svg_to_bytes(svg_path=str(DIR / f"{name}.svg"), width=side, height=side)
    return Image.open(io.BytesIO(bytes(png))).convert("RGBA")


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--side", type=int, default=128)
    parser.add_argument("--preview", action="store_true", help="also write each as a _preview.png beside it")
    args = parser.parse_args()
    for name in NAMES:
        icon = draw(name, args.side)
        (DIR / f"{name}.bin").write_bytes(encode(icon))
        if args.preview:
            icon.save(DIR / f"{name}_preview.png")


if __name__ == "__main__":
    main()
