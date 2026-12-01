#!/usr/bin/env python3
"""Draws the plain placeholder launcher icon (cream ring on black) into android/res; build-apk.sh overlays the game's own icon."""
import os
from PIL import Image, ImageDraw

res = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "android", "res")
BLACK, CREAM = (11, 11, 11, 255), (230, 220, 198, 255)

def ring(size, frac, bg):
    im = Image.new("RGBA", (size, size), bg)
    r, w = size * frac / 2, max(2, size // 14)
    c = size / 2
    ImageDraw.Draw(im).ellipse([c - r, c - r, c + r, c + r], outline=CREAM, width=w)
    return im

for dpi, k in {"mdpi": 1, "hdpi": 1.5, "xhdpi": 2, "xxhdpi": 3, "xxxhdpi": 4}.items():
    d = os.path.join(res, f"mipmap-{dpi}")
    ring(int(48 * k), 0.6, BLACK).save(os.path.join(d, "ic_launcher.png"))
    ring(int(108 * k), 0.4, (0, 0, 0, 0)).save(os.path.join(d, "ic_launcher_fg.png"))
    Image.new("RGBA", (int(108 * k),) * 2, BLACK).save(os.path.join(d, "ic_launcher_bg.png"))
