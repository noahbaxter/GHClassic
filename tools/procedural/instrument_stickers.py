#!/usr/bin/env python3
"""Draw the high score wall's instrument stickers, assets/instruments/sticker_<part>.bin.

    tools/procedural/instrument_stickers.py [--side 128] [--preview]

Each stands where the wall has its BIOHAZARD paper and is one like it: brown
paper with a rough edge, the part's icon (assets/instruments/<name>.svg) in
black and its name under it in fonts/helveticablack. A bitmap as crown.py
encodes one.
"""
import argparse
import io
from pathlib import Path

import numpy as np
import resvg_py
from PIL import Image, ImageDraw, ImageFilter, ImageFont

from crown import encode

ROOT = Path(__file__).resolve().parents[2]
DIR = ROOT / "assets" / "instruments"
FONT = ROOT / "fonts" / "helveticablack" / "Helveticablack.otf"
# Each part and its icon: rhythm is a guitar.
PARTS = {"guitar": "guitar", "rhythm": "guitar", "bass": "bass", "drums": "drums", "vocals": "vocals"}
PAPER, INK = np.array([176, 126, 82]), np.array([24, 20, 14])
SCALE = 4


def smooth(rng, big, cells):
    """Noise from -1 to 1, `cells` blotches across."""
    small = Image.fromarray((rng.random((cells, cells)) * 255).astype(np.uint8))
    return np.asarray(small.resize((big, big), Image.BICUBIC)) / 127.5 - 1


def draw(part, side):
    big = side * SCALE
    rng = np.random.default_rng(sum(part.encode()))
    # The paper's edge, worn in by up to a fiftieth of its side.
    edge = big * 0.03
    y, x = np.mgrid[0:big, 0:big]
    inside = np.minimum(np.minimum(x, y), np.minimum(big - 1 - x, big - 1 - y))
    paper = inside > edge + smooth(rng, big, 40) * big * 0.012

    ink = Image.new("L", (big, big), 0)
    png = resvg_py.svg_to_bytes(svg_path=str(DIR / f"{PARTS[part]}.svg"), width=int(big * 0.8), height=int(big * 0.8))
    icon = Image.open(io.BytesIO(bytes(png))).convert("RGBA").getchannel("A")
    icon = icon.crop(icon.getbbox())
    fit = min(big * 0.76 / icon.width, big * 0.60 / icon.height)
    icon = icon.resize((round(icon.width * fit), round(icon.height * fit)), Image.LANCZOS)
    ink.paste(icon, ((big - icon.width) // 2, round(big * 0.38 - icon.height / 2)))
    # The name as wide as the paper allows, no taller than a fifth of it.
    name = part.upper()
    x0, y0, x1, y1 = ImageFont.truetype(str(FONT), 200).getbbox(name)
    size = 200 * min(big * 0.84 / (x1 - x0), big * 0.17 / (y1 - y0))
    ImageDraw.Draw(ink).text((big / 2, big * 0.83), name, font=ImageFont.truetype(str(FONT), size), fill=255, anchor="mm")
    # Printed thin in places.
    amount = np.asarray(ink) / 255 * (0.93 - 0.07 * smooth(rng, big, 24))

    shade = 1 + 0.07 * smooth(rng, big, 10) + 0.05 * smooth(rng, big, 60)
    colour = PAPER * shade[..., None]
    colour = colour * (1 - amount[..., None]) + INK * amount[..., None]
    # Darker at the edge, as the wall's own.
    colour *= (0.75 + 0.25 * np.clip((inside - edge) / (big * 0.05), 0, 1))[..., None]
    alpha = Image.fromarray((paper * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(SCALE / 2))
    image = Image.fromarray(np.dstack([np.clip(colour, 0, 255).astype(np.uint8), np.asarray(alpha)]), "RGBA")
    return image.resize((side, side), Image.LANCZOS)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--side", type=int, default=128)
    parser.add_argument("--preview", type=Path, help="also write each as a .png in that folder")
    args = parser.parse_args()
    for part in PARTS:
        sticker = draw(part, args.side)
        (DIR / f"sticker_{part}.bin").write_bytes(encode(sticker))
        if args.preview:
            sticker.save(args.preview / f"sticker_{part}.png")


if __name__ == "__main__":
    main()
