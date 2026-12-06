// Converts a 16-dot grid TrueType font (DotGothic16) into FONT16.FNT, the
// Shift_JIS-indexed 16-pixel font the player loads from the microSD root.
// Same file layout as tools/gen_font16.js (see there).
//
//   node tools/gen_font16_ttf.js DotGothic16-Regular.ttf FONT16.FNT
//        [--base OTHER.FNT] [--preview TEXT]
//
// Each pixel is set when its centre lies inside the glyph outline, which is
// exact for fonts drawn on a 16-dot grid. Characters the TTF lacks are taken
// from --base (e.g. the Shinonome FONT16.FNT made by gen_font16.js).
// No npm packages needed.
//
// DotGothic16: Copyright 2020 The DotGothic16 Project Authors
// (https://github.com/fontworks-fonts/DotGothic16), SIL Open Font License 1.1.
const fs = require('fs');

const args = process.argv.slice(2);
const opt = n => { const i = args.indexOf(n); return i >= 0 ? args[i + 1] : null; };
const [ttfPath, outPath] = args;
if (!ttfPath || !outPath || ttfPath.startsWith('--')) {
    console.error('usage: node tools/gen_font16_ttf.js FONT.ttf FONT16.FNT [--base OTHER.FNT] [--preview TEXT]');
    process.exit(1);
}
const basePath = opt('--base'), previewText = opt('--preview');
const GRID_SHIFT = opt('--shift') !== null ? parseFloat(opt('--shift')) : 0.5;   // in dots

// ---------------- minimal TrueType reader ----------------
const f = fs.readFileSync(ttfPath);
const tables = {};
for (let i = 0, n = f.readUInt16BE(4); i < n; i++) {
    const o = 12 + i * 16;
    tables[f.toString('latin1', o, o + 4)] = f.readUInt32BE(o + 8);
}
for (const t of ['head', 'hhea', 'hmtx', 'maxp', 'cmap', 'loca', 'glyf'])
    if (tables[t] === undefined) throw new Error('missing table ' + t + ' (TrueType outlines needed)');
const unitsPerEm = f.readUInt16BE(tables.head + 18);
const longLoca = f.readInt16BE(tables.head + 50) === 1;
const numGlyphs = f.readUInt16BE(tables.maxp + 4);
const numHMetrics = f.readUInt16BE(tables.hhea + 34);
let ascent = f.readInt16BE(tables.hhea + 4), descent = f.readInt16BE(tables.hhea + 6);
if (tables['OS/2'] !== undefined) {
    const a = f.readInt16BE(tables['OS/2'] + 68), d = f.readInt16BE(tables['OS/2'] + 70);
    if (a - d === unitsPerEm) { ascent = a; descent = d; }    // em box of a CJK font
}
if (ascent - descent !== unitsPerEm) ascent = Math.round(unitsPerEm * 0.88);

function advance(g) {
    return f.readUInt16BE(tables.hmtx + 4 * Math.min(g, numHMetrics - 1));
}
function locaOf(g) {
    return longLoca ? f.readUInt32BE(tables.loca + 4 * g) : f.readUInt16BE(tables.loca + 2 * g) * 2;
}

// cmap: Unicode -> glyph id (formats 4 and 12)
const cmap = new Map();
{
    const c = tables.cmap;
    let best = -1, bestFmt = 0;
    for (let i = 0, n = f.readUInt16BE(c + 2); i < n; i++) {
        const pid = f.readUInt16BE(c + 4 + i * 8), eid = f.readUInt16BE(c + 6 + i * 8);
        const sub = c + f.readUInt32BE(c + 8 + i * 8), fmt = f.readUInt16BE(sub);
        if ((pid === 3 && (eid === 1 || eid === 10)) || pid === 0)
            if ((fmt === 12 && bestFmt !== 12) || (fmt === 4 && !bestFmt)) { best = sub; bestFmt = fmt; }
    }
    if (best < 0) throw new Error('no Unicode cmap');
    if (bestFmt === 12) {
        for (let i = 0, n = f.readUInt32BE(best + 12); i < n; i++) {
            const o = best + 16 + i * 12;
            const s = f.readUInt32BE(o), e = f.readUInt32BE(o + 4), g = f.readUInt32BE(o + 8);
            for (let u = s; u <= e && u < 0x30000; u++) cmap.set(u, g + u - s);
        }
    } else {
        const seg = f.readUInt16BE(best + 6) / 2;
        const ends = best + 14, starts = ends + seg * 2 + 2, deltas = starts + seg * 2, ranges = deltas + seg * 2;
        for (let i = 0; i < seg; i++) {
            const e = f.readUInt16BE(ends + i * 2), s = f.readUInt16BE(starts + i * 2);
            const d = f.readInt16BE(deltas + i * 2), ro = f.readUInt16BE(ranges + i * 2);
            for (let u = s; u <= e && u !== 0xFFFF; u++) {
                let g;
                if (!ro) g = (u + d) & 0xFFFF;
                else {
                    g = f.readUInt16BE(ranges + i * 2 + ro + (u - s) * 2);
                    if (g) g = (g + d) & 0xFFFF;
                }
                if (g) cmap.set(u, g);
            }
        }
    }
}

// outline of glyph g as closed polygons (quadratic curves flattened)
function outline(g, depth = 0) {
    if (g >= numGlyphs || depth > 8) return [];
    const start = locaOf(g), end = locaOf(g + 1);
    if (end <= start) return [];
    const o = tables.glyf + start;
    const nc = f.readInt16BE(o);
    if (nc < 0) {                                   // composite
        const polys = [];
        let p = o + 10, flags;
        do {
            flags = f.readUInt16BE(p);
            const sub = f.readUInt16BE(p + 2);
            p += 4;
            let dx, dy;
            if (flags & 1) { dx = f.readInt16BE(p); dy = f.readInt16BE(p + 2); p += 4; }
            else { dx = f.readInt8(p); dy = f.readInt8(p + 1); p += 2; }
            let a = 1, b = 0, c = 0, d = 1;
            if (flags & 8) { a = d = f.readInt16BE(p) / 16384; p += 2; }
            else if (flags & 0x40) { a = f.readInt16BE(p) / 16384; d = f.readInt16BE(p + 2) / 16384; p += 4; }
            else if (flags & 0x80) {
                a = f.readInt16BE(p) / 16384; b = f.readInt16BE(p + 2) / 16384;
                c = f.readInt16BE(p + 4) / 16384; d = f.readInt16BE(p + 6) / 16384; p += 8;
            }
            if (!(flags & 2)) dx = dy = 0;          // point matching: not used by pixel fonts
            for (const poly of outline(sub, depth + 1))
                polys.push(poly.map(([x, y]) => [a * x + c * y + dx, b * x + d * y + dy]));
        } while (flags & 0x20);
        return polys;
    }
    const endPts = [];
    for (let i = 0; i < nc; i++) endPts.push(f.readUInt16BE(o + 10 + i * 2));
    const np = nc ? endPts[nc - 1] + 1 : 0;
    let p = o + 10 + nc * 2;
    p += 2 + f.readUInt16BE(p);                     // instructions
    const fl = [];
    while (fl.length < np) {
        const v = f[p++];
        fl.push(v);
        if (v & 8) for (let r = f[p++]; r > 0; r--) fl.push(v);
    }
    const xs = [], ys = [];
    for (const [arr, short, same] of [[xs, 2, 16], [ys, 4, 32]]) {
        let v = 0;
        for (let i = 0; i < np; i++) {
            if (fl[i] & short) { const d = f[p++]; v += (fl[i] & same) ? d : -d; }
            else if (!(fl[i] & same)) { v += f.readInt16BE(p); p += 2; }
            arr.push(v);
        }
    }
    const polys = [];
    let s = 0;
    for (const e of endPts) {
        const pts = [];
        for (let i = s; i <= e; i++) pts.push({ x: xs[i], y: ys[i], on: fl[i] & 1 });
        s = e + 1;
        if (!pts.length) continue;
        // expand implied on-curve points, flatten curves
        const n = pts.length;
        let k0 = pts.findIndex(q => q.on);
        const poly = [];
        if (k0 < 0) {   // all off-curve: start at a midpoint
            pts.unshift({ x: (pts[0].x + pts[n - 1].x) / 2, y: (pts[0].y + pts[n - 1].y) / 2, on: 1 });
            k0 = 0;
        }
        const m = pts.length;
        let prev = pts[k0];
        poly.push([prev.x, prev.y]);
        for (let j = 1; j <= m; j++) {
            const q = pts[(k0 + j) % m];
            if (q.on) { poly.push([q.x, q.y]); prev = q; continue; }
            const nx = pts[(k0 + j + 1) % m];
            const end2 = nx.on ? nx : { x: (q.x + nx.x) / 2, y: (q.y + nx.y) / 2 };
            for (let t = 1; t <= 8; t++) {
                const u = t / 8, w = 1 - u;
                poly.push([w * w * prev.x + 2 * w * u * q.x + u * u * end2.x,
                           w * w * prev.y + 2 * w * u * q.y + u * u * end2.y]);
            }
            prev = end2;
            if (nx.on) j++;
        }
        polys.push(poly);
    }
    return polys;
}

function inside(polys, x, y) {                     // non-zero winding
    let w = 0;
    for (const poly of polys)
        for (let i = 0, n = poly.length; i < n; i++) {
            const [x0, y0] = poly[i], [x1, y1] = poly[(i + 1) % n];
            if (y0 <= y) { if (y1 > y && (x1 - x0) * (y - y0) - (x - x0) * (y1 - y0) > 0) w++; }
            else if (y1 <= y && (x1 - x0) * (y - y0) - (x - x0) * (y1 - y0) < 0) w--;
        }
    return w !== 0;
}

// glyph of Unicode u as w columns (16-bit, bit 0 = top), or null
function render(u, w) {
    const g = cmap.get(u);
    if (g === undefined) return null;
    const polys = outline(g);
    const px = unitsPerEm / 16;
    // DotGothic16 puts its dot grid half a dot right of / below the em box
    // (its outlines are slightly off the grid, so use the area covered)
    const x0 = (advance(g) - w * px) / 2 + GRID_SHIFT * px, y0 = ascent - GRID_SHIFT * px;
    const S = 4;
    const cols = new Array(w).fill(0);
    for (let x = 0; x < w; x++)
        for (let y = 0; y < 16; y++) {
            let n = 0;
            for (let j = 0; j < S; j++)
                for (let i = 0; i < S; i++)
                    if (inside(polys, x0 + (x + (i + 0.5) / S) * px, y0 - (y + (j + 0.5) / S) * px)) n++;
            if (n * 2 >= S * S) cols[x] |= 1 << y;
        }
    return cols;
}

// ---------------- build FONT16.FNT ----------------
const HDR = 16, FULL_OFS = HDR, HALF_OFS = HDR + 94 * 94 * 32;
const out = Buffer.alloc(HALF_OFS + 256 * 16);
out.write('KF16', 0, 'latin1');
out[4] = 1;
const base = basePath ? fs.readFileSync(basePath) : null;
if (base && (base.length !== out.length || base.toString('latin1', 0, 4) !== 'KF16'))
    throw new Error(basePath + ' is not a FONT16.FNT');

function putGlyph(o, cols, w) {
    for (let x = 0; x < w; x++) {
        out[o + x] = cols[x] & 0xFF;
        out[o + w + x] = (cols[x] >> 8) & 0xFF;
    }
}
// WHATWG Shift_JIS maps a few JIS codes to compatibility forms; try both.
const ALT = { 0xFF5E: 0x301C, 0x301C: 0xFF5E, 0x2225: 0x2016, 0xFF0D: 0x2212, 0xFF3C: 0x005C,
              0xFFE0: 0x00A2, 0xFFE1: 0x00A3, 0xFFE2: 0x00AC };
const dec = new TextDecoder('shift_jis');
let nFull = 0, nHalf = 0, nBase = 0, nMiss = 0;
for (let r = 0; r < 94; r++)
    for (let t = 0; t < 94; t++) {
        // ku/ten -> Shift_JIS (inverse of the firmware's arithmetic)
        let c1 = (r >> 1) + 0x81, c2;
        if (c1 > 0x9F) c1 += 0x40;
        if (r & 1) c2 = t + 0x9F; else { c2 = t + 0x40; if (c2 >= 0x7F) c2++; }
        const s = dec.decode(Uint8Array.from([c1, c2]));
        const o = FULL_OFS + (r * 94 + t) * 32;
        let cols = null;
        if (s.length === 1 && s !== '�') {
            const u = s.codePointAt(0);
            cols = render(u, 16) || (ALT[u] && render(ALT[u], 16));
        }
        if (cols) { putGlyph(o, cols, 16); nFull++; }
        else if (base) {
            base.copy(out, o, o, o + 32);
            if (base.subarray(o, o + 32).some(v => v)) nBase++;
        } else if (s.length === 1 && s !== '�') nMiss++;
    }
for (let c = 0x20; c < 0xE0; c++) {
    if (c > 0x7E && c < 0xA1) continue;
    const u = c === 0x5C ? 0xA5 : c >= 0xA1 ? 0xFF61 + c - 0xA1 : c;   // 0x5C = yen as on the X68000
    const o = HALF_OFS + c * 16;
    const cols = render(u, 8) || (u === 0xA5 && render(0x5C, 8));
    if (cols) { putGlyph(o, cols, 8); nHalf++; }
    else if (base) base.copy(out, o, o, o + 16);
}
fs.writeFileSync(outPath, out);
console.error(`${outPath}: ${out.length} bytes, ${nFull} full-width + ${nHalf} half-width glyphs from the TTF` +
              (base ? `, ${nBase} full-width from ${basePath}` : `, ${nMiss} JIS characters missing`));

// ---------------- optional preview ----------------
if (previewText) {
    const toSjis = new Map();
    for (let c1 = 0x81; c1 <= 0xEF; c1++) {
        if (c1 > 0x9F && c1 < 0xE0) continue;
        for (let c2 = 0x40; c2 <= 0xFC; c2++) {
            if (c2 === 0x7F) continue;
            const s = dec.decode(Uint8Array.from([c1, c2]));
            if (s.length === 1 && s !== '�' && !toSjis.has(s)) toSjis.set(s, [c1, c2]);
        }
    }
    for (let c = 0x20; c <= 0xDF; c++) toSjis.set(dec.decode(Uint8Array.from([c])), [c]);
    const cols = [];
    for (const ch of previewText) {
        const b = toSjis.get(ch);
        if (!b) continue;
        if (b.length === 2) {
            let [c1, c2] = b;
            if (c1 >= 0xE0) c1 -= 0x40;
            let r = (c1 - 0x81) * 2, t;
            if (c2 >= 0x9F) { r += 1; t = c2 - 0x9F; } else { t = c2 - 0x40; if (c2 >= 0x80) t--; }
            const o = FULL_OFS + (r * 94 + t) * 32;
            for (let x = 0; x < 16; x++) cols.push(out[o + x] | (out[o + 16 + x] << 8));
        } else {
            const o = HALF_OFS + b[0] * 16;
            for (let x = 0; x < 8; x++) cols.push(out[o + x] | (out[o + 8 + x] << 8));
        }
    }
    for (let y = 0; y < 16; y++)
        console.log(cols.map(c => (c >> y) & 1 ? '#' : '.').join(''));
}
