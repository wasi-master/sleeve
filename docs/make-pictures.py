#!/usr/bin/env python3
"""Makes the README's pictures from a folder of screens drawn on a computer
("build/host/sleeve snapshot FOLDER"). Needs Pillow.
    docs/make-pictures.py FOLDER"""
import sys, pathlib
from PIL import Image, ImageDraw, ImageFilter

SNAP, OUT = pathlib.Path(sys.argv[1]), pathlib.Path(__file__).parent / "pictures"
SMALL = ("album dark-now library-recent panel set-sound tags-many library-podcasts library-radio now-book").split()


def save(im, name):
    im.quantize(64, dither=Image.Dither.NONE).save(OUT / name, optimize=True)


def kindle(name, w):
    """One screen inside a drawn Kindle, w pixels wide, on a clear background."""
    k = 3
    W = w * k
    side, top, foot = int(W * .052), int(W * .052), int(W * .115)
    sw = W - 2 * side
    sh = sw * 1696 // 1272
    im = Image.new("RGBA", (W, top + sh + foot), (0, 0, 0, 0))
    ImageDraw.Draw(im).rounded_rectangle([0, 0, W - 1, im.height - 1], int(W * .045), fill=(42, 42, 43, 255), outline=(88, 88, 90, 255), width=k)
    im.paste(Image.open(SNAP / f"{name}.png").convert("RGB").resize((sw, sh), Image.LANCZOS), (side, top))
    return im.resize((w, im.height // k), Image.LANCZOS)


for n in SMALL:
    save(Image.open(SNAP / f"{n}.png").convert("RGB").resize((636, 848), Image.LANCZOS), n + ".png")

hero = Image.new("RGBA", (1600, 900), (233, 231, 226, 255))
for name, w, x, y in [("library-albums", 480, 70, 150), ("eq-bands", 480, 1050, 150), ("now", 580, 510, 62)]:
    k = kindle(name, w)
    shade = Image.new("RGBA", hero.size, (0, 0, 0, 0))
    ImageDraw.Draw(shade).rounded_rectangle([x + 6, y + 26, x + w - 6, y + k.height + 14], 30, fill=(40, 34, 22, 120))
    hero.alpha_composite(shade.filter(ImageFilter.GaussianBlur(20)))
    hero.alpha_composite(k, (x, y))
hero.convert("RGB").quantize(128, dither=Image.Dither.NONE).save(OUT / "sleeve.png", optimize=True)
