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


def hill(u, base, waves):
    return base + sum(h * math.sin(u * rate + phase) for h, rate, phase in waves)


# Back to front: resting height, waves, crest color, foot color.
LAYERS = (
    (.545, ((.040, 6.4, .2), (.012, 12, 1.2)), (240, 122, 104), (150, 58, 112)),
    (.640, ((.045, 5.6, 2.7), (.010, 10, .4)), (176, 72, 124), (92, 38, 108)),
    (.760, ((.040, 5.2, 4.9), (.008, 11, 2.0)), (104, 52, 140), (46, 26, 84)),
)


def letter(x, y, small):
    """Signed distance to a rounded L."""
    if small:  # Thicker, so it is still a letter at 16 pixels.
        return min(panel(x, y, .335, .49, .105, .32, .035), panel(x, y, .49, .71, .26, .10, .035))
    return min(panel(x, y, .325, .50, .083, .31, .028), panel(x, y, .495, .732, .253, .078, .028))


def scene(x, y, small):
    """A sunset over flowing hills, with a line of light running through it."""
    c = mix((50, 54, 96), (120, 62, 112), y * 1.6)
    sx, sy, sr = (.70, .45, .17) if small else (.665, .485, .118)
    away = math.hypot(x - sx, y - sy) - sr
    c = mix(c, (255, 150, 96), .85 * math.exp(-max(away, 0) * (7 if small else 6)))
    if away < 0:
        c = mix((255, 222, 160), (255, 246, 196), (y - sy + sr) / (2 * sr))
    for base, waves, crest, foot in LAYERS:
        depth = y - hill(x, base, waves)
        if depth > 0:
            near = math.exp(-((x - sx) / .30) ** 2)
            c = mix(mix(crest, (110, 56, 130), .55 * (1 - near)), foot, depth / .17)
            if not small:
                c = mix(c, (255, 214, 170), (.25 + .55 * near) * math.exp(-depth * 120))
    return c


def pixel(x, y, small):
    """A glass letter L in front of a sunset."""
    edge = box(x, y, .48, .225)
    if edge > 0:
        return None
    c = scene(x, y, small)
    if not small:
        for px, py, size in ((.20, .33, .011), (.80, .37, .007), (.16, .62, .006), (.87, .63, .010), (.83, .78, .005)):
            c = mix(c, (255, 220, 170), min(1, .9 * math.exp(-max(math.hypot(x - px, y - py) - size, 0) * 90)))
    d = letter(x, y, small)
    if d > 0:  # The letter's shadow lifts it off the scene.
        c = mix(c, (22, 12, 44), .50 * math.exp(-max(letter(x - .012, y - .018, small), 0) * (26 if small else 32)))
    else:
        # Frosted glass: cool at the top, violet at the corner, amber at the end of the foot.
        glass = mix((206, 208, 240), (196, 96, 226), (y - .2) * 1.75)
        glass = mix(glass, (255, 184, 92), (x - .36) * 2.7)
        c = mix(c, glass, .90 if small else .72)
        if not small:
            sweep = x - (.40 - .16 * max(0, (y - .24) / .5) ** 1.5)  # A fold of light down the stem.
            if y < .66 and sweep > 0:
                c = mix(c, (255, 226, 214), .26 * math.exp(-sweep * 14))
            c = mix(c, (255, 244, 236), .85 * max(0, 1 + d / .009))
        else:
            c = mix(c, (255, 255, 255), .30 * max(0, 1 + d / .05))
    if not small:
        line = abs(y - (.745 + .030 * math.sin(x * 8.4 + 5.4)))
        ends = max(0, 1 - abs(x - .5) * 2) ** .5
        c = mix(c, (255, 190, 104), .60 * ends * math.exp(-line * 60))
        c = mix(c, (255, 244, 204), ends * max(0, 1 - line / .006))
        c = mix(c, (190, 194, 226), .55 * max(0, 1 + edge / .014))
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
