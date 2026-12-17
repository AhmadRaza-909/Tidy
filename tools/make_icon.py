"""Generate Tidy's tray/app icons in src/ui/icons/ (FR-U1 state indicator).

  tidy.ico            active: blue rounded square, white check mark
  tidy_paused.ico     paused: grey rounded square, white pause bars
  tidy_attention.ico  needs attention: orange rounded square, white "!"

Development aid only: the generated .ico files are committed and embedded by
resources.rc, so building Tidy never needs Python.

Usage:  python tools/make_icon.py
"""

import math
import pathlib
import struct

SIZES = (16, 20, 24, 32, 48)  # tray sizes at 100/125/150/200/300 % scaling
SUPERSAMPLE = 4
WHITE = (0xFF, 0xFF, 0xFF)
INSET = 0.06
RADIUS = 0.22


def inside_rounded_rect(x, y):
    lo, hi = INSET, 1.0 - INSET
    if x < lo or x > hi or y < lo or y > hi:
        return False
    cx = min(max(x, lo + RADIUS), hi - RADIUS)
    cy = min(max(y, lo + RADIUS), hi - RADIUS)
    return (x - cx) ** 2 + (y - cy) ** 2 <= RADIUS**2


def dist_to_segment(px, py, a, b):
    ax, ay = a
    bx, by = b
    dx, dy = bx - ax, by - ay
    t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy)
    t = min(max(t, 0.0), 1.0)
    return math.hypot(px - (ax + t * dx), py - (ay + t * dy))


def check_mark(x, y):
    pts = ((0.28, 0.53), (0.44, 0.69), (0.74, 0.36))
    return any(dist_to_segment(x, y, pts[i], pts[i + 1]) <= 0.0575 for i in range(2))


def pause_bars(x, y):
    return 0.27 <= y <= 0.73 and (0.31 <= x <= 0.43 or 0.57 <= x <= 0.69)


def exclamation(x, y):
    bar = dist_to_segment(x, y, (0.5, 0.26), (0.5, 0.56)) <= 0.07
    dot = math.hypot(x - 0.5, y - 0.73) <= 0.08
    return bar or dot


VARIANTS = {
    "tidy.ico": ((0x25, 0x63, 0xEB), check_mark),
    "tidy_paused.ico": ((0x6B, 0x72, 0x80), pause_bars),
    "tidy_attention.ico": ((0xD9, 0x77, 0x06), exclamation),
}


def render(size, color, glyph):
    rows = []
    n = SUPERSAMPLE
    for py in range(size):
        row = []
        for px in range(size):
            cover = 0
            white = 0
            for sy in range(n):
                for sx in range(n):
                    x = (px + (sx + 0.5) / n) / size
                    y = (py + (sy + 0.5) / n) / size
                    if inside_rounded_rect(x, y):
                        cover += 1
                        if glyph(x, y):
                            white += 1
            if cover == 0:
                row.append((0, 0, 0, 0))
                continue
            w = white / cover
            rgb = tuple(round(color[i] * (1 - w) + WHITE[i] * w) for i in range(3))
            row.append((*rgb, round(255 * cover / (n * n))))
        rows.append(row)
    return rows


def bmp_entry(size, color, glyph):
    rows = render(size, color, glyph)
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = bytearray()
    for row in reversed(rows):  # DIBs are stored bottom-up
        for r, g, b, a in row:
            pixels += bytes((b, g, r, a))
    stride = ((size + 31) // 32) * 4
    mask = bytearray()
    for row in reversed(rows):
        line = bytearray(stride)
        for x, (_, _, _, a) in enumerate(row):
            if a == 0:
                line[x // 8] |= 0x80 >> (x % 8)
        mask += line
    return header + bytes(pixels) + bytes(mask)


def write_icon(path, color, glyph):
    images = [bmp_entry(s, color, glyph) for s in SIZES]
    out = bytearray(struct.pack("<HHH", 0, 1, len(images)))
    offset = 6 + 16 * len(images)
    for size, data in zip(SIZES, images):
        out += struct.pack("<BBBBHHII", size, size, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    for data in images:
        out += data
    path.write_bytes(out)
    print(f"wrote {path} ({len(out)} bytes)")


def main():
    folder = pathlib.Path(__file__).resolve().parent.parent / "src" / "ui" / "icons"
    folder.mkdir(parents=True, exist_ok=True)
    for name, (color, glyph) in VARIANTS.items():
        write_icon(folder / name, color, glyph)


if __name__ == "__main__":
    main()
