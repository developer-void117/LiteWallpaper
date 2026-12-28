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


def triangle(x, y, cx, cy, size, radius):
    """Signed distance to a play triangle with rounded corners."""
    s = size - radius * 1.6
    p = [(cx - s * .5, cy - s * .87), (cx + s, cy), (cx - s * .5, cy + s * .87)]
    best, inside = 9.0, True
    for i in range(3):
        (ax, ay), (bx, by) = p[i], p[(i + 1) % 3]
        ex, ey, wx, wy = bx - ax, by - ay, x - ax, y - ay
        t = max(0, min(1, (wx * ex + wy * ey) / (ex * ex + ey * ey)))
        best = min(best, math.hypot(wx - ex * t, wy - ey * t))
        inside &= ex * wy - ey * wx >= 0
    return (-best if inside else best) - radius


def pixel(x, y, small):
    if box(x, y, .48, .22) > 0:
        return None
    # Night sky: deep blue at the top, through violet, to a warm glow low down.
    c = mix((44, 52, 168), (134, 66, 226), y * 1.7 + (x - .5) * .3)
    c = mix(c, (255, 118, 156), (y - .42) * 1.7 - (x - .5) * .25)
    if not small:
        c = mix(c, (120, 200, 255), .55 * math.exp(-((x - .2) ** 2 + (y - .1) ** 2) * 9))
        waves = ((.66, .050, 5.6, .4, (96, 44, 190), .80), (.76, .045, 6.6, 2.4, (54, 30, 142), .88),
                 (.87, .035, 5.2, 4.4, (24, 18, 84), .95))
        for level, height, rate, phase, color, opacity in waves:
            if y > level + height * math.sin(x * rate + phase):
                c = mix(c, color, opacity)
        shadow = triangle(x, y - .025, .475, .47, .27, .05)
        c = mix(c, (20, 10, 60), .45 * max(0, 1 - max(shadow, 0) / .06))
        if triangle(x, y, .475, .47, .27, .05) <= 0:
            c = mix((255, 255, 255), (226, 222, 255), (y - .25) * 2)
        rim = box(x, y, .48, .22)
        c = mix(c, (255, 255, 255), .22 * max(0, 1 + rim / .014) * (1 - y))
    elif triangle(x, y, .46, .5, .36, .05) <= 0:
        c = (255, 255, 255)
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
