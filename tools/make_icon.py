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


def hill(u, base, waves):
    return base + sum(h * math.sin(u * rate + phase) for h, rate, phase in waves)


# Back to front: resting height, waves, crest color, foot color.
LAYERS = (
    (.60, ((.055, 5.2, .5), (.018, 11, 1.2)), (255, 140, 122), (226, 76, 130)),
    (.71, ((.065, 4.6, 2.9), (.015, 9, .4)), (214, 66, 142), (132, 40, 150)),
    (.84, ((.060, 4.9, 5.0), (.012, 10, 2.0)), (112, 44, 168), (44, 22, 104)),
)


def pixel(x, y, small):
    """A sunset over flowing hills, filling the whole icon like a wallpaper fills a screen."""
    edge = box(x, y, .48, .225)
    if edge > 0:
        return None
    c = mix((58, 44, 150), (240, 98, 146), y * 1.75)
    c = mix(c, (255, 190, 120), (y - .34) * 3)
    sx, sy, sr = (.60, .40, .19) if small else (.61, .39, .165)
    away = math.hypot(x - sx, y - sy) - sr
    if not small:
        c = mix(c, (255, 214, 160), .30 * math.exp(-max(away, 0) * 7))
        for ring, strength in ((.075, .16), (.155, .10)):  # Soft rings, as if the light moves.
            if away < ring:
                c = mix(c, (255, 226, 186), strength)
    if away < 0:
        c = mix((255, 252, 232), (255, 206, 118), (y - sy + sr) / (2 * sr))
    for base, waves, crest, foot in LAYERS:
        depth = y - hill(x, base, waves)
        if depth > 0:
            c = mix(crest, foot, depth / .20)
            if not small:
                c = mix(c, (255, 232, 214), .55 * math.exp(-depth * 95) * (1 - .5 * abs(x - sx)))
        elif not small:
            c = mix(c, (60, 16, 90), .22 * math.exp(depth * 38))  # Shadow on what is behind.
    if not small:
        c = mix(c, (255, 255, 255), .38 * max(0, 1 + edge / .012) * max(0, 1 - y * 1.3))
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
