#!/usr/bin/env python3
"""Draw the full combo crown as the PS2 bitmaps every screen shows it with,
assets/crown/crown.bin and crown_outlined.bin (the leaderboard's rows).

    tools/procedural/crown.py [--side 64] [--preview]
    tools/procedural/crown.py --outline --out assets/crown/crown_outlined.bin

Drawn at eight times the side and brought down, in one flat gold. FULL
COMBO!'s crown is a character of fonts/rokk (crown.svg), of the same corners.
A bitmap as RndBitmap reads one (formats/bitmap.h): 8 bits a pixel, the
palette in the GS's CLUT order, its alpha the crown's edge.
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

import bitmap

ROOT = Path(__file__).resolve().parents[2]
SCALE = 8
GOLD = np.array((255, 205, 0), np.uint8)
# --outline, for a crown on a yellow highlighter: a black edge this much of
# the side, and room in the square for it.
OUTLINE, OUTLINE_MARGIN = 0.018, 0.03
# The crown's corners in the square, from its bottom left round, the same
# either way across; and how far it is rounded out past them. 1.2 wide for
# its height, as every screen shows it: what draws it keeps the square square.
CORNERS = [(0.134, 0.843), (0.08, 0.363), (0.317, 0.552), (0.50, 0.157), (0.683, 0.552), (0.92, 0.363), (0.866, 0.843)]
ROUND = 0.04


def draw(side, outline=False):
    big = side * SCALE
    mask = Image.new("L", (big, big), 0)
    d = ImageDraw.Draw(mask)
    margin = OUTLINE_MARGIN if outline else 0
    corners = [tuple((margin + v * (1 - 2 * margin)) * big for v in c) for c in CORNERS]
    radius = ROUND * big
    d.polygon(corners, fill=255)
    for a, b in zip(corners, corners[1:] + corners[:1]):
        d.line([a, b], fill=255, width=int(2 * radius))
        d.ellipse([a[0] - radius, a[1] - radius, a[0] + radius, a[1] + radius], fill=255)
    alpha = np.asarray(mask)
    gold = np.broadcast_to(GOLD, (big, big, 3))
    if outline:
        # Black wherever the edge is and the crown is not.
        gold = gold * (alpha[..., None] > 0)
        alpha = np.asarray(mask.filter(ImageFilter.MaxFilter(2 * int(OUTLINE * big) + 1)))
    im = Image.fromarray(np.dstack([gold, alpha]), "RGBA")
    return im.resize((side, side), Image.LANCZOS)


def encode(im):
    """RndBitmap rev 1, 8bpp, kRgba | kPs2Alpha, unswizzled; alpha 0..128."""
    quant = im.quantize(colors=256, method=Image.Quantize.FASTOCTREE, dither=Image.Dither.NONE)
    pal = quant.getpalette(rawmode="RGBA") or []
    pal += [0] * (1024 - len(pal))
    colours = [(*pal[i * 4:i * 4 + 3], (pal[i * 4 + 3] * 128 + 127) // 255) for i in range(256)]
    return bitmap.header(im.width, im.height) + bitmap.palette(colours) + quant.tobytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--out", type=Path, default=ROOT / "assets" / "crown" / "crown.bin")
    parser.add_argument("--side", type=int, default=64)
    parser.add_argument("--preview", action="store_true", help="also write the crown as crown.png beside it")
    parser.add_argument("--outline", action="store_true", help="with a black edge, for the leaderboard's rows")
    args = parser.parse_args()
    args.out.parent.mkdir(parents=True, exist_ok=True)
    crown = draw(args.side, args.outline)
    args.out.write_bytes(encode(crown))
    if args.preview:
        crown.save(args.out.with_suffix(".png"))


if __name__ == "__main__":
    main()
