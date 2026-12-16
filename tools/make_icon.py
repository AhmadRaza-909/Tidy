"""Generate the placeholder tray/app icon at src/ui/icons/tidy.ico.

Development aid only: the generated .ico is committed and embedded by
resources.rc, so building Tidy never needs Python. Final state icons
(active, paused, attention) replace this in M4.

Usage:  python tools/make_icon.py
"""

import math
import pathlib
import struct

SIZES = (16, 20, 24, 32, 48)  # tray sizes at 100/125/150/200/300 % scaling
SUPERSAMPLE = 4
BLUE = (0x25, 0x63, 0xEB)
WHITE = (0xFF, 0xFF, 0xFF)

# Shape in unit coordinates (0..1, y down).
INSET = 0.06
RADIUS = 0.22
CHECK = ((0.28, 0.53), (0.44, 0.69), (0.74, 0.36))
STROKE = 0.115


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


def on_check(x, y):
    half = STROKE / 2
    return any(dist_to_segment(x, y, CHECK[i], CHECK[i + 1]) <= half for i in range(len(CHECK) - 1))


def render(size):
    """Return rows of (r, g, b, a) tuples, top row first."""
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
                        if on_check(x, y):
                            white += 1
            total = n * n
            if cover == 0:
                row.append((0, 0, 0, 0))
                continue
            w = white / cover
            rgb = tuple(round(BLUE[i] * (1 - w) + WHITE[i] * w) for i in range(3))
            row.append((*rgb, round(255 * cover / total)))
        rows.append(row)
    return rows


def bmp_entry(size):
    rows = render(size)
    header = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    pixels = bytearray()
    for row in reversed(rows):  # DIBs are stored bottom-up
        for r, g, b, a in row:
            pixels += bytes((b, g, r, a))
    mask_stride = ((size + 31) // 32) * 4
    mask = bytearray()
    for row in reversed(rows):
        line = bytearray(mask_stride)
        for x, (_, _, _, a) in enumerate(row):
            if a == 0:
                line[x // 8] |= 0x80 >> (x % 8)
        mask += line
    return header + bytes(pixels) + bytes(mask)


def main():
    images = [bmp_entry(s) for s in SIZES]
    out = bytearray(struct.pack("<HHH", 0, 1, len(images)))
    offset = 6 + 16 * len(images)
    for size, data in zip(SIZES, images):
        dim = 0 if size >= 256 else size
        out += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    for data in images:
        out += data
    target = pathlib.Path(__file__).resolve().parent.parent / "src" / "ui" / "icons" / "tidy.ico"
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(out)
    print(f"wrote {target} ({len(out)} bytes, sizes {SIZES})")


if __name__ == "__main__":
    main()
