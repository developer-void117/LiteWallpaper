// Draws res/app.ico: a white sun cut by waves, on soft gradients.
// Original artwork, no packages needed.
//
// Usage: node tools/make_icon.mjs [preview.png]
import fs from 'node:fs';
import path from 'node:path';
import zlib from 'node:zlib';
import { fileURLToPath } from 'node:url';

const clamp = (v, a = 0, b = 1) => Math.max(a, Math.min(b, v));
const mix = (a, b, t) => a.map((v, i) => v + (b[i] - v) * clamp(t));

// Signed distance to the rounded square the icon sits on.
function tile(x, y) {
  const radius = 0.225, dx = Math.abs(x - 0.5) - 0.48 + radius, dy = Math.abs(y - 0.5) - 0.48 + radius;
  return Math.hypot(Math.max(dx, 0), Math.max(dy, 0)) + Math.min(Math.max(dx, dy), 0) - radius;
}

const ramp = (colors, t) => {
  const at = clamp(t) * (colors.length - 1), i = Math.min(colors.length - 2, Math.floor(at));
  return mix(colors[i], colors[i + 1], at - i);
};

// Overlapping discs of soft color, back to front: centre, radius, gradient direction and offset, colors.
const DISCS = [
  [[0.5, 0.5], 9, [0.9, 0.45, -0.15], [[176, 92, 214], [232, 190, 250], [84, 206, 255]]],
  [[1.02, 0.02], 0.60, [0.75, 0.9, -0.55], [[84, 206, 255], [70, 170, 250], [28, 104, 226]]],
  [[1.16, 0.80], 0.56, [0.5, 1, -0.75], [[255, 138, 246], [238, 168, 255], [84, 206, 255]]],
  [[0.60, 1.30], 0.62, [1.3, 0.2, -0.35], [[84, 206, 255], [120, 190, 255], [250, 236, 196]]],
  [[-0.10, 0.96], 0.66, [0.9, 0.9, -0.55], [[255, 176, 206], [255, 138, 246], [96, 160, 255]]],
  [[-0.16, 0.30], 0.46, [0.3, 1.1, -0.05], [[150, 120, 240], [196, 160, 246], [255, 176, 206]]],
];

function background(x, y, small) {
  let c = [0, 0, 0];
  for (const [[cx, cy], radius, [a, b, offset], colors] of DISCS) {
    const d = Math.hypot(x - cx, y - cy) - radius;
    if (d < 0) {
      c = ramp(colors, x * a + y * b + offset);
      if (!small) c = mix(c, [255, 255, 255], 0.3 * Math.exp(d * 28));  // A light edge...
    } else if (!small) {
      c = mix(c, [60, 30, 150], 0.2 * Math.exp(-d * 22));  // ...and a soft shadow on what is behind.
    }
  }
  return small ? mix(c, [70, 40, 190], 0.26) : c;  // Deeper, so the white stands out.
}

// Signed distance to the sun, cut by waves. Tiny sizes get a larger sun with a single wave.
function sun(x, y, small) {
  const cuts = small ? [[0.60, 0.3]] : [[0.525, 0.3], [0.655, 2.3]];
  const gap = Math.min(...cuts.map(([rest, phase]) =>
    Math.abs(y - rest - 0.045 * Math.sin(x * 9 + phase)) - (small ? 0.042 : 0.022)));
  return Math.max(Math.hypot(x - 0.5, y - 0.5) - (small ? 0.335 : 0.285), -gap);
}

function pixel(x, y, size) {
  if (tile(x, y) > 0) return null;
  const small = size <= 24;
  if (sun(x, y, small) < 0) return [255, 255, 255];
  const c = background(x, y, small);
  return small ? c : mix(c, [50, 30, 140], 0.36 * Math.exp(-Math.max(sun(x, y - 0.02, small), 0) * 30));
}

function chunk(tag, data) {
  const body = Buffer.concat([Buffer.from(tag), data]), out = Buffer.alloc(body.length + 8);
  out.writeUInt32BE(data.length);
  body.copy(out, 4);
  out.writeUInt32BE(zlib.crc32(body), body.length + 4);
  return out;
}

function png(size) {
  const fine = size > 100 ? 3 : 6, raw = Buffer.alloc((size * 4 + 1) * size);
  for (let j = 0; j < size; j++) {
    for (let i = 0; i < size; i++) {
      let hits = 0, sum = [0, 0, 0];
      for (let a = 0; a < fine * fine; a++) {
        const c = pixel((i + ((a % fine) + 0.5) / fine) / size, (j + (Math.floor(a / fine) + 0.5) / fine) / size, size);
        if (!c) continue;
        hits++;
        sum = sum.map((v, k) => v + c[k]);
      }
      const at = j * (size * 4 + 1) + 1 + i * 4;
      for (let k = 0; k < 3; k++) raw[at + k] = hits ? Math.min(255, Math.round(sum[k] / hits)) : 0;
      raw[at + 3] = Math.round((255 * hits) / (fine * fine));
    }
  }
  const header = Buffer.alloc(13);
  header.writeUInt32BE(size, 0);
  header.writeUInt32BE(size, 4);
  header.set([8, 6], 8);
  return Buffer.concat([Buffer.from('\x89PNG\r\n\x1a\n', 'latin1'), chunk('IHDR', header),
    chunk('IDAT', zlib.deflateSync(raw, { level: 9 })), chunk('IEND', Buffer.alloc(0))]);
}

const sizes = [16, 20, 24, 32, 40, 48, 64, 256], images = sizes.map(png);
const head = Buffer.alloc(6 + 16 * sizes.length);
head.writeUInt16LE(1, 2);
head.writeUInt16LE(sizes.length, 4);
let offset = head.length;
sizes.forEach((size, i) => {
  const at = 6 + 16 * i;
  head.set([size % 256, size % 256], at);
  head.writeUInt16LE(1, at + 4);
  head.writeUInt16LE(32, at + 6);
  head.writeUInt32LE(images[i].length, at + 8);
  head.writeUInt32LE(offset, at + 12);
  offset += images[i].length;
});
const root = path.join(path.dirname(fileURLToPath(import.meta.url)), '..');
fs.writeFileSync(path.join(root, 'res', 'app.ico'), Buffer.concat([head, ...images]));
if (process.argv[2]) fs.writeFileSync(process.argv[2], images.at(-1));
