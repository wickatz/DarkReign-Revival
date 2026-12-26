"""Draw the two interface typefaces as outlines.

    pip install shapely fonttools brotli
    python tools/draw_ui_fonts.py

The game's own lettering is a set of small bitmaps in two styles: a square one
with cut corners for buttons and text, and a tall narrow one for headings. Every
letter is redrawn here by hand on the same grid, one unit per original pixel,
with x to the right and y down from the top of the capitals. The result goes to
src/re/fonts/*.ttf, and tools/generate_ui_font.py bakes it into the engine.
The .woff2 files beside them are the same fonts for web pages.
"""

import math
from pathlib import Path
import unicodedata

from fontTools.agl import UV2AGL
from fontTools.cu2qu import curve_to_quadratic
from fontTools.fontBuilder import FontBuilder
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import newTable
from fontTools.ttLib.tables.ttProgram import Program
from shapely import affinity
from shapely.geometry import MultiPolygon, Polygon
from shapely.geometry.polygon import orient
from shapely.ops import unary_union

OUTPUT = Path(__file__).resolve().parent.parent / "src/re/fonts"
EM = 2000
CAPITALS = 1400  # Height of a capital in font units.
VERSION = "1.200"


def poly(*points):
    return Polygon(points)


def join(*shapes):
    return unary_union([shape for shape in shapes if shape is not None])


def box(x0, y0, x1, y1, tl=0, tr=0, br=0, bl=0, bend=None):
    """A rectangle. Corners are cut straight, or rounded when bend is given."""
    points = []
    for cx, cy, sx, sy, r in ((x0, y0, 1, 1, tl), (x1, y0, -1, 1, tr), (x1, y1, -1, -1, br), (x0, y1, 1, -1, bl)):
        if r <= 0:
            points.append((cx, cy))
            continue
        rx = min(r, (x1 - x0) / 2)
        ry = min(r * (bend or 1), (y1 - y0) / 2)
        steps = max(10, math.ceil((rx + ry) / .12)) if bend else 1
        arc = []
        for i in range(steps + 1):
            a = math.pi / 2 * i / steps
            arc.append((cx + sx * rx * (1 - math.sin(a)), cy + sy * ry * (1 - math.cos(a))))
        # From the vertical side to the horizontal one, clockwise overall.
        points += arc[::-1] if sx * sy > 0 else arc
    return Polygon(points)


def bent(start, corner, end):
    """Points along a curve that is pulled towards a corner."""
    at = [i / 30 for i in range(31)]
    return [tuple((1 - t) ** 2 * a + 2 * t * (1 - t) * b + t * t * c for a, b, c in zip(start, corner, end)) for t in at]


def stroke(x0, y0, x1, y1, width):
    """A slanted stem with level ends; width is measured along the level."""
    h = width / 2
    return poly((x0 - h, y0), (x0 + h, y0), (x1 + h, y1), (x1 - h, y1))


# ---------------------------------------------------------------- square style

S, H, C = 1.85, 1.3, 1.05  # Stem, bar and corner cut.


def ring(x0, y0, x1, y1, tl=0, tr=0, br=0, bl=0, s=S, h=H):
    inner = [max(0, c - 0.55) for c in (tl, tr, br, bl)]
    return box(x0, y0, x1, y1, tl, tr, br, bl) - box(x0 + s, y0 + h, x1 - s, y1 - h, *inner)


def square_style():
    g = {}

    def add(char, advance, *shapes):
        g[char] = (advance, join(*shapes) if shapes else None)

    def stem(x, y0=0, y1=9, cut=0):
        return box(x, y0, x + S, y1, tl=cut)

    def bar(x0, x1, y, h=H):
        return box(x0, y, x1, y + h)

    mid = 3.85  # Top of a middle bar.
    r = 5 - S

    def pinch(top):
        """x: two bent stems that meet in the middle."""
        c = (top + 9) / 2
        a, b = (c - top) * 0.55, 0.95
        return poly((0, top), (S, top), (S, top + a), (2.5, c - 0.95), (r, top + a), (r, top), (5, top), (5, top + a + .35),
                    (2.5 + b, c), (5, 9 - a - .35), (5, 9), (r, 9), (r, 9 - a), (2.5, c + 0.95), (S, 9 - a), (S, 9),
                    (0, 9), (0, 9 - a - .35), (2.5 - b, c), (0, top + a + .35))

    def zed(top):
        return poly((0, top), (5, top), (5, top + 2.3), (S, 6.9), (S, 9 - H), (5, 9 - H), (5, 9), (0, 9), (0, 6.4),
                    (r, top + 1.8), (r, top + H), (0, top + H))

    def ess(top):
        m = (top + 9 - H) / 2
        return join(box(0, top, 5, m + H, tl=C, bl=C) - box(S, top + H, 6, m, tl=.4, bl=.4),
                    box(0, m, 5, 9, tr=C, br=C) - box(-1, m + H, r, 9 - H, tr=.4, br=.4))

    # Capitals. The round ones have a single cut corner, top left.
    # The original's A and R differ by one pixel. The extra cut tells them apart.
    add("A", 6, box(0, 0, 5, 9, tl=C, tr=C) - box(S, H, r, 10, tl=.5, tr=.5), bar(1, 4, mid))
    add("B", 6, ring(0, 0, 5, mid + H, tr=C, br=C), ring(0, mid, 5, 9, tr=C, br=C))
    add("C", 6, box(0, 0, 5, 9, tl=C) - box(S, H, 6, 9 - H, tl=.5))
    add("D", 6, ring(0, 0, 5, 9, tr=C, br=C))
    add("E", 6, box(0, 0, 5, 9, tl=C, bl=C) - box(S, H, 6, 9 - H, tl=.5, bl=.5), bar(1, 4.1, mid))
    add("F", 6, box(0, 0, 5, 9, tl=C) - box(S, H, 6, 10, tl=.5), bar(1, 4.1, mid))
    add("G", 6, ring(0, 0, 5, 9, tl=C, br=C, bl=C) - box(r - .1, H, 6, 3.1), box(r - .75, 3.1, r + .1, 3.1 + H))
    add("H", 6, stem(0), stem(r), bar(1, 4, mid))
    add("I", 3, stem(0, cut=C))
    add("J", 6, ring(0, 0, 5, 9, br=C, bl=C) - box(-1, -1, r, 6) - box(-1, -1, r, 0), stem(r, 0, 6.1, cut=C))
    g["J"] = (6, g["J"][1] - poly((r - .1, -.1), (r + C, -.1), (r - .1, C)))
    add("K", 6, stem(0), bar(1, 3.6, mid), poly((r + C, 0), (5, 0), (5, 3.5), (4.1, 4.5), (5, 5.5), (5, 9), (r, 9),
                                              (r, 5.5), (2.6, 4.5), (r, 3.5), (r, C)))
    add("L", 5, box(0, 0, 4.3, 9, tl=C) - box(S, -1, 5, 9 - H))
    add("M", 8, box(0, 0, 7, 9) - box(S, H + .1, 7 - S, 10), poly((2.85, 0), (4.15, 0), (4.15, 5.4), (3.5, 6.2), (2.85, 5.4)))
    g["M"] = (8, g["M"][1] - poly((2.7, -.1), (4.3, -.1), (3.5, 1.1)))
    add("N", 6, stem(0), stem(r), poly((0, 0), (1.15, 0), (r + .1, 2.7), (r + .1, 5.1), (S - .1, 3.3), (0, 1.6)))
    add("O", 6, ring(0, 0, 5, 9, tl=C))
    add("P", 6, stem(0), ring(0, 0, 5, mid + H + .2, tr=C, br=C))
    add("Q", 7, ring(0, 0, 5, 9, tl=C), poly((3.1, 6.7), (4.6, 6.7), (6, 9), (4.4, 9)))
    add("R", 6, stem(0), ring(0, 0, 5, mid + H, tr=C, br=C), box(r, mid, 5, 9, tr=C), bar(1, 4, mid))
    add("S", 6, ess(0))
    add("T", 7, bar(0, 6, 0), box(3 - S / 2, 0, 3 + S / 2, 9))
    add("U", 6, box(0, 0, 5, 9, br=C, bl=C) - box(S, -1, r, 9 - H, br=.5, bl=.5))
    # The original's V has one straight side and is easily read as a P or U.
    add("V", 6, poly((0, 0), (S, 0), (S, 5.9), (2.5, 6.7), (r, 5.9), (r, 0), (5, 0), (5, 6.4), (3.1, 9), (1.9, 9), (0, 6.4)))
    add("W", 8, box(0, 0, 7, 9, br=C, bl=C) - box(S, -1, 7 - S, 9 - H - .1, br=.3, bl=.3),
        poly((2.85, 9), (4.15, 9), (4.15, 2.6), (3.5, 1.8), (2.85, 2.6)))
    g["W"] = (8, g["W"][1] - poly((2.7, 9.1), (4.3, 9.1), (3.5, 7.9)))
    add("X", 6, pinch(0))
    add("Y", 6, stem(r), poly((C, 0), (S, 0), (S, 3.6), (r + .1, 4.6), (r + .1, 6.3), (1.2, 5.3), (0, 4.3), (0, C)))
    add("Z", 6, zed(0))

    # Figures.
    add("0", 6, ring(0, 0, 5, 9, C, C, C, C))
    add("1", 3, stem(0, cut=C))
    add("2", 6, box(0, 0, 5, mid + H, tr=C, br=C) - box(-1, H, r, mid, tr=.5, br=.5),
        box(0, mid, 5, 9, tl=C) - box(S, mid + H, 6, 9 - H, tl=.5))
    add("3", 6, box(0, 0, 5, 9, tr=C, br=C) - box(-1, H, r, 9 - H, tr=.5, br=.5), bar(1, 4, mid))
    g["3"] = (6, g["3"][1] - poly((5.1, mid - .1), (5.1, mid + H + .1), (4.55, mid + H / 2)))
    add("4", 6, stem(r), box(0, 0, 5, 7.2) - box(S, -1, r, 7.2 - H) - box(r, -1, 6, 0))
    g["4"] = (6, g["4"][1] - poly((-.1, -.1), (C, -.1), (-.1, C)))
    add("5", 6, box(0, 0, 5, 3.4 + H) - box(S, H, 6, 3.4), box(0, 3.4, 5, 9, tr=C, br=C) - box(-1, 3.4 + H, r, 9 - H, tr=.5, br=.5))
    add("6", 6, box(0, 0, 5, 9, tl=C, bl=C, br=C) - box(S, H, 6, 9 - H, tl=.5, bl=.5), ring(0, 3.6, 5, 9, tr=C, br=C, bl=C))
    add("7", 6, poly((0, 0), (5, 0), (5, 2.5), (3.1, 9), (1.15, 9), (r, 2.2), (r, H), (0, H)))
    add("8", 6, ring(0, 0, 5, mid + H, C, C, C, C), ring(0, mid, 5, 9, C, C, C, C))
    add("9", 6, box(0, 0, 5, 9, tl=C, tr=C, br=C) - box(-1, H, r, 9 - H, tr=.5, br=.5), ring(0, 0, 5, 5.4, tl=C, tr=C, bl=C))

    # Small letters: 7 high, tails 2 deep. t is their top.
    t = 2
    add("a", 6, box(0, t, 5, 9, tr=C) - box(-1, t + H, r, 10, tr=.5), box(r, 6, 5, 9), ring(0, 4.75, 5, 9, tl=C, h=1.2))
    add("b", 6, stem(0, cut=C), ring(0, t, 5, 9, tr=C, br=C))
    add("c", 5, box(0, t, 4.1, 9, tl=C) - box(S, t + H, 6, 9 - H, tl=.5))
    add("d", 6, stem(r, cut=C), ring(0, t, 5, 9, tl=C))
    add("e", 6, box(0, t, 5, 9, tl=C, bl=C) - box(S, t + H, 6, 9 - H, tl=.5, bl=.5), ring(0, t, 5, 6.5, tl=C, tr=C, h=1.2))
    add("f", 4, box(0, 0, 3.2, 9, tl=C) - box(S, H, 6, 10, tl=.4), bar(0, 3.2, t + .2, 1.2))
    add("g", 6, ring(0, t, 5, 9, tl=C, bl=C), box(0, 5, 5, 11.3, br=C) - box(-1, 4, r, 11.3 - H, br=.5))
    add("h", 6, stem(0, cut=C), box(0, t, 5, 9, tr=C) - box(S, t + H, r, 10, tr=.5))
    dot = box(0, -.1, S, 1.25, tl=.8)
    add("i", 3, stem(0, t, cut=C), dot)
    add("j", 4, box(0, t, 1 + S, 11.3, br=C) - box(-1, 1, 1, 11.3 - H, br=.4) - poly((.9, 1.9), (1 + C, 1.9), (.9, t + C)),
        affinity.translate(dot, 1))
    add("k", 6, stem(0, cut=C), bar(1, 3.6, 4.85), poly((r, t), (5, t), (5, 4.4), (4.1, 5.5), (5, 6.6), (5, 9), (r, 9),
                                                     (r, 6.6), (2.6, 5.5), (r, 4.4)))
    add("l", 3, stem(0, cut=C))
    m, w = 1.8, 1.3  # Closer stems, so that three fit.
    add("m", 9, box(0, t, 8, 9, tr=C) - box(m, t + H, 3.1, 10, tr=.4) - box(3.1 + m, t + H, 8 - m, 10, tr=.4)
        - poly((3.35, t - .1), (4.65, t - .1), (4, t + .75)))
    add("n", 6, box(0, t, 5, 9, tr=C) - box(S, t + H, r, 10, tr=.5))
    add("o", 6, ring(0, t, 5, 9, C, C, C, C))
    add("p", 6, stem(0, t, 11.3), ring(0, t, 5, 9, tr=C, br=C))
    add("q", 6, stem(r, t, 11.3), ring(0, t, 5, 9, tl=C, bl=C))
    add("r", 4, box(0, t, 3.2, 9) - box(S, t + H, 5, 10, tl=.3))
    add("s", 6, ess(t))
    add("t", 4, stem(0, cut=C), bar(0, 3.2, t, 1.2))
    add("u", 6, box(0, t, 5, 9, bl=C) - box(S, 0, r, 9 - H, bl=.5))
    add("v", 6, poly((0, t), (S, t), (S, 6.1), (2.5, 6.8), (r, 6.1), (r, t), (5, t), (5, 6.6), (2.9, 9), (2.1, 9), (0, 6.6)))
    add("w", 8, box(0, t, 7, 9, br=C, bl=C) - box(S, 0, 7 - S, 9 - H - .1, br=.3, bl=.3),
        poly((2.85, 9), (4.15, 9), (4.15, 4.4), (3.5, 3.6), (2.85, 4.4)))
    g["w"] = (8, g["w"][1] - poly((2.7, 9.1), (4.3, 9.1), (3.5, 7.9)))
    add("x", 6, pinch(t))
    add("y", 6, box(0, t, 5, 9, bl=C) - box(S, 0, r, 9 - H, bl=.5), box(0, 5, 5, 11.3, br=C) - box(-1, 4, r, 11.3 - H, br=.5))
    add("z", 6, zed(t))

    # Signs.
    period = box(0, 7.4, 1.5, 9)
    comma = poly((0, 7.4), (1.5, 7.4), (1.5, 9.4), (.6, 11), (-.1, 11), (.35, 9), (0, 9))
    add(" ", 4)
    add(".", 2.4, period)
    add(",", 2.4, comma)
    add(":", 2.4, period, affinity.translate(period, 0, -4.6))
    add(";", 2.4, comma, affinity.translate(period, 0, -4.6))
    add("!", 3, box(0, 0, S, 6.3), box(0, 7.4, S, 9))
    add("?", 7, box(0, 0, 6, 5.3, tl=C, tr=C, br=1.6) - box(S, H, 6 - S, 3.6, tl=.4, tr=.4, br=.6) - box(-1, 3, 4 - S, 6),
        box(4 - S, 3.7, 4, 6.3), box(4 - S, 7.4, 4, 9))
    add("'", 3, poly((0, 0), (S, 0), (S - .35, 3), (.35, 3)))
    add('"', 5, poly((0, 0), (1.5, 0), (1.25, 3), (.25, 3)), poly((2.4, 0), (3.9, 0), (3.65, 3), (2.65, 3)))
    add("`", 3, poly((0, 0), (1.3, 0), (2.4, 2), (1.3, 2)))
    left = poly((2, -.3), (4, -.3), (S + .1, 2.6), (S + .1, 8.4), (4, 11.3), (2, 11.3), (0, 8.8), (0, 2.2))
    add("(", 5, affinity.scale(left, .9, 1, origin=(0, 0)))
    add(")", 5, affinity.scale(left, -.9, 1, origin=(2, 0)))
    add("[", 3.4, box(0, -.3, 2.9, 11.3) - box(1.5, H - .5, 4, 10.2))
    add("]", 3.4, box(0, -.3, 2.9, 11.3) - box(-1, H - .5, 1.4, 10.2))
    brace = poly((1.6, -.3), (3.1, -.3), (3.1, .8), (2.4, 1.2), (2.4, 4.6), (1.5, 5.5), (2.4, 6.4), (2.4, 9.8), (3.1, 10.2),
                 (3.1, 11.3), (1.6, 11.3), (.8, 10.4), (.8, 6.6), (-.2, 5.5), (.8, 4.4), (.8, .6))
    add("{", 4, brace)
    add("}", 4, affinity.scale(brace, -1, 1, origin=(1.5, 0)))
    add("|", 3, box(.2, -.3, 1.6, 11.3))
    add("/", 6, stroke(4.1, 0, .9, 9, 1.75))
    add("\\", 6, stroke(.9, 0, 4.1, 9, 1.75))
    add("-", 4.6, bar(.1, 3.9, 4.4))
    add("+", 6, bar(0, 5, 4.4), box(2.5 - .75, 2.6, 2.5 + .75, 7.5))
    add("=", 7, bar(0, 6, 3.1, 1.2), bar(0, 6, 5.8, 1.2))
    add("_", 7, bar(0, 7, 10, 1.1))
    add("<", 6, poly((3.4, 2.2), (5, 2.2), (5, 2.9), (2.1, 5.05), (5, 7.2), (5, 7.9), (3.4, 7.9), (0, 5.5), (0, 4.6)))
    add(">", 6, poly((1.6, 2.2), (0, 2.2), (0, 2.9), (2.9, 5.05), (0, 7.2), (0, 7.9), (1.6, 7.9), (5, 5.5), (5, 4.6)))
    add("^", 6, poly((2.0, 0), (3.0, 0), (5, 3.2), (3.4, 3.2), (2.5, 1.6), (1.6, 3.2), (0, 3.2)))
    add("~", 7, poly((0, 4), (1.2, 3.1), (2.4, 3.1), (4.1, 4.3), (4.8, 4.3), (6, 3.3), (6, 4.7), (4.8, 5.6), (3.6, 5.6), (1.9, 4.4),
                     (1.2, 4.4), (0, 5.4)))
    star = [stroke(2.5, 0, 2.5, 4.6, 1.2)]
    add("*", 6, *[affinity.rotate(star[0], a, origin=(2.5, 2.3)) for a in (0, 60, 120)])
    add("#", 8, bar(0, 7, 2.3, 1.2), bar(0, 7, 5.6, 1.2), stroke(2.8, 0, 1.6, 9, 1.4), stroke(5.6, 0, 4.4, 9, 1.4))
    add("$", 8, affinity.translate(affinity.scale(ess(0), 1.2, 1, origin=(0, 0)), .5), box(2.9, -1.2, 4.1, .8), box(2.9, 8.2, 4.1, 10.2))
    small = ring(0, 0, 3.6, 4.2, .8, .8, .8, .8, s=1.25, h=1)
    add("%", 10, small, affinity.translate(small, 5.2, 4.8), stroke(7, 0, 1.8, 9, 1.4))
    add("&", 8, ring(.4, 0, 5, 4.6, C, C, C, C, s=1.6, h=1.2), ring(0, 3.6, 5.2, 9, C, C, C, C),
        poly((3.2, 5.2), (4.9, 4.6), (7.3, 9), (5.2, 9)))
    at = ring(0, 0, 11, 11.3, 2.4, 2.4, 2.4, 2.4, s=1.3, h=1.1) - box(7.9, 8.6, 12, 10.2)
    add("@", 13, at, ring(3, 3.1, 8, 8.4, .9, 0, .9, .9, s=1.4, h=1.1), box(6.6, 3.1, 8, 8.6), box(7.4, 7.4, 10.4, 8.6, br=.8))
    return g


# --------------------------------------------------------------- heading style

HS, HH, BEND = 2.2, 1.75, 1.35  # Stem, bar and how much taller than wide a curve is.


def heading_style():
    g = {}
    s, h, base = HS, HH, 14

    def add(char, advance, *shapes):
        # Drawn from 0; half a pixel of air goes on each side.
        g[char] = (advance, affinity.translate(join(*shapes), .45) if shapes else None)

    def rounded(x0, y0, x1, y1, tl=0, tr=0, br=0, bl=0):
        return box(x0, y0, x1, y1, tl, tr, br, bl, BEND)

    def ring(x0, y0, x1, y1, tl=0, tr=0, br=0, bl=0, st=s, ht=h):
        inner = [max(0, c - 1.35) for c in (tl, tr, br, bl)]
        return rounded(x0, y0, x1, y1, tl, tr, br, bl) - rounded(x0 + st, y0 + ht, x1 - st, y1 - ht, *inner)

    def stem(x, y0=0, y1=base, st=s):
        return box(x, y0, x + st, y1)

    def bar(x0, x1, y, ht=h):
        return box(x0, y, x1, y + ht)

    W, R, I = 5.8, 2.1, .75  # Letter width, outer and inner curve.
    r = W - s

    def bowl(x1, y0, y1):
        return ring(0, y0, x1, y1, tr=1.7, br=1.7)

    def ess(top, w, end, hook=1.6):
        """Two hooks joined by a slanted spine."""
        m = (top + base) / 2
        spine = poly((0, m - 2.1), (s, m - 2.6), (w, m + 1.0), (w, m + 2.3), (w - s, m + 2.6), (0, m - .9))
        upper = ring(0, top, w, m + 2, R, R) - box(-1, m - 1.9, w + 1, base + 1) - box(s, m - 3 + end, w + 1, base)
        lower = ring(0, m - 2, w, base, 0, 0, R, R) - box(-1, -1, w + 1, m + 1.9) - box(-1, -1, w - s, m + 3 - end)
        shape = join(upper, lower, spine)
        shape = shape.buffer(-.7, quad_segs=8).buffer(1.0, quad_segs=8).buffer(-.3, quad_segs=8)
        return join(shape, box(w - s, m - 3 + end - hook, w, m - 3 + end), box(0, m + 3 - end, s, m + 3 - end + hook))

    def zed(top, w):
        return poly((0, top), (w, top), (w, top + h + .3), (s + .15, base - h), (w, base - h), (w, base), (0, base),
                    (0, base - h - .3), (w - s - .15, top + h), (0, top + h))

    def vee(top, w, foot, st):
        return poly((0, top), (st, top), (w / 2, base - 3.4), (w - st, top), (w, top), (w / 2 + foot, base), (w / 2 - foot, base))

    def double_vee(top, w, st):
        q, f = w / 4, st / 2 + .1
        one = poly((0, top), (st, top), (q + .25, base - 3.6), (2 * q - .55, top), (2 * q + .55, top), (3 * q - .25, base - 3.6),
                   (w - st, top), (w, top), (3 * q + f, base), (3 * q - f, base), (2 * q, top + 4.2), (q + f, base), (q - f, base))
        return one

    def ex(top, w):
        m = (top + base) / 2
        return join(stroke(s / 2, top, w - s / 2, base, s + .15), stroke(w - s / 2, top, s / 2, base, s + .15))

    # Capitals.
    a = poly((1.9, 0), (4.5, 0), (6.4, base), (4.25, base), (3.2, 2.6), (2.15, base), (0, base))
    add("A", 7.2, a, bar(1.4, 5.0, 9.4, 1.6))
    add("B", 6.9, bowl(W, 0, 7.6), bowl(W, 6.0, base))
    add("C", 6.7, ring(0, 0, W, base, R, R, R, R) - box(r - .1, 5.0, W + 1, 9.0))
    add("D", 6.9, ring(0, 0, W, base, tr=R, br=R))
    add("E", 5.9, stem(0), bar(0, 5, 0), bar(0, 4.7, 6), bar(0, 5, base - h))
    add("F", 5.8, stem(0), bar(0, 5, 0), bar(0, 4.7, 6.2))
    add("G", 6.8, ring(0, 0, W, base, R, R, R, R) - box(r - .1, 4.8, W + 1, 7), bar(2.95, W, 7, 1.6), stem(r, 7, 11.4),
        box(r + .7, 10, W, base))
    add("H", 7, stem(0), stem(r), bar(1, W - 1, 6))
    add("I", 3.3, stem(0))
    add("J", 5.9, ring(-3, 0, 4.9, base, br=R) - box(-4, -1, 4.9 - s, base - h) - box(-4, 0, 0, base + 1))
    add("K", 6.9, stem(0), poly((s - .1, 6.6), (3.75, 0), (6.0, 0), (3.95, 6.1), (6.2, base), (3.85, base), (2.45, 9.0), (s - .1, 9.9)))
    add("L", 5.7, stem(0), bar(0, 4.8, base - h))
    add("M", 9.3, stem(0), stem(8.2 - s), poly((0, 0), (2.9, 0), (4.1, 6.8), (5.3, 0), (8.2, 0), (8.2, .8), (6.2, 4), (4.95, base),
                                               (3.25, base), (2.0, 4), (0, .8)))
    add("N", 7.1, stem(0), stem(r + .1), poly((0, 0), (2.3, 0), (r + .3, 7.4), (r + .3, base), (3.6, base), (1.9, 6.6), (0, 5)))
    add("O", 6.9, ring(0, 0, W, base, R, R, R, R))
    add("P", 6.6, stem(0), bowl(W - .1, 0, 8.4))
    add("Q", 6.9, ring(0, 0, W, base, R, R, R, R), poly((2.5, 11.4), (3.9, 11.4), (4.3, 14.6), (6.1, 14.7), (6.1, 16.3), (3.3, 16.3), (2.6, 15)))
    add("R", 6.9, stem(0), bowl(W, 0, 7.8), rounded(r - .05, 6.1, W, base, tr=1.5))
    add("S", 6.6, ess(0, 5.7, 1.2))
    add("T", 6.5, bar(0, 5.6, 0), stem(2.8 - s / 2))
    add("U", 6.9, ring(0, -9, W, base, 0, 0, R, R) - box(-1, -10, W + 1, 0))
    add("V", 7, vee(0, 6.2, 1.2, 2.25))
    add("W", 9.8, double_vee(0, 8.9, 2.1))
    add("X", 7, ex(0, 6.2))
    add("Y", 6.7, poly((0, 0), (2.3, 0), (3, 4.6), (3.7, 0), (6, 0), (4.1, 8.2), (4.1, base), (1.9, base), (1.9, 8.2)))
    add("Z", 6.1, zed(0, 5.2))

    # Figures.
    add("0", 6.7, ring(0, 0, 5.7, base, R, R, R, R))
    add("1", 5, stem(1.5), poly((0, 2.2), (1.7, 0), (2.4, 0), (2.4, 3.6), (0, 3.6)))
    add("2", 6.6, ring(0, 0, 5.6, 9, R, R) - box(-1, 5.0, 5.6 - s, 10) - box(-1, 6.3, 7, 10),
        poly((5.6 - s, 6.2), (5.6, 6.2), (5.3, 7.9), (2.5, base - h), (5.6, base - h), (5.6, base), (0, base), (0, base - h - .3), (3.2, 7.4)))
    three = rounded(0, 0, 5.6, 7.7, R, R, 1.2) - rounded(s, h, 5.6 - s, 6.1, I, I, .3) - box(-1, 4.6, 2.2, 6.1) - box(-1, 4.6, 1.7, 8)
    add("3", 6.6, three, (rounded(0, 6.1, 5.6, base, 0, 1.2, R, R) - rounded(s, 7.7, 5.6 - s, base - h, 0, .3, I, I)
                          - box(-1, 7.7, 2.2, 9.4) - box(-1, 6, 1.7, 9.4)))
    add("4", 7, poly((3, 0), (5.2, 0), (5.2, base), (3, base)), bar(0, 6.1, 9.4), poly((3, 0), (4, 0), (2.1, 9.6), (0, 9.6)))
    add("5", 6.7, bar(.2, 5.4, 0), poly((.2, 0), (2.2, 0), (2.1, 7.2), (.05, 7.2)),
        (ring(0, 5, 5.7, base, 0, R, R, R) - box(-1, 7.1, s, 10.2) - box(-1, 4, 1, 7.1)))
    add("6", 6.7, ring(0, 0, 5.7, base, R, R, R, R) - box(3.4, 4.6, 7, 9), ring(0, 5.6, 5.7, base, 1.2, R, R, R))
    add("7", 6.2, poly((0, 0), (5.3, 0), (5.3, 1.9), (3.4, base), (1.15, base), (3.15, h), (0, h)))
    add("8", 6.7, ring(.1, 0, 5.6, 7.6, R, R, 1.8, 1.8), ring(0, 6.0, 5.7, base, 1.8, 1.8, R, R))
    add("9", 6.7, ring(0, 0, 5.7, base, R, R, R, R) - box(-1, 5, 2.3, 9.4), ring(0, 0, 5.7, 8.4, R, R, 1.2, R))

    # Small letters: 11 high.
    t, w, st = 3, 5.3, 2.05
    q = w - st
    add("a", 6.2, rounded(0, t, w, base, R, 1.9) - rounded(st, t + 1.6, q, base + 1, I, I) - box(-1, 6.1, st + .3, base + 1),
        box(q, 8, w, base), ring(0, 7.6, w - .1, base, 1.6, 0, 0, 1.6, st=st, ht=1.5))
    add("b", 6.2, stem(0, st=st), ring(0, t, w, base, tr=1.8, br=1.8, st=st, ht=1.6))
    add("c", 6, ring(0, t, w, base, 1.9, 1.9, 1.9, 1.9, st=st, ht=1.6) - box(q - .1, 6.8, w + 1, 9.9))
    add("d", 6.2, stem(q, st=st), ring(0, t, w, base, tl=1.8, bl=1.8, st=st, ht=1.6))
    add("e", 6.1, ring(0, t, w, base, 1.9, 1.9, 1.9, 1.9, st=st, ht=1.6) - box(q - .1, 9.2, w + 1, 10.6), bar(1, w, 7.8, 1.5))
    add("f", 4.3, rounded(.7, 0, 3.8, base, tl=1.7) - rounded(.7 + st, 1.6, 5, base + 1, tl=.5), bar(0, 3.7, t, 1.6))
    tail = rounded(0, 8, w, 17, br=1.8) - rounded(-1, 7, q, 15.5, br=.6)
    add("g", 6.2, ring(0, t, w, base - .2, tl=1.8, bl=1.8, st=st, ht=1.6), tail, box(q, t, w, 10))
    add("h", 6.2, stem(0, st=st), rounded(0, t, w, base, tr=1.8) - rounded(st, t + 1.6, q, base + 1, tr=.6))
    add("i", 3.1, stem(0, t, st=st), box(0, -.4, st, 1.7))
    add("j", 3.9, rounded(-.5, t, 2.8, 17, br=1.6) - rounded(-2, 0, 2.8 - st, 15.5, br=.5), box(2.8 - st, -.4, 2.8, 1.7))
    add("k", 6.1, stem(0, st=st), poly((st - .1, 8.2), (3.2, t), (5.3, t), (3.6, 8), (5.5, base), (3.35, base), (2.3, 10), (st - .1, 10.8)))
    add("l", 3.1, stem(0, st=st))
    add("m", 9.4, rounded(0, t, 8.5, base, tr=1.7) - rounded(1.95, t + 1.6, 3.3, base + 1, tr=.5) - rounded(5.2, t + 1.6, 8.5 - 1.95, base + 1, tr=.5))
    add("n", 6.2, rounded(0, t, w, base, tr=1.8) - rounded(st, t + 1.6, q, base + 1, tr=.6))
    add("o", 6.2, ring(0, t, w, base, 1.9, 1.9, 1.9, 1.9, st=st, ht=1.6))
    add("p", 6.2, stem(0, t, 17, st=st), ring(0, t, w, base, tr=1.8, br=1.8, st=st, ht=1.6))
    add("q", 6.2, stem(q, t, 17, st=st), ring(0, t, w, base, tl=1.8, bl=1.8, st=st, ht=1.6))
    add("r", 4.4, stem(0, t, st=st), rounded(0, t, 3.8, t + 1.9, tl=0))
    add("s", 5.9, ess(t, 5.1, .3, .7))
    add("t", 4.4, rounded(.7, .9, .7 + st + 1.2, base, bl=1.5) - box(.7 + st, 0, 6, base - 1.6), bar(0, 3.8, t, 1.6))
    add("u", 6.2, rounded(0, t, w, base, bl=1.8) - rounded(st, 0, q, base - 1.6, bl=.6))
    add("v", 6.1, vee(t, 5.5, 1.1, 2.05))
    add("w", 8.7, double_vee(t, 8, 1.9))
    add("x", 6.1, ex(t, 5.4))
    add("y", 6.1, vee(t, 5.5, 1.1, 2.05), poly((1.75, base - 1), (3.85, base - 1), (3.3, 15.6), (2.6, 17), (.4, 17), (.4, 15.4), (1.5, 15.4)))
    add("z", 5.4, zed(t, 4.7))

    # Signs.
    period = box(0, base - 2.3, 2.1, base)
    comma = poly((0, base - 2.3), (2.1, base - 2.3), (2.1, base + .3), (1.1, base + 2.6), (0, base + 2.6), (.75, base), (0, base))
    add(" ", 4)
    add(".", 3.1, period)
    add(",", 3.1, comma)
    add(":", 3.1, period, affinity.translate(period, 0, -6.4))
    add(";", 3.1, comma, affinity.translate(period, 0, -6.4))
    add("!", 3.3, poly((0, 0), (s, 0), (s - .25, 10), (.25, 10)), box(.05, base - 2.3, s - .05, base))
    add("?", 6.4, ring(0, 0, 5.6, 9, R, R) - box(-1, 4.7, 5.6 - s, 10) - box(-1, 5.6, 7, 10),
        poly(*bent((5.6, 5.5), (5.6, 7.2), (4.2, 8.9)), (4.2, 10), (2.1, 10), *bent((2.1, 8.1), (3.4, 6.7), (3.4, 5.5))), box(2.05, base - 2.3, 4.25, base))
    add("'", 3, poly((0, 0), (2, 0), (1.55, 4.8), (.45, 4.8)))
    add('"', 5.4, poly((0, 0), (1.9, 0), (1.5, 4.8), (.4, 4.8)), poly((2.6, 0), (4.5, 0), (4.1, 4.8), (3, 4.8)))
    add("`", 3.4, poly((0, 0), (2, 0), (2.9, 2.4), (1.5, 2.4)))
    curve = box(0, -.8, 10, 17.4, 4, 0, 0, 4, 1.9) - box(1.9, .1, 12, 16.5, 3, 0, 0, 3, 2.2)
    left = curve & box(0, -2, 3.7, 19)
    add("(", 4.5, left)
    add(")", 4.5, affinity.scale(left, -1, 1, origin=(1.85, 0)))
    add("[", 4, box(0, -.8, 3.2, 17.4) - box(1.8, .7, 5, 15.9))
    add("]", 4, box(0, -.8, 3.2, 17.4) - box(-1, .7, 1.4, 15.9))
    brace = poly((2.2, -.8), (3.8, -.8), (3.8, .7), (2.9, 1.2), (2.9, 7), (1.9, 8.3), (2.9, 9.6), (2.9, 15.4), (3.8, 15.9), (3.8, 17.4),
                 (2.2, 17.4), (1.1, 16.2), (1.1, 9.9), (0, 8.3), (1.1, 6.7), (1.1, .4))
    add("{", 4.7, brace)
    add("}", 4.7, affinity.scale(brace, -1, 1, origin=(1.9, 0)))
    add("|", 2.7, box(0, -.8, 1.6, 17.4))
    add("/", 5.4, stroke(3.5, 0, 1, base, 2))
    add("\\", 5.4, stroke(1, 0, 3.5, base, 2))
    add("-", 4.8, bar(0, 3.8, 7.4, 1.8))
    add("+", 8, bar(0, 7, 7, 1.8), box(2.6, 4.4, 4.4, 11.4))
    add("=", 7.4, bar(0, 6.4, 5.4, 1.7), bar(0, 6.4, 8.9, 1.7))
    add("_", 7, bar(-.45, 6.55, 15.4, 1.4))
    add("<", 7, poly((6, 3.6), (6, 5.6), (2.3, 7.9), (6, 10.2), (6, 12.2), (0, 8.8), (0, 7)))
    add(">", 7, poly((0, 3.6), (0, 5.6), (3.7, 7.9), (0, 10.2), (0, 12.2), (6, 8.8), (6, 7)))
    add("^", 7, poly((2.2, 0), (3.8, 0), (6, 5), (4.1, 5), (3, 2.2), (1.9, 5), (0, 5)))
    add("~", 7.4, poly((0, 7.6), (1.4, 6.4), (2.7, 6.4), (4.4, 7.7), (5.2, 7.7), (6.4, 6.6), (6.4, 8.3), (5.1, 9.4), (3.8, 9.4),
                       (2.1, 8.1), (1.3, 8.1), (0, 9.2)))
    ray = stroke(2.9, 0, 2.9, 3, 1.5)
    add("*", 6.8, *[affinity.rotate(ray, a, origin=(2.9, 3)) for a in range(0, 360, 72)])
    add("#", 11, bar(.3, 10, 3.9, 1.7), bar(0, 9.7, 8.3, 1.7), stroke(4.3, 0, 3, base, 1.8), stroke(7.6, 0, 6.3, base, 1.8))
    add("$", 6.6, ess(0, 5.7, 1.2), box(2.1, -1.8, 3.6, .8), box(2.1, base - .8, 3.6, base + 1.8))
    small = ring(0, 0, 4.4, 7.4, 1.7, 1.7, 1.7, 1.7, st=1.5, ht=1.3)
    add("%", 11.4, small, affinity.translate(small, 6, 6.6), stroke(7.4, 0, 3, base, 1.6))
    add("&", 8.6, ring(.7, 0, 5.6, 7, 1.9, 1.9, 1.6, 1.6, st=1.8, ht=1.5), ring(0, 5.7, 6, base, 1.8, 1.8, R, R),
        poly((3.1, 6.6), (5.1, 6.6), (7.8, base), (5.3, base)))
    ring_at = rounded(0, 0, 14, 17, 5.5, 5.5, 5.5, 5.5) - rounded(1.7, 1.5, 12.3, 15.5, 4.3, 4.3, 4.3, 4.3) - box(11, 11.8, 15, 14)
    add("@", 15.2, ring_at, ring(4, 4.4, 9.6, 12, 1.9, 0, 0, 1.9, st=1.8, ht=1.5), box(7.8, 4.4, 9.6, 12.4), bar(8.6, 13, 11, 1.4))
    return g


# --------------------------------------------------- the rest of Western text

def signs(g, cap, top, stem, bar, pad, bend):
    """Characters the game's sheets lack, built from the letters. cap is the
    height of a capital and top the top of a small letter."""
    middle = (top + cap) / 2
    wide = 5 if not bend else 5.8  # Width of a letter.
    cut = 1.05 if not bend else 2

    def move(shape, x=0, y=0):
        return affinity.translate(shape, x, y)

    def part(char):
        shape = g[char][1]
        return move(shape, -shape.bounds[0])

    def add(char, *shapes, gap=1.0):
        shape = join(*shapes)
        shape = move(shape, -shape.bounds[0])
        g[char] = (shape.bounds[2] + gap, move(shape, pad))

    def round_box(x0, y0, x1, y1, c=cut):
        return box(x0, y0, x1, y1, c, c, c, c, bend)

    def ring_of(x0, y0, x1, y1, st, ht, c=cut):
        return round_box(x0, y0, x1, y1, c) - round_box(x0 + st, y0 + ht, x1 - st, y1 - ht, max(.2, c - .6 * st))

    def small(char, x=0, y=0, k=.58):
        """A raised figure or letter, thickened to match the rest."""
        return move(affinity.scale(part(char), k, k, origin=(0, 0)).buffer(.13, join_style=2), x, y)

    def turn(shape):
        return affinity.rotate(shape, 180, origin=(0, 0))

    def align(shape, x, y):
        return move(shape, x - shape.bounds[0], y - shape.bounds[1])

    def width(shape):
        return shape.bounds[2]

    # Quotes and dashes.
    comma, period = part(","), part(".")
    dot = width(period)
    step = dot + .8
    high = align(comma, 0, 0)
    opening = align(turn(comma), 0, 0)
    add("\u201a", comma)
    add("\u201e", comma, move(comma, step))
    add("\u2019", high)
    add("\u201d", high, move(high, step))
    add("\u2018", opening)
    add("\u201c", opening, move(opening, step))
    add("\u2026", period, move(period, dot + 1), move(period, 2 * dot + 2))
    dash = g["-"][1].bounds
    add("\u2013", box(0, dash[1], wide + .6, dash[3]))
    add("\u2014", box(0, dash[1], 2 * wide, dash[3]))
    g["\u00ad"] = g["-"]
    add("\u2212", box(0, part("+").centroid.y - bar / 2, width(part("+")), part("+").centroid.y + bar / 2))
    size = .62
    angle = affinity.scale(part("<"), size, size * 1.15, origin=(0, 0))
    angle = align(angle, 0, middle - (angle.bounds[3] - angle.bounds[1]) / 2)
    mirrored = affinity.scale(angle, -1, 1, origin=(width(angle) / 2, 0))
    add("\u2039", angle)
    add("\u203a", mirrored)
    add("\u00ab", angle, move(angle, width(angle) + .5))
    add("\u00bb", mirrored, move(mirrored, width(angle) + .5))
    add("\u2022", round_box(0, middle - 1.8, 3.4, middle + 1.8, 1.1))
    add("\u00b7", align(period, 0, middle - dot / 2))
    add("\u00a1", align(turn(part("!")), 0, top))
    add("\u00bf", align(turn(part("?")), 0, top))
    third = cap * .27
    cross = box(wide / 2 - stem / 2, 0, wide / 2 + stem / 2, cap * 1.12)
    add("\u2020", cross, box(0, third, wide, third + bar))
    add("\u2021", cross, box(0, third, wide, third + bar), box(0, cap * .72, wide, cap * .72 + bar))
    add("\u00a6", part("|") - box(-1, cap * .5, 9, cap * .5 + 1.5))

    # Money.
    c = part("C")
    add("\u20ac", move(c, 1), box(0, cap * .33, width(c) * .75, cap * .33 + bar * .8), box(0, cap * .55, width(c) * .75, cap * .55 + bar * .8))
    mid = cap * .47
    add("\u00a3", box(.8, 0, wide + .3, cap, tl=cut, bend=bend) - box(.8 + stem, bar, 9, cap + 1, tl=cut / 2, bend=bend),
        box(0, mid, wide - .9, mid + bar), box(0, cap - bar, wide + .3, cap))
    vee = poly((0, 0), (stem, 0), (wide / 2 + .3, cap * .4), (wide + .6 - stem, 0), (wide + .6, 0),
               (wide / 2 + .3 + stem / 2, cap * .58), (wide / 2 + .3 - stem / 2, cap * .58))
    add("\u00a5", vee, box(wide / 2 + .3 - stem / 2, cap * .5, wide / 2 + .3 + stem / 2, cap),
        box(.3, cap * .53, wide + .3, cap * .53 + bar * .75), box(.3, cap * .72, wide + .3, cap * .72 + bar * .75))
    cent = part("c")
    x = width(cent) / 2 + .2
    add("\u00a2", cent, box(x - .65, top - 1.4, x + .65, top + bar), box(x - .65, cap - bar, x + .65, cap + 1.4))
    tail = cap + 2.3
    f = part("f")
    left = stem * .4 if bend else 0
    hook = box(-1.6, top, stem, tail, br=cut * .8, bend=bend) - box(-3, 0, 0, tail - bar)
    add("\u0192", move(f, 1.6), move(hook, 1.6 + left))
    spokes = [affinity.rotate(box(-.6, -3.9, .6, 3.9), a, origin=(0, 0)) for a in (45, 135)]
    add("\u00a4", move(join(ring_of(-2.7, -2.7, 2.7, 2.7, 1.3, 1.2), join(*spokes) - round_box(-2, -2, 2, 2)), 3, middle))

    # Marks and figures.
    add("\u00b0", ring_of(0, 0, 3.6, 3.7, 1.15, 1.05, cut * .8))
    plus = part("+")
    add("\u00b1", align(plus, 0, cap - bar - 1 - (plus.bounds[3] - plus.bounds[1])), box(0, cap - bar, width(plus), cap))
    add("\u00d7", affinity.rotate(plus, 45, origin="centroid"))
    y = plus.centroid.y
    add("\u00f7", box(0, y - bar / 2, wide, y + bar / 2), align(period, wide / 2 - dot / 2, y - bar / 2 - dot - .7),
        align(period, wide / 2 - dot / 2, y + bar / 2 + .7))
    add("\u00ac", box(0, middle - 1, wide, middle - 1 + bar), box(wide - 1.5, middle - 1, wide, middle + 2.2))
    for char, figure in (("\u00b9", "1"), ("\u00b2", "2"), ("\u00b3", "3")):
        add(char, small(figure))
    drop = cap * .42
    for char, (a, b) in (("\u00bc", "14"), ("\u00bd", "12"), ("\u00be", "34")):
        first = small(a)
        x = width(first) + .3
        add(char, first, stroke(x + 2.6, 0, x + .3, cap, 1.3), small(b, x + 2.7, drop))
    for char, letter in (("\u00aa", "a"), ("\u00ba", "o")):
        raised = small(letter, 0, -top * .58, .62)
        low = raised.bounds[3]
        add(char, raised, box(0, low + .6, width(raised), low + 1.5))
    add("\u2122", small("T", k=.55), small("M", width(small("T", k=.55)) + .5, k=.55))
    for char, letter, k in (("\u00a9", "C", .52), ("\u00ae", "R", .5)):
        inner = small(letter, k=k)
        w, h = 9.2, (9 if not bend else 12)
        up = (cap - h) / 2
        add(char, ring_of(0, up, w, up + h, 1.05, 1, cut * 2), align(inner, w / 2 - width(inner) / 2, cap / 2 - (inner.bounds[3] - inner.bounds[1]) / 2))
    permille = part("%")
    ring = permille & box(width(permille) / 2 + (.2 if not bend else .3), cap * .45, 99, 99)
    ring = max(ring.geoms, key=lambda shape: shape.area) if isinstance(ring, MultiPolygon) else ring
    add("\u2030", permille, move(ring, width(ring) - ring.bounds[0] + .8))
    w, thin, flat = wide - .4, stem * .8, bar * .85  # A ring with a hook above and one below.
    y0, y1, y2 = cap * .3, cap * .82, cap * 1.12
    add("\u00a7", ring_of(0, y0, w, y1, thin, flat, cut * .8), box(0, 0, w, y0 + cut + .6, tl=cut * .8, bend=bend) - box(thin, flat, 9, cap),
        box(0, y1 - cut - .6, w, y2, br=cut * .8, bend=bend) - box(-1, 0, w - thin, y2 - flat))
    leg = 1.35
    add("\u00b6", box(0, 0, 3.6, cap * .55, tl=cut, bl=cut, bend=bend), box(3.4 - leg, 0, 3.4, cap * 1.15), box(1, 0, 3.4 + leg + 1, bar),
        box(4.4, 0, 4.4 + leg, cap * 1.15))

    # Letters of the North and West.
    a, e, o = part("A"), part("E"), part("O")
    if bend:
        add("\u00c6", poly((2.7, 0), (4.6, 0), (4.1, 2.6), (2.15, cap), (0, cap)), move(e, 3.7), box(1.4, 9.4, 4.5, 11))
    else:
        add("\u00c6", a, move(e & box(stem, -1, 9, 99), width(a) - stem), box(width(a) - stem, 0, width(a) + 1, cap) & box(0, 0, 9, bar))
    add("\u0152", o, move(e, width(o) - stem) | box(width(o) - stem, 0, width(o), cap))
    add("\u00e6", part("a"), move(part("e"), width(part("a")) - stem * .95))
    add("\u0153", part("o"), move(part("e"), width(part("o")) - stem * .95))
    for char, letter, y0 in (("\u00d8", "O", 0), ("\u00f8", "o", top)):
        shape = part(letter)
        w = width(shape)
        add(char, shape, stroke(w - .1, y0 - .9, .1, cap + .9, 1.25))
    d = part("D")
    for char in "\u00d0\u0110":
        add(char, move(d, 1), box(0, mid, 1 + stem + .9, mid + bar))
    d = part("d")
    add("\u0111", d, box(width(d) - stem - 1.2, .7, width(d) + .8, .7 + bar * .8))
    for char, letter in (("\u0141", "L"), ("\u0142", "l")):
        shape = part(letter)
        add(char, move(shape, .9), poly((0, cap * .55), (0, cap * .69), (stem + 1.8, cap * .47), (stem + 1.8, cap * .33)))
    small_o = affinity.scale(part("o"), 1, .84, origin=(0, cap))
    w, low = width(small_o), small_o.bounds[1]
    add("\u00f0", small_o, poly((.7, 0), (2.7, 0), (w, low + 1), (w, middle + 1), (w - stem, middle + 1), (w - stem, low + 1)),
        stroke(.6, low * .72, w - .9, .1, 1.1) if bend else poly((.3, 1.5), (3.7, -.3), (4.2, .5), (.8, 2.3)))
    bowl = box(0, cap * .2, wide, cap * .8, tr=cut, br=cut, bend=bend) - box(stem, cap * .2 + bar, wide - stem, cap * .8 - bar, tr=cut / 2, br=cut / 2, bend=bend)
    add("\u00de", box(0, 0, stem, cap), bowl)
    add("\u00fe", part("p"), box(0, 0, width(part("l")), top + 2))
    b = part("B")
    w = width(b)
    add("\u00df", (b & box(0, 0, w, cap, tl=cut, bend=bend)) - box(stem, cap - bar - .2, stem + .65, cap + 1))
    g["\u00b5"] = (g["u"][0], join(g["u"][1], box(pad, top, pad + stem * .95, cap + 2.3)))


# --------------------------------------------------------------------- accents

def accents(g, cap, small_top, weight, pad):
    """Every letter of Latin-1 and Latin Extended-A made of a letter and a mark."""
    k = weight / 2
    acute = poly((1.6, -2.2), (0, -2.2), (-1, 0), (.3, 0))
    hat = poly((-.7, -2.2), (.7, -2.2), (2, 0), (.7, 0), (0, -1.1), (-.7, 0), (-2, 0))
    marks = {"\u0300": affinity.scale(acute, -1, 1, origin=(0, 0)), "\u0301": acute, "\u0302": hat,
             "\u0303": poly((-2, -.4), (-2, -1.5), (-1.1, -2.1), (.7, -1.4), (2, -2.1), (2, -.9), (1.1, -.2), (-.7, -.9)),
             "\u0304": box(-1.9, -1.5, 1.9, -.3),
             "\u0306": poly((-2, -2.2), (-.9, -2.2), (-.5, -1.2), (.5, -1.2), (.9, -2.2), (2, -2.2), (1.4, -.6), (.8, 0), (-.8, 0), (-1.4, -.6)),
             "\u0307": box(-k * .8, -1.7, k * .8, 0),
             "\u0308": join(box(-1.5 - k * .5, -1.7, -1.5 + k, 0), box(1.5 - k, -1.7, 1.5 + k * .5, 0)),
             "\u030a": box(-1.4, -2.6, 1.4, 0, .8, .8, .8, .8) - box(-.5, -1.7, .5, -.9),
             "\u030b": join(affinity.translate(acute, -1.1), affinity.translate(acute, 1.2)),
             "\u030c": affinity.scale(hat, 1, -1, origin=(0, -1.1))}
    # Below the line, down from the letter's foot.
    below = {"\u0327": poly((-.4, -.3), (.9, -.3), (.9, 2), (-1, 2), (-1, 1.1), (-.4, 1.1)),
             "\u0328": poly((.2, -.3), (1.4, -.3), (.7, .8), (.7, 1.1), (1.7, 1.1), (1.7, 2), (-.5, 2), (-.5, .7)),
             "\u0326": poly((-.6, .5), (.8, .5), (.5, 2.1), (-.6, 2.1))}
    for code in [*range(0xC0, 0x180), 0x218, 0x219, 0x21A, 0x21B]:
        char = chr(code)
        pieces = unicodedata.normalize("NFD", char)
        if len(pieces) != 2:
            continue
        letter, mark = pieces
        advance, shape = g[{"i": "\u0131", "j": "\u0237"}.get(letter, letter) if mark not in below else letter]
        x0, _, x1, bottom = shape.bounds
        middle = (x0 + x1) / 2
        if letter in "dlLt" and mark == "\u030c":  # These carry an apostrophe instead.
            slash = poly((0, 0), (1.4, 0), (.8, 2.6), (0, 2.6))
            x = x1 + .5 if letter != "L" else x0 + weight + 1
            g[char] = (max(advance, x + 2.2), join(shape, affinity.translate(slash, x)))
        elif letter in "GKLNRkln" and mark == "\u0327":  # Latvian cedillas are drawn as commas.
            g[char] = (advance, join(shape, affinity.translate(below["\u0326"], middle, bottom)))
        elif letter == "g" and mark == "\u0327":
            g[char] = (advance, join(shape, affinity.translate(affinity.rotate(below["\u0326"], 180, origin=(0, 0)), middle, small_top - .3)))
        elif mark in below:
            x = middle if mark != "\u0328" else x1 - 1.6
            g[char] = (advance, join(shape, affinity.translate(below[mark], x, bottom)))
        else:
            y = small_top - 1
            if letter.isupper():  # Room above the line is short, so lower the letter's top.
                shape = affinity.scale(shape, 1, .86, origin=(0, bottom))
                y = bottom * .14 - .8
            elif letter in "hl":
                shape = affinity.scale(shape, 1, .86, origin=(0, bottom))
                y = bottom * .14 - .8
            mark_shape = affinity.translate(marks[mark], middle, y)
            # A mark wider than a narrow letter needs room of its own.
            over = max(0, pad - mark_shape.bounds[0] - .3)
            right = max(0, mark_shape.bounds[2] - (advance - (1 - pad)) - .3)
            g[char] = (advance + over + right, affinity.translate(join(shape, mark_shape), over))
    for char, mark in (("\u00b4", "\u0301"), ("\u02c6", "\u0302"), ("\u02dc", "\u0303"), ("\u00af", "\u0304"), ("\u00a8", "\u0308"),
                       ("\u02c7", "\u030c"), ("\u02d8", "\u0306"), ("\u02d9", "\u0307"), ("\u02da", "\u030a"), ("\u02dd", "\u030b")):
        shape = marks[mark]
        g[char] = (shape.bounds[2] - shape.bounds[0] + 1, affinity.translate(shape, pad - shape.bounds[0], small_top - 1))
    for char, mark in (("\u00b8", "\u0327"), ("\u02db", "\u0328")):
        shape = below[mark]
        g[char] = (shape.bounds[2] - shape.bounds[0] + 1, affinity.translate(shape, pad - shape.bounds[0], cap))


# ---------------------------------------------------------------------- curves

def unit(x, y):
    length = math.hypot(x, y) or 1
    return x / length, y / length


def fit(points, start, end, tolerance):
    """Bezier curves through a run of points, given the directions at its ends."""
    first, last = points[0], points[-1]
    chord = math.dist(first, last)
    if len(points) == 2:
        third = chord / 3
        return [(first, (first[0] + start[0] * third, first[1] + start[1] * third), (last[0] - end[0] * third, last[1] - end[1] * third), last)]
    at = [0.0]
    for a, b in zip(points, points[1:]):
        at.append(at[-1] + math.dist(a, b))
    at = [t / at[-1] for t in at]
    for _ in range(6):
        c00 = c01 = c11 = x0 = x1 = 0.0
        for t, p in zip(at, points):
            u = 1 - t
            b0, b1, b2, b3 = u ** 3, 3 * u * u * t, 3 * u * t * t, t ** 3
            rest = [p[i] - first[i] * (b0 + b1) - last[i] * (b2 + b3) for i in (0, 1)]
            a0, a1 = (start[0] * b1, start[1] * b1), (-end[0] * b2, -end[1] * b2)
            c00 += a0[0] ** 2 + a0[1] ** 2
            c01 += a0[0] * a1[0] + a0[1] * a1[1]
            c11 += a1[0] ** 2 + a1[1] ** 2
            x0 += a0[0] * rest[0] + a0[1] * rest[1]
            x1 += a1[0] * rest[0] + a1[1] * rest[1]
        det = c00 * c11 - c01 * c01
        near, far = ((x0 * c11 - x1 * c01) / det, (c00 * x1 - c01 * x0) / det) if abs(det) > 1e-9 else (0, 0)
        if near < chord * .01 or far < chord * .01:
            near = far = chord / 3
        curve = (first, (first[0] + start[0] * near, first[1] + start[1] * near), (last[0] - end[0] * far, last[1] - end[1] * far), last)

        def spot(t):
            u = 1 - t
            w = (u ** 3, 3 * u * u * t, 3 * u * t * t, t ** 3)
            return tuple(sum(w[j] * curve[j][i] for j in range(4)) for i in (0, 1))

        errors = [math.dist(spot(t), p) for t, p in zip(at, points)]
        worst = max(range(len(points)), key=errors.__getitem__)
        if errors[worst] <= tolerance:
            return [curve]
        for i in range(1, len(points) - 1):  # Move each point to the nearest place on the curve.
            t, u = at[i], 1 - at[i]
            slope = [3 * u * u * (curve[1][j] - first[j]) + 6 * u * t * (curve[2][j] - curve[1][j]) + 3 * t * t * (last[j] - curve[2][j]) for j in (0, 1)]
            here = spot(t)
            size = slope[0] ** 2 + slope[1] ** 2
            if size:
                at[i] = min(1.0, max(0.0, t - ((here[0] - points[i][0]) * slope[0] + (here[1] - points[i][1]) * slope[1]) / size))
    worst = min(max(worst, 1), len(points) - 2)
    before, after = points[worst - 1], points[worst + 1]
    way = unit(after[0] - before[0], after[1] - before[1])
    return fit(points[:worst + 1], start, way, tolerance) + fit(points[worst:], way, end, tolerance)


def draw(pen, ring, short):
    """Draw a closed outline: edges longer than short stay straight, and the
    runs of small steps between them become curves."""
    points = [ring[0]]
    for point in ring[1:]:
        if math.dist(point, points[-1]) > .5:
            points.append(point)
    if math.dist(points[0], points[-1]) <= .5:
        points.pop()
    count = len(points)
    edge = [(points[(i + 1) % count][0] - points[i][0], points[(i + 1) % count][1] - points[i][1]) for i in range(count)]
    straight = [math.hypot(*e) > short for e in edge]
    first = straight.index(True) if True in straight else 0

    def direction(i, neighbour):
        """Along the straight neighbour when the join is smooth."""
        own, other = unit(*edge[i % count]), unit(*edge[neighbour % count])
        return other if straight[neighbour % count] and own[0] * other[0] + own[1] * other[1] > .9 else own

    def whole(p):
        return round(p[0]), round(p[1])

    pen.moveTo(whole(points[first]))
    i = first
    while i < first + count:
        if straight[i % count]:
            i += 1
            if i < first + count:
                pen.lineTo(whole(points[i % count]))
            continue
        j = i
        while j < first + count and not straight[j % count]:
            j += 1
        run = [points[n % count] for n in range(i, j + 1)]
        for curve in fit(run, direction(i, i - 1), direction(j - 1, j), 1.2):
            quadratic = curve_to_quadratic(curve, .8)
            pen.qCurveTo(*[whole(p) for p in quadratic[1:]])
        i = j
    pen.closePath()


# --------------------------------------------------------------------- spacing

def kerning(glyphs, cap):
    """Move pairs such as AV closer. The gap between two letters is averaged over
    their height and compared with that of two straight stems."""
    letters = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
    others = ".,-'\u2019\u201d\u2018\u201c\u2026\u2013"
    rows = [cap * (i + .5) / 28 for i in range(28)]
    deep = 2.6

    def sides(char):
        advance, shape = glyphs[char]
        left, right = [], []
        for y in rows:
            line = shape & box(-9, y - .05, 99, y + .05)
            left.append(line.bounds[0] if not line.is_empty else None)
            right.append(advance - line.bounds[2] if not line.is_empty else None)
        return left, right

    profile = {char: sides(char) for char in letters + others}

    def gaps(a, b):
        return [min(deep, x + y) if x is not None and y is not None else deep for x, y in zip(profile[a][1], profile[b][0])]

    normal = gaps("H", "H")[0]
    pairs = {}
    for a in letters + others:
        for b in letters + others:
            if a in others and b in others:
                continue
            gap = gaps(a, b)
            spare = sum(gap) / len(gap) - normal
            move = min((spare - .55) * .9, 1.0)
            # Never let the letters come closer than two stems.
            clear = [x + y for x, y in zip(profile[a][1], profile[b][0]) if x is not None and y is not None]
            near = min((x + y for i, x in enumerate(profile[a][1]) if x is not None
                        for j, y in enumerate(profile[b][0]) if y is not None and abs(i - j) <= 2), default=9)
            move = min(move, min(clear, default=9) - normal * .9, near - normal * .7)
            if move > .15:
                pairs[a, b] = move
    return pairs


def finish(name, file, glyphs, capital, soften, small_top, weight, pad, bar, bend):
    dot = glyphs["i"][1]
    glyphs["\u0131"] = (glyphs["i"][0], dot - box(-1, -2, 9, small_top - .1))
    glyphs["\u0237"] = (glyphs["j"][0], glyphs["j"][1] - box(-1, -2, 9, small_top - .1))
    signs(glyphs, capital, small_top, weight, bar, pad, bend)
    accents(glyphs, capital, small_top, weight, pad)
    glyphs["\u00a0"] = glyphs[" "]

    scale = CAPITALS / capital
    order, outlines, metrics, characters, names = [".notdef"], {}, {}, {}, {}
    pen = TTGlyphPen(None)
    for edge in ([(100, 0), (100, 1400), (900, 1400), (900, 0)], [(220, 120), (780, 120), (780, 1280), (220, 1280)]):
        pen.moveTo(edge[0])
        for point in edge[1:]:
            pen.lineTo(point)
        pen.closePath()
    outlines[".notdef"], metrics[".notdef"] = pen.glyph(), (1000, 100)
    for char, (advance, shape) in sorted(glyphs.items()):
        glyph_name = UV2AGL.get(ord(char), f"uni{ord(char):04X}")
        if glyph_name in outlines:
            glyph_name = f"uni{ord(char):04X}"
        order.append(glyph_name)
        names[char] = characters[ord(char)] = glyph_name
        pen = TTGlyphPen(None)
        if shape is not None:
            # Take the hard edge off every corner.
            shape = shape.buffer(-soften, quad_segs=8).buffer(2 * soften, quad_segs=8).buffer(-soften, quad_segs=8).simplify(.0001)
            shape = affinity.affine_transform(shape, [scale, 0, 0, -scale, 0, CAPITALS])
            for part in shape.geoms if isinstance(shape, MultiPolygon) else [shape]:
                part = orient(part, -1)
                for edge in (part.exterior, *part.interiors):
                    draw(pen, list(edge.coords[:-1]), .2 * scale)
        outlines[glyph_name] = pen.glyph()
        metrics[glyph_name] = (round(advance * scale), 0)
    builder = FontBuilder(EM, isTTF=True)
    builder.setupGlyphOrder(order)
    builder.setupCharacterMap(characters)
    builder.setupGlyf(outlines)
    glyf = builder.font["glyf"]
    builder.setupHorizontalMetrics({n: (a, getattr(glyf[n], "xMin", 0) or 0) for n, (a, _) in metrics.items()})
    highest = max(getattr(glyf[n], "yMax", 0) for n in order)
    lowest = min(getattr(glyf[n], "yMin", 0) for n in order)
    up, down = max(1800, highest), min(-500, lowest)
    builder.setupHorizontalHeader(ascent=up, descent=down)
    postscript = name.replace(" ", "") + "-Regular"
    builder.setupNameTable({
        "copyright": "Copyright 2026 The Revival Fonts Project Authors",
        "licenseDescription": "This Font Software is licensed under the SIL Open Font License, Version 1.1. "
                              "This license is available with a FAQ at: https://openfontlicense.org",
        "licenseInfoURL": "https://openfontlicense.org",
        "familyName": name, "styleName": "Regular", "uniqueFontIdentifier": f"{VERSION};{postscript}", "fullName": name,
        "version": f"Version {VERSION}", "psName": postscript,
        "description": "Redrawn by hand as outlines after the interface lettering of a 1997 strategy game."})
    builder.setupOS2(version=4, fsType=0, usWeightClass=400, fsSelection=0x40 | 0x80, sTypoAscender=up, sTypoDescender=down, sTypoLineGap=0,
                     usWinAscent=up, usWinDescent=-down, sCapHeight=CAPITALS, sxHeight=round((capital - small_top) * scale),
                     yStrikeoutPosition=round(CAPITALS * .36), yStrikeoutSize=round(bar * scale * .7), achVendID="NONE", usBreakChar=32)
    builder.setupPost(underlinePosition=-220, underlineThickness=round(bar * scale * .7))
    pairs = kerning(glyphs, capital)
    rules = "\n".join(f"    pos {names[a]} {names[b]} {-round(move * scale)};" for (a, b), move in pairs.items())
    builder.addOpenTypeFeatures(f"languagesystem DFLT dflt;\nlanguagesystem latn dflt;\nfeature kern {{\n{rules}\n}} kern;\n")
    font = builder.font
    font["OS/2"].recalcUnicodeRanges(font)
    font["OS/2"].recalcCodePageRanges(font)
    font["OS/2"].recalcAvgCharWidth(font)
    # No hinting: ask for smooth edges at every size.
    font["gasp"] = gasp = newTable("gasp")
    gasp.gaspRange = {0xFFFF: 0x000F}
    font["prep"] = prep = newTable("prep")
    prep.program = Program()
    prep.program.fromBytecode(bytes((0xB8, 0x01, 0xFF, 0x85, 0xB0, 0x04, 0x8D)))
    font["head"].flags |= 0x8
    font["head"].fontRevision = float(VERSION)
    font["head"].created = font["head"].modified = 3881692800  # Fixed, so that the same drawing gives the same file.
    font.recalcTimestamp = False
    OUTPUT.mkdir(parents=True, exist_ok=True)
    font.save(OUTPUT / f"{file}.ttf")
    font.flavor = "woff2"
    font.save(OUTPUT / f"{file}.woff2")
    print(OUTPUT / file, len(characters), "characters,", len(pairs), "kerned pairs")


def main():
    finish("Revival Square", "RevivalSquare", square_style(), 9, .16, 2, 1.85, 0, 1.3, None)
    finish("Revival Heading", "RevivalHeading", heading_style(), 14, .1, 3, 2.1, .45, 1.7, BEND)


if __name__ == "__main__":
    main()
