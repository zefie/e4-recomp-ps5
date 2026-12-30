#!/usr/bin/env python3
"""Draws ps5/sce_sys/icon0.png: the design of the game's own 64x64 icon, drawn anew for 512x512.
Usage: icon.py [out.png]. Coordinates are those of the 64x64 picture."""
import math
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

SIZE, OVER = 512, 3
K = SIZE * OVER / 64


def scaled(points):
    return [(x * K, y * K) for x, y in points]


def layer():
    return Image.new("RGB", (SIZE * OVER,) * 2)


def line(points, color, width, closed=False):
    image = layer()
    draw = ImageDraw.Draw(image)
    points = scaled(points + points[:1] if closed else points)
    draw.line(points, fill=color, width=round(width * K))
    for x, y in points:
        r = width * K / 2
        draw.ellipse((x - r, y - r, x + r, y + r), fill=color)
    return image


def blur(image, radius):
    small = image.resize((SIZE, SIZE), Image.BOX).filter(ImageFilter.GaussianBlur(radius * SIZE / 64))
    return small.resize(image.size, Image.BICUBIC)


def dim(color, factor):
    return tuple(round(c * factor) for c in color)


def curve(a, b, c, steps=24):
    """From a to c, through b in the middle."""
    control = [2 * b[i] - (a[i] + c[i]) / 2 for i in (0, 1)]
    return [tuple((1 - t) ** 2 * a[i] + 2 * t * (1 - t) * control[i] + t * t * c[i] for i in (0, 1))
            for t in (n / steps for n in range(steps + 1))]


picture = layer()
RAYS = [((38, 12, 250), [(8.3, 31.5), (25.4, 0.8), (66, 22.1)]),
        ((0, 214, 200), [(12.4, 35), (27.8, 7.6), (66, 28.2)]),
        ((40, 205, 0), [(16.8, 37.2), (29.7, 14.2), (66, 34)]),
        ((236, 224, 20), [(25.5, 34), (31.6, 21.8), (66, 40)]),
        ((240, 32, 32), [(31.2, 32.8), (33.8, 28.8), (66, 46)])]
for color, points in RAYS:
    picture = ImageChops.add(picture, blur(line(points, dim(color, .5), 5), 1.7))
for color, points in RAYS:
    picture = ImageChops.lighter(picture, line(points, color, .85))

# The player's star: one quarter around its middle, turned four times
MIDDLE = (16.3, 45.8)
QUARTER = [(-13.9, -14.2), (-6.6, -12), (-7.8, -9.4)] + curve((-7.8, -9.4), (0, -6.2), (7.8, -9.4))[1:] + [(6.6, -12)]
star = []
for turn in range(4):
    c, s = round(math.cos(turn * math.pi / 2)), round(math.sin(turn * math.pi / 2))
    star += [(MIDDLE[0] + x * c - y * s, MIDDLE[1] + x * s + y * c) for x, y in QUARTER]
YELLOW = (255, 250, 0)
body = Image.new("L", picture.size)
ImageDraw.Draw(body).polygon(scaled(star), fill=255)
picture = Image.composite(Image.blend(picture, Image.new("RGB", picture.size, (105, 98, 0)), .75), picture, body)
picture = ImageChops.add(picture, blur(line(star, dim(YELLOW, .62), 2.2, True), 1.4))
picture = ImageChops.lighter(picture, line(star, YELLOW, .9, True))
core = layer()
x, y, r = MIDDLE[0] * K, MIDDLE[1] * K, 3.7 * K
ImageDraw.Draw(core).ellipse((x - r, y - r, x + r, y + r), fill=(0, 255, 0))
hole = blur(core, .7).getchannel("G")
picture = Image.composite(Image.new("RGB", picture.size, (0, 240, 0)), picture, hole)
picture = ImageChops.lighter(picture, blur(line([(15, 44.6), (17.6, 47)], (255, 240, 0), 1.2), .3))

logo = Image.new("L", picture.size)
draw = ImageDraw.Draw(logo)
draw.polygon(scaled([(37, 3.2), (53.4, 3.2), (49.8, 8.4), (42.4, 8.4), (42.4, 11.4), (47.7, 11.4), (44.4, 16.2), (42.4, 16.2),
                     (42.4, 19.9), (53.6, 19.9), (50.2, 24.9), (37, 24.9)]), fill=255)
draw.polygon(scaled([(55.0, 3.2), (59.7, 3.2), (59.7, 14.6), (62, 14.6), (62, 18.6), (59.7, 18.6), (59.7, 27.4), (55.2, 33),
                     (55.2, 18.6), (45.0, 18.6), (45.0, 17.9)]), fill=255)
draw.polygon(scaled([(55.2, 9.9), (55.2, 14.6), (51.9, 14.6)]), fill=0)
shade = blur(Image.merge("RGB", (logo,) * 3), .8).getchannel("R")
picture = Image.composite(layer(), picture, shade.point(lambda v: v * 7 // 10))
picture = Image.composite(Image.new("RGB", picture.size, "white"), picture, logo)

out = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).parent.parent / "ps5/sce_sys/icon0.png"
picture.resize((SIZE, SIZE), Image.LANCZOS).save(out, optimize=True)
