#!/usr/bin/env python3
"""Draws the texts of the first start's screens into ps5/progress_text.bin.
Record: name[16], width and height (big endian u32), then one byte of coverage per pixel."""
import os, struct
from PIL import Image, ImageDraw, ImageFont
HERE = os.path.dirname(os.path.abspath(__file__)); LATO = '/usr/share/fonts/truetype/lato/Lato-'
def line(text, font, size, height):
    f = ImageFont.truetype(LATO + font + '.ttf', size)
    l, _, r, _ = f.getbbox(text)
    im = Image.new('L', (r - l + 4, height), 0)
    ImageDraw.Draw(im).text((2 - l, height // 2), text, font=f, fill=255, anchor='lm')
    return im
def digits(size, width, height):
    f = ImageFont.truetype(LATO + 'Semibold.ttf', size); im = Image.new('L', (width * 11, height), 0); d = ImageDraw.Draw(im)
    for i, c in enumerate('0123456789%'): d.text((i * width + width // 2, height // 2), c, font=f, fill=255, anchor='mm')
    return im
SCREENS = {  # a title and up to two notes, in the order of Screen in progress_screen.h
    'make': ("Making the game's code from your package", 'This happens once and takes a few minutes. Please leave the game open.',
             'Square: music on or off'),
    'wait': ('Waiting for your copy of the game', 'Copy your Every Extend Extra Extreme package into the PPSA58410 folder, next to eboot.bin.',
             'Any file name will do. The game goes on by itself when the file is there.'),
    'copy': ('Your package is being copied', 'The game goes on by itself when all of it is there.'),
    'wrong': ('This is not Every Extend Extra Extreme', 'The package next to eboot.bin is another game. Copy the right one there.',
              'The game goes on by itself when the file is there.')}
items = {'digits': digits(40, 34, 48)}
for name, (title, *notes) in SCREENS.items():
    items[name + '0'] = line(title, 'Semibold', 46, 64)
    for i, note in enumerate(notes, 1): items[f'{name}{i}'] = line(note, 'Regular', 30, 44)
with open(os.path.join(HERE, '..', 'ps5', 'progress_text.bin'), 'wb') as f:
    for name, im in items.items(): f.write(struct.pack('>16sII', name.encode(), *im.size) + im.tobytes())
