#!/usr/bin/env python3
"""Generate the jiepp program icon from one drawing.

The drawing below is the source of truth. This script writes

    docs/jiepp-icon.svg    the vector form (for documents)
    src/jiepp/jiepp.ico    the Windows icon linked into jiepp.exe (jiepp.rc)

The icon is an IEC 61131-3 function block with one input and one output,
and the directive braces with the hash, {#}, inside. The colors are those of
docs/jiepp-banner.svg, and a lighter navy for the body of the block.

Each icon size is drawn separately at 8x and box-filtered down. The 16, 20
and 24 px images are the hand-drawn pixel grids of HAND_DRAWN instead, since
the strokes of the drawing merge at those sizes (the braces and the hash).

Requires Pillow (pip install Pillow). Run from the repository root:

    python tools/make_icon.py          # rewrite both files
    python tools/make_icon.py --check  # exit 1 if either file differs
"""
import argparse
import io
import sys
from pathlib import Path

from PIL import Image, ImageDraw

NAVY = "#0f172a"
CELL = "#1e293b"
AMBER = "#fbbf24"
WHITE = "#f8fafc"
GREEN = "#86efac"

ICO_SIZES = [16, 20, 24, 32, 40, 48, 64, 256]
SUPERSAMPLE = 8
VIEW = 64.0

# Shapes, drawn in order, in a 64x64 view:
#   ("rrect", color, (x0, y0, x1, y1), radius)   filled rounded rectangle
#   ("stroke", color, width, [segments])         round caps and joins
# A segment is ("L", p0, p1) or ("C", p0, c1, c2, p1); a stroke's segments are
# contiguous.
SHAPES = [
    ("rrect", NAVY, (2, 2, 62, 62), 13),
    # one input and one output; the block is drawn over their inner ends
    ("stroke", GREEN, 3.4, [("L", (5, 32), (13, 32))]),
    ("stroke", GREEN, 3.4, [("L", (51, 32), (59, 32))]),
    # the block: a white frame 3 wide around the body
    ("rrect", WHITE, (11.5, 9.5, 52.5, 54.5), 3),
    ("rrect", CELL, (14.5, 12.5, 49.5, 51.5), 0.5),
    # {
    ("stroke", WHITE, 3.3, [
        ("C", (24.7, 21.06), (20.96, 21.06), (20.67, 23.36), (20.67, 26.82)),
        ("L", (20.67, 26.82), (20.67, 29.41)),
        ("C", (20.67, 29.41), (20.67, 31.14), (19.8, 32), (17.5, 32)),
        ("C", (17.5, 32), (19.8, 32), (20.67, 32.86), (20.67, 34.59)),
        ("L", (20.67, 34.59), (20.67, 37.18)),
        ("C", (20.67, 37.18), (20.67, 40.64), (20.96, 42.94), (24.7, 42.94)),
    ]),
    # }
    ("stroke", WHITE, 3.3, [
        ("C", (39.3, 21.06), (43.04, 21.06), (43.33, 23.36), (43.33, 26.82)),
        ("L", (43.33, 26.82), (43.33, 29.41)),
        ("C", (43.33, 29.41), (43.33, 31.14), (44.2, 32), (46.5, 32)),
        ("C", (46.5, 32), (44.2, 32), (43.33, 32.86), (43.33, 34.59)),
        ("L", (43.33, 34.59), (43.33, 37.18)),
        ("C", (43.33, 37.18), (43.33, 40.64), (43.04, 42.94), (39.3, 42.94)),
    ]),
    # #
    ("stroke", AMBER, 3.6, [("L", (29.96, 23.89), (28.4, 40.11))]),
    ("stroke", AMBER, 3.6, [("L", (36.2, 23.89), (34.64, 40.11))]),
    ("stroke", AMBER, 3.6, [("L", (25.59, 28.88), (38.7, 28.88))]),
    ("stroke", AMBER, 3.6, [("L", (24.97, 35.12), (38.07, 35.12))]),
]

# Pixel grids: ' ' transparent, '.' tile, '-' body of the block, 'W' frame
# and braces, 'A' hash, 'G' pins. The block is wider than in the drawing, to
# leave room for {#}. At 16 px the pins are one pixel.
PIXELS_16 = [
    " .............. ",
    ".WWWWWWWWWWWWWW.",
    ".W------------W.",
    ".W---WW--WW---W.",
    ".W--W------W--W.",
    ".W--W-A--A-W--W.",
    ".W--WAAAAAAW--W.",
    "GW-W--A--A--W-WG",
    ".W--WAAAAAAW--W.",
    ".W--W-A--A-W--W.",
    ".W--W------W--W.",
    ".W---WW--WW---W.",
    ".W------------W.",
    ".W------------W.",
    ".WWWWWWWWWWWWWW.",
    " .............. ",
]
PIXELS_20 = [
    " .................. ",
    "....................",
    "..WWWWWWWWWWWWWWWW..",
    "..W--------------W..",
    "..W---WW----WW---W..",
    "..W--W--------W--W..",
    "..W--W--------W--W..",
    "..W--W--A--A--W--W..",
    "..W--W-AAAAAA-W--W..",
    "GGW-W---A--A---W-WGG",
    "GGW-W---A--A---W-WGG",
    "..W--W-AAAAAA-W--W..",
    "..W--W--A--A--W--W..",
    "..W--W--------W--W..",
    "..W--W--------W--W..",
    "..W---WW----WW---W..",
    "..W--------------W..",
    "..WWWWWWWWWWWWWWWW..",
    "....................",
    " .................. ",
]
PIXELS_24 = [
    "  ....................  ",
    " ...................... ",
    "..WWWWWWWWWWWWWWWWWWWW..",
    "..W------------------W..",
    "..W------------------W..",
    "..W---WW--------WW---W..",
    "..W--W------------W--W..",
    "..W--W---AA--AA---W--W..",
    "..W--W---AA--AA---W--W..",
    "..W--W-AAAAAAAAAA-W--W..",
    "..W--W-AAAAAAAAAA-W--W..",
    "GGW-W----AA--AA----W-WGG",
    "GGW-W----AA--AA----W-WGG",
    "..W--W-AAAAAAAAAA-W--W..",
    "..W--W-AAAAAAAAAA-W--W..",
    "..W--W---AA--AA---W--W..",
    "..W--W---AA--AA---W--W..",
    "..W--W------------W--W..",
    "..W---WW--------WW---W..",
    "..W------------------W..",
    "..W------------------W..",
    "..WWWWWWWWWWWWWWWWWWWW..",
    " ...................... ",
    "  ....................  ",
]
HAND_DRAWN = {len(rows): rows for rows in (PIXELS_16, PIXELS_20, PIXELS_24)}
_PIXEL_COLORS = {".": NAVY, "-": CELL, "A": AMBER, "W": WHITE, "G": GREEN}


def _fmt(v):
    s = f"{v:.2f}".rstrip("0").rstrip(".")
    return "0" if s == "-0" else s


def _pt(p):
    return f"{_fmt(p[0])} {_fmt(p[1])}"


def svg_text():
    lines = [
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" width="256" height="256" role="img" aria-labelledby="title">',
        '  <title id="title">jiepp</title>',
        "  <!-- Generated by tools/make_icon.py; edit the drawing there. -->",
    ]
    for shape in SHAPES:
        if shape[0] == "rrect":
            color, (x0, y0, x1, y1), r = shape[1:]
            lines.append(
                f'  <rect x="{_fmt(x0)}" y="{_fmt(y0)}" width="{_fmt(x1 - x0)}" height="{_fmt(y1 - y0)}"'
                f' rx="{_fmt(r)}" fill="{color}"/>'
            )
            continue
        color, width, segs = shape[1:]
        d = [f"M{_pt(segs[0][1])}"]
        for seg in segs:
            if seg[0] == "L":
                d.append(f"L{_pt(seg[2])}")
            else:
                d.append(f"C{_pt(seg[2])} {_pt(seg[3])} {_pt(seg[4])}")
        lines.append(
            f'  <path d="{" ".join(d)}" fill="none" stroke="{color}" stroke-width="{_fmt(width)}"'
            ' stroke-linecap="round" stroke-linejoin="round"/>'
        )
    lines.append("</svg>")
    return "\n".join(lines) + "\n"


def _flatten(segs):
    pts = [segs[0][1]]
    for seg in segs:
        if seg[0] == "L":
            pts.append(seg[2])
            continue
        p0, c1, c2, p1 = seg[1:]
        for i in range(1, 25):
            t = i / 24
            u = 1 - t
            pts.append((
                u * u * u * p0[0] + 3 * u * u * t * c1[0] + 3 * u * t * t * c2[0] + t * t * t * p1[0],
                u * u * u * p0[1] + 3 * u * u * t * c1[1] + 3 * u * t * t * c2[1] + t * t * t * p1[1],
            ))
    return pts


def render_pixels(rows):
    img = Image.new("RGBA", (len(rows[0]), len(rows)), (0, 0, 0, 0))
    for y, row in enumerate(rows):
        for x, ch in enumerate(row):
            if ch != " ":
                img.putpixel((x, y), Image.new("RGBA", (1, 1), _PIXEL_COLORS[ch]).getpixel((0, 0)))
    return img


def render(size):
    if size in HAND_DRAWN:
        return render_pixels(HAND_DRAWN[size])
    big = size * SUPERSAMPLE
    k = big / VIEW
    img = Image.new("RGBA", (big, big), (0, 0, 0, 0))
    draw = ImageDraw.Draw(img)
    for shape in SHAPES:
        if shape[0] == "rrect":
            color, (x0, y0, x1, y1), r = shape[1:]
            draw.rounded_rectangle((x0 * k, y0 * k, x1 * k, y1 * k), radius=r * k, fill=color)
            continue
        color, width, segs = shape[1:]
        w = width * k
        pts = [(x * k, y * k) for x, y in _flatten(segs)]
        draw.line(pts, fill=color, width=max(1, round(w)), joint="curve")
        rad = w / 2
        for px, py in (pts[0], pts[-1]):
            draw.ellipse((px - rad, py - rad, px + rad, py + rad), fill=color)
    return img.reduce(SUPERSAMPLE)


def ico_bytes():
    images = [render(s) for s in ICO_SIZES]
    buf = io.BytesIO()
    images[-1].save(buf, format="ICO", sizes=[(s, s) for s in ICO_SIZES], append_images=images[:-1])
    return buf.getvalue()


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--check", action="store_true", help="exit 1 if a generated file differs")
    ap.add_argument("--root", default=".", help="repository root (default: current directory)")
    args = ap.parse_args()
    root = Path(args.root)
    outputs = {
        root / "docs" / "jiepp-icon.svg": svg_text().encode("utf-8"),
        root / "src" / "jiepp" / "jiepp.ico": ico_bytes(),
    }
    stale = [p for p, data in outputs.items() if not p.is_file() or p.read_bytes() != data]
    if args.check:
        for p in stale:
            print(f"make_icon: {p} is out of date", file=sys.stderr)
        return 1 if stale else 0
    for p, data in outputs.items():
        p.write_bytes(data)
        print(f"make_icon: wrote {p}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
