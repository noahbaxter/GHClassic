"""Build assets/gh1_poster.bin, a player's Start menu poster under GH1's menus
(ui/players.cpp): GH1's saving poster laid out as GH2's, so the menu sits the
same on both. Its picture is smaller and higher, ending where GH2's does, and
GH2's wings are along its foot in GH1's red and tan.

    tools/gh1_poster.py <error.png> <dl_poster.png>

The first is GH1's ghui/image/gen/error.png_ps2, turned upright with its
alpha; the second GH2 360's ui/gen/dialog.milo dl_poster.tex. The poster is a
360 bitmap, DXT5 at 512 by 1024, by tools/campaign_art.py's encoder.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

import campaign_art

OUT = Path(__file__).resolve().parents[1] / "assets" / "gh1_poster.bin"
# Both are worked on at this size, and every number below is in it.
W, H = 1024, 2048
Y, X = np.mgrid[0:H, 0:W].astype(float)
TAN, RED, BLACK = np.array([170.0, 142.0, 100.0]), np.array([172.0, 60.0, 45.0]), np.array([14.0, 13.0, 15.0])
# The lightest its creased black gets, so none of a picture comes with it.
DARK = 46


def smooth(a, lo, hi):
    t = np.clip((a - lo) / (hi - lo), 0, 1)
    return t * t * (3 - 2 * t)


def sample(a, x, y):
    x, y = np.clip(x, 0, W - 1.001), np.clip(y, 0, H - 1.001)
    i, j = x.astype(int), y.astype(int)
    fx, fy = (x - i)[..., None], (y - j)[..., None]
    return (a[j, i] * (1 - fx) + a[j, i + 1] * fx) * (1 - fy) + (a[j + 1, i] * (1 - fx) + a[j + 1, i + 1] * fx) * fy


def blur(a):
    im = Image.fromarray(a.astype(np.float32)).resize((W // 64, H // 64), Image.BOX)
    # A bigger triangle than the resize's own, so its steps don't show.
    for size in ((W // 32, H // 32), (W // 64, H // 64), (W // 16, H // 16), (W, H)):
        im = im.resize(size, Image.BILINEAR)
    return np.asarray(im).astype(float)


def over(a, colour, alpha):
    return a + (colour - a) * alpha[..., None]


def sides(a):
    """The inside edges of its inner tan line, by height."""
    left, right = [], []
    for y in (600, 800, 1000, 1200, 1400, 1600, 1700, 1800):
        r = a[y]
        tan = (r[:, 0] > 105) & (r[:, 0] - r[:, 2] > 28) & (r[:, 1] > 75)
        left.append((y, 105 + np.nonzero(tan[105:150])[0].max() + 4))
        right.append((y, 870 + np.nonzero(tan[870:915])[0].min() - 3))
    return np.poly1d(np.polyfit(*zip(*left), 2)), np.poly1d(np.polyfit(*zip(*right), 2))


def picture(gh1, left, right):
    """The man at 74%, his shoulders carried on to the frame."""
    scale, x0, y0, x1, y1, to_x, to_y = 0.74, 140, 186, 892, 1034, 210.4, 176
    inside = (X > left(Y) - 3) & (X < right(Y) + 2) & (Y > 174) & (Y < 1140)
    # Its own black from lower down, mirrored over where the picture was.
    a = gh1.copy()
    a[inside] = np.minimum(sample(gh1, X, 1140 + (1140 - Y) * 0.62), DARK)[inside]
    # The red's shading where it was, carried on under him.
    red = (gh1[..., 0] - gh1[..., 1] > 75) & (X > 140) & (X < 888) & (Y > 186) & (Y < 700)
    weight = blur(red) + 1e-3
    shade = np.dstack([(blur(gh1[..., c] * red) + 1e-3 * RED[c]) / weight for c in range(3)])
    u, v = (X - to_x) / scale + x0, (Y - to_y) / scale + y0
    past_right, past_left = np.maximum(0, u - x1), np.maximum(0, x0 - u)
    pic = sample(gh1, np.clip(u, x0, x1), np.maximum(v - past_right * 0.5 - past_left * 1.35, y0))
    ink = smooth(pic[..., 0], 75, 130)
    ink = np.where(past_left > 0, smooth(655 + past_left * 1.35 - v, -2, 2), ink)
    tan = smooth(pic[..., 1] / np.maximum(pic[..., 0], 1), 0.62, 0.72) * smooth(pic[..., 1], 55, 95)
    # Not the frame's own line, beside him.
    tan *= (past_left == 0) & (past_right == 0) & ~((u < 215) & (v > 780))
    ink *= ~((u < 235) & (v > 780))
    alpha = np.maximum(ink, tan) * (v < y1) * inside
    a = over(a, over(shade, pic, tan), alpha)
    a[Y < 177] = gh1[Y < 177]
    return a


def wings(a, gh1, gh2, left, right):
    """GH2's wings between the frame's sides, over its foot, and the red under
    them plain as GH1's is, without GH2's stripes."""
    # All outside the wings' black edge: the red, its stripes and the frame.
    lit = Image.fromarray(((gh2.max(-1) > 75) * 128).astype(np.uint8)).copy()
    for seed in ((200, 1925), (824, 1925)):
        ImageDraw.floodfill(lit, seed, 255)
    outside = np.asarray(lit.point(lambda p: 255 * (p == 255)).filter(ImageFilter.MaxFilter(9))).astype(float)
    outside = np.dstack([outside / 255] * 3)
    foot = 1900 - (X - 130) / 770 * 8  # The outer tan line's top.
    l, r = left(np.minimum(Y, 1770)), right(np.minimum(Y, 1770))
    # The inner line's foot goes, its sides run down to the outer line.
    gone = (Y >= 1790) & (Y < foot) & (X > l - 18) & (X < r + 19)
    a[gone] = np.minimum(sample(gh1, X, 1700 + (Y - 1790) * 0.75), DARK)[gone]
    line = gone & (Y >= 1770) & ((X < l - 3) | (X > r + 3))
    a[line] = sample(gh1, X, 1740 + np.abs((Y - 1770) % 60 - 30))[line]
    u = np.clip(98 + (X - l) / (r - l) * 828, 110, 916)
    v = 1694 + (Y - 0.827 * H) / 0.97
    wing = sample(gh2, u, np.minimum(v, 1904))
    cream = smooth(wing[..., 1] / np.maximum(wing[..., 0], 1), 0.45, 0.75) * smooth(wing[..., 0], 55, 150)
    cream *= 1 - sample(outside, u, np.minimum(v, 1904))[..., 0]
    red = smooth(wing[..., 0], 40, 115) * (1 - cream)
    ink = np.clip(cream + red, 0, 1)
    # The picture's red as it is above him, across, and lighter by what the
    # menus' light loses down the poster, so the two look the same there.
    top = np.minimum(blur(np.repeat(a[186:202].mean(0)[None], H, 0).max(-1)) / RED[0], 1.15)[..., None] * RED * 1.33
    colour = (TAN * cream[..., None] + top * red[..., None]) / np.maximum(cream + red, 1e-3)[..., None]
    a = over(a, colour, ink * ((X >= l - 3) & (X <= r + 3) & (v > 1540) & (Y < foot + 4)))
    # Their point over the outer line, as on GH2's.
    tip = (Y >= foot - 8) & (np.abs(u - 520) < 130) & (v > 1890) & (v < 1936)
    return over(a, BLACK, tip * (1 - smooth(sample(gh2, u, v).max(-1), 45, 110)))


def main():
    poster = Image.open(sys.argv[1]).convert("RGBA")
    alpha = poster.getchannel("A").resize((W, H), Image.BICUBIC)
    poster = poster.convert("RGB")
    # The dots a crease is stippled with in the red, which scaled are grey.
    for box in ((29, 45, 56, 110), (86, 46, 138, 66)):
        poster.paste(poster.crop(box).filter(ImageFilter.MedianFilter(5)), box[:2])
    gh1 = np.asarray(poster.resize((W, H), Image.BICUBIC)).astype(float)
    gh2 = np.asarray(Image.open(sys.argv[2]).convert("RGB").resize((W, H), Image.BICUBIC)).astype(float)
    left, right = sides(gh1)
    a = wings(picture(gh1, left, right), gh1, gh2, left, right)
    img = Image.fromarray(a.clip(0, 255).astype(np.uint8), "RGB")
    img.putalpha(alpha)
    img = img.resize((512, 1024), Image.LANCZOS)
    OUT.write_bytes(campaign_art.bitmap(img))
    if len(sys.argv) > 3:
        img.save(sys.argv[3])


if __name__ == "__main__":
    main()
