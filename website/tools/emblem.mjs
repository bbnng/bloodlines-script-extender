// Turns the BLSE logo (tools/src/blse-logo.png, red on black) into the data the site draws it from:
//   assets/emblem.js  the hero's emblem field, a small PNG inlined as a data URI so WebGL can read it from file://
//                     R: tone (the logo's own shading, worn texture smoothed out), G: signed distance to the outline
//   assets/mark.png   the sidebar mark, smooth, 3x
//   assets/favicon.png
// Run by tools/build.mjs; on its own: node tools/emblem.mjs [--preview dir]
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
import { readPng, writePng } from './png.mjs';

const SITE = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..');
const SRC = path.join(SITE, 'tools', 'src', 'blse-logo.png');

// ---------------------------------------------------------------- exact Euclidean distance transform
// Felzenszwalb & Huttenlocher; f holds 0 at seeds and Infinity elsewhere, returns squared distances
function edt1(f, n, d, v, z) {
  let k = 0; v[0] = 0; z[0] = -Infinity; z[1] = Infinity;
  for (let q = 1; q < n; q++) {
    if (f[q] === Infinity) continue;
    if (f[v[k]] === Infinity) { v[k] = q; continue; }
    let s;
    while ((s = ((f[q] + q * q) - (f[v[k]] + v[k] * v[k])) / (2 * q - 2 * v[k])) <= z[k]) { k--; if (k < 0) break; }
    if (k < 0) { k = 0; v[0] = q; z[0] = -Infinity; z[1] = Infinity; continue; }
    k++; v[k] = q; z[k] = s; z[k + 1] = Infinity;
  }
  if (f[v[0]] === Infinity) { for (let q = 0; q < n; q++) d[q] = Infinity; return; }
  k = 0;
  for (let q = 0; q < n; q++) { while (z[k + 1] < q) k++; d[q] = (q - v[k]) * (q - v[k]) + f[v[k]]; }
}
function edt(seed, w, h) {
  const n = Math.max(w, h), f = new Float64Array(n), d = new Float64Array(n), v = new Int32Array(n), z = new Float64Array(n + 1);
  const g = new Float64Array(w * h);
  for (let x = 0; x < w; x++) {
    for (let y = 0; y < h; y++) f[y] = seed[y * w + x] ? 0 : Infinity;
    edt1(f, h, d, v, z);
    for (let y = 0; y < h; y++) g[y * w + x] = d[y];
  }
  for (let y = 0; y < h; y++) {
    for (let x = 0; x < w; x++) f[x] = g[y * w + x];
    edt1(f, w, d, v, z);
    for (let x = 0; x < w; x++) g[y * w + x] = Math.sqrt(d[x]);
  }
  return g;
}

// drops connected regions of `val` smaller than `min` pixels (4-connected)
function dropSmall(m, w, h, val, min) {
  const seen = new Uint8Array(w * h), stack = new Int32Array(w * h);
  for (let i = 0; i < w * h; i++) {
    if (seen[i] || m[i] !== val) continue;
    let sp = 0, n = 0; const list = [];
    stack[sp++] = i; seen[i] = 1;
    while (sp) {
      const p = stack[--sp]; list.push(p); n++;
      const x = p % w, y = (p / w) | 0;
      for (const q of [x > 0 ? p - 1 : -1, x < w - 1 ? p + 1 : -1, y > 0 ? p - w : -1, y < h - 1 ? p + w : -1]) {
        if (q >= 0 && !seen[q] && m[q] === val) { seen[q] = 1; stack[sp++] = q; }
      }
    }
    if (n < min) for (const p of list) m[p] = 1 - val;
  }
}

function blur(a, w, h, r) { // separable box blur, three passes ~ gaussian
  let src = Float64Array.from(a), tmp = new Float64Array(w * h);
  for (let pass = 0; pass < 3; pass++) {
    for (let y = 0; y < h; y++) {
      let s = 0; const o = y * w;
      for (let x = -r; x <= r; x++) s += src[o + Math.min(w - 1, Math.max(0, x))];
      for (let x = 0; x < w; x++) { tmp[o + x] = s / (2 * r + 1); s += src[o + Math.min(w - 1, x + r + 1)] - src[o + Math.max(0, x - r)]; }
    }
    for (let x = 0; x < w; x++) {
      let s = 0;
      for (let y = -r; y <= r; y++) s += tmp[Math.min(h - 1, Math.max(0, y)) * w + x];
      for (let y = 0; y < h; y++) { src[y * w + x] = s / (2 * r + 1); s += tmp[Math.min(h - 1, y + r + 1) * w + x] - tmp[Math.max(0, y - r) * w + x]; }
    }
  }
  return src;
}

// area-average resample of a float field (box filter over each output pixel's footprint)
function resample(a, w, h, sx, sy, sw, sh, ow, oh) {
  const out = new Float64Array(ow * oh), fx = sw / ow, fy = sh / oh;
  for (let j = 0; j < oh; j++) for (let i = 0; i < ow; i++) {
    const x0 = sx + i * fx, y0 = sy + j * fy;
    let s = 0, n = 0;
    for (let y = Math.floor(y0); y < Math.ceil(y0 + fy); y++) for (let x = Math.floor(x0); x < Math.ceil(x0 + fx); x++) {
      const wy = Math.min(y + 1, y0 + fy) - Math.max(y, y0), wx = Math.min(x + 1, x0 + fx) - Math.max(x, x0);
      if (wx <= 0 || wy <= 0) continue;
      const xx = Math.min(w - 1, Math.max(0, x)), yy = Math.min(h - 1, Math.max(0, y));
      s += a[yy * w + xx] * wx * wy; n += wx * wy;
    }
    out[j * ow + i] = s / n;
  }
  return out;
}

export function buildEmblem({ preview } = {}) {
  const img = readPng(fs.readFileSync(SRC));
  const W = img.w, H = img.h;
  const red = new Float64Array(W * H);
  for (let i = 0; i < W * H; i++) red[i] = img.data[i * 4] / 255;

  // 1. silhouette: anything lit, then a closing that seals the worn cracks (1-4 px) but keeps the
  //    deliberate black outlines between the ankh and the gears (8 px and up)
  const lit = new Uint8Array(W * H);
  for (let i = 0; i < W * H; i++) lit[i] = red[i] > 12 / 255 ? 1 : 0;
  const CLOSE = 3.2;
  const dOut = edt(lit, W, H);
  const dil = new Uint8Array(W * H); for (let i = 0; i < W * H; i++) dil[i] = dOut[i] <= CLOSE ? 1 : 0;
  const notDil = new Uint8Array(W * H); for (let i = 0; i < W * H; i++) notDil[i] = 1 - dil[i];
  const dBack = edt(notDil, W, H);
  const m = new Uint8Array(W * H); for (let i = 0; i < W * H; i++) m[i] = dBack[i] > CLOSE ? 1 : 0;
  dropSmall(m, W, H, 0, 260); // leftover pits inside the shapes
  dropSmall(m, W, H, 1, 260); // specks of noise outside

  // 2. signed distance, in source pixels, positive outside
  const toIn = edt(m, W, H);
  const inv = new Uint8Array(W * H); for (let i = 0; i < W * H; i++) inv[i] = 1 - m[i];
  const toOut = edt(inv, W, H);
  const sdf = new Float64Array(W * H); for (let i = 0; i < W * H; i++) sdf[i] = m[i] ? -toOut[i] + .5 : toIn[i] - .5;

  // 3. tone: the logo's own light (bright ankh, dim gears), cracks filled from their neighbours, then
  //    spread outward so a linear-filtered texture has no dark fringe at the edge
  const good = new Float64Array(W * H), val = new Float64Array(W * H);
  for (let i = 0; i < W * H; i++) if (m[i] && red[i] > 12 / 255) { good[i] = 1; val[i] = red[i]; }
  const bv = blur(val, W, H, 9), bg = blur(good, W, H, 9);
  const wide = blur(val, W, H, 24), wideN = blur(good, W, H, 24);
  const tone = new Float64Array(W * H);
  for (let i = 0; i < W * H; i++) tone[i] = bg[i] > .05 ? bv[i] / bg[i] : wideN[i] > .002 ? wide[i] / wideN[i] : 0;

  // bounds of the emblem
  let x0 = W, y0 = H, x1 = 0, y1 = 0;
  for (let y = 0; y < H; y++) for (let x = 0; x < W; x++) if (m[y * W + x]) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
  const ew = x1 - x0 + 1, eh = y1 - y0 + 1;

  // 4. the field texture: the emblem plus a margin of 14% of its height on every side
  const MARGIN = .14, SPAN = .15; // G encodes distance / eh in [-SPAN, SPAN]
  const pad = Math.round(eh * MARGIN);
  const fx = x0 - pad, fy = y0 - pad, fw = ew + 2 * pad, fh = eh + 2 * pad;
  const TH = 416, TW = Math.round(TH * fw / fh);
  const tTone = resample(tone, W, H, fx, fy, fw, fh, TW, TH);
  const tSdf = resample(sdf, W, H, fx, fy, fw, fh, TW, TH);
  const tex = new Uint8Array(TW * TH * 3);
  for (let i = 0; i < TW * TH; i++) {
    tex[i * 3] = Math.round(Math.min(1, Math.max(0, tTone[i])) * 255);
    tex[i * 3 + 1] = Math.round(Math.min(1, Math.max(0, .5 + tSdf[i] / eh / (2 * SPAN))) * 255);
  }
  const field = writePng(TW, TH, tex, 3);
  const js = `// generated by tools/emblem.mjs from tools/src/blse-logo.png: do not edit
// the BLSE emblem as a field for assets/dither.js. R: tone, G: signed distance to the outline (0.5 = edge,
// 0 and 1 = ${SPAN} of the emblem's height inside and outside). The emblem fills ${(1 / (1 + 2 * MARGIN)).toFixed(4)} of the height.
window.BLSE_EMBLEM = { w: ${TW}, h: ${TH}, fill: ${(eh / fh).toFixed(4)}, ratio: ${(ew / eh).toFixed(4)}, aspect: ${(fw / fh).toFixed(4)}, span: ${SPAN}, src: 'data:image/png;base64,${field.toString('base64')}' };
`;
  fs.writeFileSync(path.join(SITE, 'assets', 'emblem.js'), js);

  // 5. the sidebar mark and the favicon: smooth renders of the silhouette in the site's crimsons
  function mark(outH, file, square) {
    const s = eh / outH, ow = Math.round(ew / s);
    const cw = square ? Math.max(ow, outH) : ow, ox = Math.floor((cw - ow) / 2);
    const cov = resample(Float64Array.from(m), W, H, x0, y0, ew, eh, ow, outH);
    const tn = resample(tone, W, H, x0, y0, ew, eh, ow, outH);
    const px = new Uint8Array(cw * outH * 4);
    const LO = [122, 12, 26], HI = [216, 30, 52];
    for (let j = 0; j < outH; j++) for (let i = 0; i < ow; i++) {
      const a = cov[j * ow + i]; if (a <= 0) continue;
      const t = Math.min(1, Math.max(0, (tn[j * ow + i] - .08) / .75));
      const o = (j * cw + i + ox) * 4;
      for (let c = 0; c < 3; c++) px[o + c] = Math.round(LO[c] + (HI[c] - LO[c]) * t);
      px[o + 3] = Math.round(Math.min(1, a) * 255);
    }
    fs.writeFileSync(path.join(SITE, 'assets', file), writePng(cw, outH, px, 4));
    return { w: cw, h: outH };
  }
  const mk = mark(96, 'mark.png');
  mark(64, 'favicon.png', true);

  if (preview) {
    fs.mkdirSync(preview, { recursive: true });
    const pv = new Uint8Array(TW * TH * 3);
    for (let i = 0; i < TW * TH; i++) { const inside = tex[i * 3 + 1] < 128; pv[i * 3] = inside ? tex[i * 3] : 0; pv[i * 3 + 1] = inside ? 0 : Math.max(0, 60 - (tex[i * 3 + 1] - 128)); pv[i * 3 + 2] = 0; }
    fs.writeFileSync(path.join(preview, 'field.png'), writePng(TW, TH, pv, 3));
  }
  return { markW: mk.w / 3, markH: mk.h / 3, bytes: field.length };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const i = process.argv.indexOf('--preview');
  console.log(buildEmblem({ preview: i > 0 ? process.argv[i + 1] : null }));
}
