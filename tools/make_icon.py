"""Draws res/app.ico. Original artwork, standard library only.

Usage: python tools/make_icon.py [preview.png]
"""
import math
import struct
import sys
import zlib
from pathlib import Path


def mix(a, b, t):
    t = max(0.0, min(1.0, t))
    return tuple(a[i] + (b[i] - a[i]) * t for i in range(3))


def box(x, y, half, radius):
    """Signed distance to a rounded square centred at 0.5, 0.5."""
    dx, dy = abs(x - .5) - half + radius, abs(y - .5) - half + radius
    return math.hypot(max(dx, 0), max(dy, 0)) + min(max(dx, dy), 0) - radius


def panel(x, y, cx, cy, w, h, radius):
    """Signed distance to a rounded rectangle; w and h are half sizes."""
    dx, dy = abs(x - cx) - w + radius, abs(y - cy) - h + radius
    return math.hypot(max(dx, 0), max(dy, 0)) + min(max(dx, dy), 0) - radius


def scene(u, v):
    """The wallpaper on the screen: a low sun over drifting hills. u, v run 0 to 1."""
    c = mix((74, 70, 214), (255, 122, 150), v * 1.45)
    c = mix(c, (255, 196, 120), (v - .45) * 1.5)
    sun = math.hypot((u - .64) * 1.5, v - .42)
    c = mix(c, (255, 226, 170), .6 * math.exp(-max(sun - .16, 0) * 9))
    if sun < .17:
        c = (255, 246, 220)
    for level, height, rate, phase, color in ((.62, .09, 6.2, .3, (150, 66, 196)), (.75, .08, 7.4, 2.6, (92, 44, 168)),
                                              (.90, .06, 5.4, 4.9, (48, 28, 116))):
        if v > level + height * math.sin(u * rate + phase):
            c = color
    return c


def pixel(x, y, small):
    if box(x, y, .48, .22) > 0:
        return None
    c = mix((46, 50, 92), (18, 18, 40), y * 1.1)
    if small:  # The screen fills more of the icon, without a stand detail that would blur.
        cy, w, h, frame, radius = .45, .37, .27, .055, .07
        foot = panel(x, y, .5, .82, .17, .035, .03)
    else:
        cy, w, h, frame, radius = .44, .355, .255, .028, .055
        foot = panel(x, y, .5, .805, .15, .02, .02)
        glow = panel(x, y, .5, cy, w, h, radius)
        c = mix(c, (190, 110, 255), .55 * math.exp(-max(glow, 0) * 13))
        if abs(x - .5) < .05 and cy + h <= y <= .80:
            c = (176, 180, 214)
        rim = box(x, y, .48, .22)
        c = mix(c, (255, 255, 255), .2 * max(0, 1 + rim / .014) * (1 - y))
    if foot <= 0:
        c = (228, 230, 248)
    if panel(x, y, .5, cy, w, h, radius) <= 0:
        c = (240, 241, 252)
    if panel(x, y, .5, cy, w - frame, h - frame, max(radius - frame, .02)) <= 0:
        c = scene((x - .5 + w - frame) / (2 * (w - frame)), (y - cy + h - frame) / (2 * (h - frame)))
    return c


def png(n):
    ss = 3 if n > 100 else 6
    small = n <= 24
    raw = bytearray()
    for j in range(n):
        raw.append(0)
        for i in range(n):
            total, hits = [0.0, 0.0, 0.0], 0
            for a in range(ss * ss):
                c = pixel((i + (a % ss + .5) / ss) / n, (j + (a // ss + .5) / ss) / n, small)
                if c:
                    hits += 1
                    total = [total[k] + c[k] for k in range(3)]
            raw += bytes([min(255, round(v / hits)) if hits else 0 for v in total] + [round(255 * hits / ss / ss)])

    def chunk(tag, data):
        return struct.pack('>I', len(data)) + tag + data + struct.pack('>I', zlib.crc32(tag + data))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', n, n, 8, 6, 0, 0, 0)) +
            chunk(b'IDAT', zlib.compress(bytes(raw), 9)) + chunk(b'IEND', b''))


sizes = [16, 20, 24, 32, 40, 48, 64, 256]
images = [png(s) for s in sizes]
out = struct.pack('<HHH', 0, 1, len(sizes))
offset = 6 + 16 * len(sizes)
for size, image in zip(sizes, images):
    out += struct.pack('<BBBBHHII', size % 256, size % 256, 0, 0, 1, 32, len(image), offset)
    offset += len(image)
(Path(__file__).parent.parent / 'res' / 'app.ico').write_bytes(out + b''.join(images))
if len(sys.argv) > 1:
    Path(sys.argv[1]).write_bytes(images[-1])
    Path(sys.argv[1]).with_suffix('.small.png').write_bytes(images[3])
