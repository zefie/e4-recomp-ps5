#!/usr/bin/env python3
"""Draws the PlayStation button pictures from nothing and packs them into src/e4_art.bin.
Record: name[32], width and height (big endian u32), then ARGB pixels. Needs Pillow and DejaVu Sans Bold."""
import math, os, struct, sys
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__))
K = 8
BOLD = '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'
COLOR = {'cross': (124, 178, 232), 'circle': (255, 102, 102), 'square': (255, 105, 248), 'triangle': (64, 226, 160)}

def canvas(w, h): return Image.new('RGBA', (w * K, h * K), (255, 255, 255, 0))
def done(im, w, h): return im.resize((w, h), Image.LANCZOS)
def text(d, xy, s, size, fill):
    d.text((xy[0] * K, xy[1] * K), s, font=ImageFont.truetype(BOLD, int(size * K)), fill=fill, anchor='mm')

def symbol(d, kind, cx, cy, r, color, width):
    cx, cy, r, w = cx * K, cy * K, r * K, int(width * K)
    def line(points, closed=False):
        points = points + points[:2] if closed else points
        d.line(points, fill=color, width=w, joint='curve')
        for x, y in points: d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=color)
    if kind == 'cross':
        q = r * .78
        line([(cx - q, cy - q), (cx + q, cy + q)]); line([(cx - q, cy + q), (cx + q, cy - q)])
    elif kind == 'circle':
        q = r + w / 2 - .06 * r
        d.ellipse([cx - q, cy - q, cx + q, cy + q], outline=color, width=w)
    elif kind == 'square':
        q = r * .8
        line([(cx - q, cy - q), (cx + q, cy - q), (cx + q, cy + q), (cx - q, cy + q)], True)
    else:
        q = r * 1.08; y = cy + r * .14
        line([(cx + q * math.cos(a), y + q * math.sin(a)) for a in (-math.pi / 2, math.pi / 6, math.pi * 5 / 6)], True)

def face(kind):
    im = canvas(42, 42); d = ImageDraw.Draw(im)
    d.ellipse([2 * K, 2 * K, 40 * K, 40 * K], fill=(30, 32, 40, 255), outline=(225, 230, 240, 255), width=int(1.6 * K))
    symbol(d, kind, 21, 21, 9.4, COLOR[kind] + (255,), 3)
    return done(im, 42, 42)

def shoulder(label):
    im = canvas(42, 42); d = ImageDraw.Draw(im)
    d.rounded_rectangle([1.5 * K, 8.5 * K, 40.5 * K, 33.5 * K], 7 * K, fill=(235, 238, 244, 255), outline=(120, 124, 134, 255), width=int(1.4 * K))
    text(d, (21, 21), label, 16, (28, 30, 38, 255))
    return done(im, 42, 42)

def menu_button(label, kind):
    im = canvas(128, 128); d = ImageDraw.Draw(im); white = (255, 255, 255, 255)
    text(d, (64, 24), label, 23, white)
    d.rounded_rectangle([34 * K, 46 * K, 94 * K, 118 * K], 30 * K, outline=white, width=3 * K)
    if kind == 'options':
        for y in (72, 82, 92): d.line([(50 * K, y * K), (78 * K, y * K)], fill=white, width=4 * K)
    else:
        for a in (-90, -130, -50):
            c, s = math.cos(math.radians(a)), math.sin(math.radians(a))
            d.line([((64 + 8 * c) * K, (92 + 8 * s) * K), ((64 + 26 * c) * K, (92 + 26 * s) * K)], fill=white, width=4 * K)
    return done(im, 128, 128)

def touchpad():
    """The game's Back button: the PS5 keeps CREATE for itself"""
    im = canvas(128, 128); d = ImageDraw.Draw(im); white = (255, 255, 255, 255)
    text(d, (64, 24), 'TOUCHPAD', 20, white)
    d.rounded_rectangle([20 * K, 48 * K, 108 * K, 112 * K], 12 * K, outline=white, width=3 * K)
    d.ellipse([57 * K, 73 * K, 71 * K, 87 * K], fill=white)
    return done(im, 128, 128)

def ps_button():
    im = canvas(128, 96); d = ImageDraw.Draw(im)
    d.ellipse([20 * K, 4 * K, 108 * K, 92 * K], fill=(24, 38, 84, 255), outline=(225, 232, 248, 255), width=3 * K)
    text(d, (64, 48), 'PS', 38, (255, 255, 255, 255))
    return done(im, 128, 96)

ART = {'XCAA.tga': face('cross'), 'XCBB.tga': face('circle'), 'XCXX.tga': face('square'), 'XCYY.tga': face('triangle'),
       'XCLB.tga': shoulder('L1'), 'XCRB.tga': shoulder('R1'), 'XCLT.tga': shoulder('L2'), 'XCRT.tga': shoulder('R2'),
       'XCStart.tga': menu_button('OPTIONS', 'options'), 'XCBack.tga': touchpad(),
       'XCGuide.tga': ps_button()}
try:
    from controller import controller
    ART['XenonController.bmp'] = controller()
except ImportError: pass
from zefie import zefie
ART['zefie'] = zefie()

with open(os.path.join(HERE, '..', 'src', 'e4_art.bin'), 'wb') as f:
    for name, im in ART.items():
        r, g, b, a = im.convert('RGBA').split()
        f.write(struct.pack('>32sII', name.encode(), *im.size) + Image.merge('RGBA', (a, r, g, b)).tobytes())
if len(sys.argv) > 1:
    for name, im in ART.items(): im.save(os.path.join(sys.argv[1], name + '.png'))
