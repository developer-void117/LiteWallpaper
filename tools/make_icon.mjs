// Draws res/app.ico: a ribbon of light that forms an L and rolls into a wave.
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

function curve([a, b, c, d], steps = 28) {
  return Array.from({ length: steps }, (_, i) => {
    const t = (i + 1) / steps, u = 1 - t;
    return [0, 1].map((k) => u ** 3 * a[k] + 3 * u * u * t * b[k] + 3 * u * t * t * c[k] + t ** 3 * d[k]);
  });
}

const stem = Array.from({ length: 24 }, (_, i) => [0.315, 0.225 + (0.325 * i) / 23]);
const line = [...stem, ...curve([[0.315, 0.55], [0.315, 0.735], [0.45, 0.81], [0.57, 0.725]]),
  ...curve([[0.57, 0.725], [0.645, 0.672], [0.70, 0.625], [0.795, 0.63]])];
const along = [0];
for (let i = 1; i < line.length; i++) {
  along.push(along[i - 1] + Math.hypot(line[i][0] - line[i - 1][0], line[i][1] - line[i - 1][1]));
}

// Nearest point of the ribbon's centre: distance, position along it (0 to 1) and offset.
function nearest(x, y) {
  let best = [9];
  for (let i = 1; i < line.length; i++) {
    const [ax, ay] = line[i - 1], ux = line[i][0] - ax, uy = line[i][1] - ay, size = ux * ux + uy * uy;
    const t = clamp(((x - ax) * ux + (y - ay) * uy) / size), dx = x - ax - ux * t, dy = y - ay - uy * t;
    const d = Math.hypot(dx, dy);
    if (d < best[0]) best = [d, (along[i - 1] + t * Math.sqrt(size)) / along.at(-1), dx, dy];
  }
  return best;
}

const COLORS = [[0, [84, 236, 255]], [0.38, [88, 126, 255]], [0.62, [186, 84, 255]], [0.82, [255, 88, 160]],
  [1, [255, 184, 88]]];
function color(t) {
  const i = Math.max(1, COLORS.findIndex(([at]) => t <= at));
  const [from, a] = COLORS[i - 1], [to, b] = COLORS[i];
  return mix(a, b, (t - from) / (to - from));
}
const lineColors = line.map((_, i) => color(along[i] / along.at(-1)));

// The light the ribbon throws on the tile, blended from all of it so there are no seams.
function glow(x, y) {
  let total = 0;
  const sum = [0, 0, 0];
  line.forEach(([px, py], i) => {
    const weight = Math.exp(-Math.hypot(x - px, y - py) * 26);
    total += weight;
    for (let k = 0; k < 3; k++) sum[k] += lineColors[i][k] * weight;
  });
  return sum.map((v) => v / total);
}

function pixel(x, y, size) {
  const edge = tile(x, y);
  if (edge > 0) return null;
  const small = size <= 24;  // Thicker and plainer, so it is still a letter at 16 pixels.
  const half = small ? 0.122 : size <= 48 ? 0.108 : 0.098;
  let c = mix([34, 29, 74], [9, 8, 24], Math.hypot(x - 0.35, y - 0.25) * 1.25);
  const [d, t, dx, dy] = nearest(x, y);
  if (d >= half) {
    if (!small) c = mix(c, glow(x, y), 0.58 * Math.exp(-(d - half) * 13));
  } else {
    c = color(t);
    if (!small) {  // Lit from the upper left, like a glass tube.
      const facing = (-dx * 0.55 - dy * 0.84) / half;
      c = mix(c, [255, 255, 255], 0.34 * clamp(facing) ** 1.4);
      c = mix(c, [26, 8, 70], 0.42 * clamp(-facing) ** 1.6);
      c = mix(c, [255, 255, 255], 0.55 * Math.exp(-(((facing - 0.66) / 0.12) ** 2)));
    }
  }
  return small ? c : mix(c, [176, 176, 236], 0.4 * clamp(1 + edge / 0.012));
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
