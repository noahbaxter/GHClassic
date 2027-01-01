#!/usr/bin/env python3
"""Draw the chevrons a settings page shows above and below its rows while
there are more that way, as PS2 bitmaps.

    tools/procedural/chevron.py

A white stroke with round ends, drawn at eight times the side and brought
down, pointing up in assets/chevron/up.bin and down in down.bin.
"""
from pathlib import Path

from PIL import Image, ImageDraw

from crown import encode

ROOT = Path(__file__).resolve().parents[2]
SIDE, SCALE = 64, 8


def draw():
    big = SIDE * SCALE
    mask = Image.new("L", (big, big), 0)
    pen = ImageDraw.Draw(mask)
    points = [(0.12 * big, 0.66 * big), (0.5 * big, 0.34 * big), (0.88 * big, 0.66 * big)]
    wide = int(0.13 * big)
    pen.line(points, fill=255, width=wide, joint="curve")
    for x, y in points:
        pen.ellipse((x - wide / 2, y - wide / 2, x + wide / 2, y + wide / 2), fill=255)
    im = Image.new("RGBA", (big, big), (255, 255, 255, 0))
    im.putalpha(mask)
    return im.resize((SIDE, SIDE), Image.LANCZOS)


def main():
    out = ROOT / "assets" / "chevron"
    out.mkdir(parents=True, exist_ok=True)
    up = draw()
    for name, im in (("up", up), ("down", up.transpose(Image.Transpose.FLIP_TOP_BOTTOM))):
        (out / f"{name}.bin").write_bytes(encode(im))


if __name__ == "__main__":
    main()
