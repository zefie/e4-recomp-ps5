"""A DualSense in glowing lines, 1000x700. The game's labels point at fixed places, so the parts sit there:
d-pad 230,400; left stick 360,490; right stick 640,490; face buttons around 764,362; create 402,335; options 596,335."""
from PIL import Image, ImageChops, ImageDraw, ImageFilter, ImageFont
K = 3
BOLD = '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf'

def curve(points, closed):
    """Catmull-Rom through the points"""
    n = len(points); out = []
    at = (lambda i: points[i % n]) if closed else (lambda i: points[max(0, min(n - 1, i))])
    for i in range(n if closed else n - 1):
        p0, p1, p2, p3 = at(i - 1), at(i), at(i + 1), at(i + 2)
        for s in range(24):
            t = s / 24
            out.append(tuple(.5 * (2 * b + (c - a) * t + (2 * a - 5 * b + 4 * c - d) * t * t + (3 * b - a - 3 * c + d) * t ** 3)
                             for a, b, c, d in zip(p0, p1, p2, p3)))
    out.append(out[0] if closed else points[-1])
    return out

def controller():
    symbol, COLOR = _symbol()
    size = (1000 * K, 700 * K)
    lines = Image.new('L', size, 0); d = ImageDraw.Draw(lines)
    colors = Image.new('RGB', size, (0, 0, 0)); c = ImageDraw.Draw(colors)
    W = int(3.2 * K)
    k = lambda pts: [(x * K, y * K) for x, y in pts]
    def path(pts, closed=False, mirror=True):
        for m in ((False, True) if mirror else (False,)):
            q = [(1000 - x, y) for x, y in pts] if m else pts
            d.line(k(curve(q, closed)), fill=255, width=W, joint='curve')
    def ring(x, y, r, w=W): d.ellipse([(x - r) * K, (y - r) * K, (x + r) * K, (y + r) * K], outline=255, width=w)
    def label(x, y, s, size): d.text((x * K, y * K), s, font=ImageFont.truetype(BOLD, size * K), fill=255, anchor='mm')
    # the body, from the top middle down the left grip and back to the bottom middle
    path([(500, 205), (400, 205), (300, 198), (215, 210), (160, 255), (125, 340), (95, 450), (80, 550), (95, 625),
          (145, 645), (195, 610), (240, 560), (290, 545), (400, 560), (500, 562)])
    # the dark middle part between the grips
    path([(318, 202), (326, 290), (322, 370), (292, 425), (275, 490), (290, 545)])
    # L1 and L2 with their labels where the game points
    path([(188, 222), (196, 188), (236, 168), (290, 168), (322, 178), (328, 199)])
    path([(204, 180), (212, 120), (236, 92), (284, 92), (306, 120), (312, 172)])
    for x, one, two in ((260, 'L1', 'L2'), (740, 'R1', 'R2')):
        label(x, 184, one, 17); label(x, 132, two, 21)
    # touchpad, create, options, PS button, speaker, mute
    d.rounded_rectangle([425 * K, 222 * K, 575 * K, 370 * K], 20 * K, outline=255, width=W)
    for x in (402, 598):
        d.rounded_rectangle([(x - 9) * K, 318 * K, (x + 9) * K, 366 * K], 9 * K, outline=255, width=int(2.6 * K))
    for y in (290, 298, 306): d.line(k([(589, y), (607, y)]), fill=255, width=int(2.4 * K))
    for dx, x2 in ((0, 0), (-7, -11), (7, 11)): d.line(k([(402 + dx * .6, 306), (402 + x2, 291)]), fill=255, width=int(2.4 * K))
    for i in range(5): d.ellipse([(476 + i * 12 - 2) * K, 392 * K, (476 + i * 12 + 2) * K, 396 * K], fill=255)
    ring(500, 432, 22); label(500, 432, 'PS', 16)
    d.rounded_rectangle([484 * K, 472 * K, 516 * K, 481 * K], 4 * K, outline=255, width=int(2 * K))
    # d-pad: four pointed keys around 230,400
    for vx, vy in ((0, -1), (1, 0), (0, 1), (-1, 0)):
        pts = [(0, 12), (17, 30), (17, 58), (10, 65), (-10, 65), (-17, 58), (-17, 30)]
        q = [(230 + vx * b - vy * a, 400 + vy * b + vx * a) for a, b in pts]
        d.line(k(q + q[:2]), fill=255, width=W, joint='curve')
    # sticks
    for x in (360, 640):
        for r in (68, 56, 38): ring(x, 490, r)
    # face buttons
    for kind, x, y in (('triangle', 767, 303), ('square', 700, 362), ('circle', 834, 362), ('cross', 764, 421)):
        ring(x, y, 31)
        symbol(c, kind, x, y, 14, COLOR[kind], 4.4)
    small = lines.resize((1000, 700), Image.LANCZOS)
    glow = ImageChops.add(lines.filter(ImageFilter.GaussianBlur(5 * K)).resize((1000, 700), Image.LANCZOS).point(lambda v: min(255, int(v * 2.2))),
                          lines.filter(ImageFilter.GaussianBlur(14 * K)).resize((1000, 700), Image.LANCZOS).point(lambda v: min(255, int(v * 1.8))))
    out = Image.merge('RGB', (glow.point(lambda v: v * 34 // 255), glow.point(lambda v: v * 60 // 255), glow.point(lambda v: v * 235 // 255)))
    out = ImageChops.lighter(out, Image.merge('RGB', (small,) * 3))
    near = colors.filter(ImageFilter.GaussianBlur(6 * K)).resize((1000, 700), Image.LANCZOS)
    out = ImageChops.add(ImageChops.add(out, near), colors.resize((1000, 700), Image.LANCZOS))
    out.putalpha(255)
    return out

def _symbol():
    import sys
    m = sys.modules['__main__']
    if not hasattr(m, 'symbol'): raise ImportError
    # make-art.py draws at 8 times the size and this file at 3 times
    def symbol(d, kind, x, y, r, color, width):
        m.symbol(d, kind, x * K / m.K, y * K / m.K, r * K / m.K, color, width * K / m.K)
    return symbol, m.COLOR
