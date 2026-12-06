// Converts the Shinonome 16-dot fonts (BDF, JIS encoded) into FONT16.FNT,
// the Shift_JIS-indexed 16-pixel font the player loads from the microSD root.
//
//   node tools/gen_font16.js shnmk16.bdf shnm8x16r.bdf FONT16.FNT [--preview TEXT]
//   (sd/FONT16.FNT is made from the bold shnmk16b.bdf + shnm8x16rb.bdf)
//
// Shinonome fonts: The Electronic Font Open Laboratory, public domain
// (Debian package xfonts-shinonome).
//
// FONT16.FNT layout (286864 bytes), glyphs as OLED columns (LSB = top) split
// into the upper and the lower 8-pixel page:
//   0       "KF16", u8 version = 1, 11 bytes reserved
//   16      full width: 94 x 94 cells (JIS X 0208 ku/ten, index (ku-1)*94+(ten-1)),
//           32 bytes each = 16 upper-page columns, then 16 lower-page columns
//   282768  half width: 256 codes (JIS X 0201 = Shift_JIS single bytes),
//           16 bytes each = 8 upper-page columns, then 8 lower-page columns
const fs = require('fs');

const args = process.argv.slice(2);
const [kanjiPath, halfPath, outPath] = args;
if (!kanjiPath || !halfPath || !outPath) {
    console.error('usage: node tools/gen_font16.js shnmk16.bdf shnm8x16r.bdf FONT16.FNT [--preview TEXT]');
    process.exit(1);
}
const pi = args.indexOf('--preview');
const previewText = pi >= 0 ? args[pi + 1] : null;

// glyphs of a BDF as { encoding -> columns[w] (16-bit, bit 0 = top) }
function readBdf(path) {
    const lines = fs.readFileSync(path, 'latin1').split(/\r?\n/);
    let ascent = 14;
    const glyphs = new Map();
    for (let i = 0; i < lines.length; i++) {
        const l = lines[i];
        if (l.startsWith('FONT_ASCENT ')) ascent = parseInt(l.split(' ')[1], 10);
        if (!l.startsWith('STARTCHAR')) continue;
        let enc = -1, dw = 16, bbx = [0, 0, 0, 0], rows = [];
        for (i++; i < lines.length && lines[i] !== 'ENDCHAR'; i++) {
            const t = lines[i].trim().split(/\s+/);
            if (t[0] === 'ENCODING') enc = parseInt(t[1], 10);
            else if (t[0] === 'DWIDTH') dw = parseInt(t[1], 10);
            else if (t[0] === 'BBX') bbx = t.slice(1, 5).map(v => parseInt(v, 10));
            else if (t[0] === 'BITMAP') {
                for (i++; lines[i] !== 'ENDCHAR'; i++) rows.push(lines[i].trim());
                i--;
            }
        }
        if (enc < 0) continue;
        const [w, h, xo, yo] = bbx;
        const top = ascent - (yo + h);
        const cols = new Array(dw).fill(0);
        rows.forEach((hex, y) => {
            const cy = top + y;
            if (cy < 0 || cy > 15) return;
            const v = parseInt(hex, 16), bits = hex.length * 4;
            for (let x = 0; x < w; x++) {
                const cx = xo + x;
                if (((v >> (bits - 1 - x)) & 1) && cx >= 0 && cx < dw) cols[cx] |= 1 << cy;
            }
        });
        glyphs.set(enc, cols);
    }
    return glyphs;
}

const kanji = readBdf(kanjiPath);
const half = readBdf(halfPath);
const HDR = 16, FULL_OFS = HDR, HALF_OFS = HDR + 94 * 94 * 32;
const out = Buffer.alloc(HALF_OFS + 256 * 16);
out.write('KF16', 0, 'latin1');
out[4] = 1;

function putGlyph(o, cols, w) {
    for (let x = 0; x < w; x++) {
        const c = cols[x] || 0;
        out[o + x] = c & 0xFF;              // upper page
        out[o + w + x] = (c >> 8) & 0xFF;   // lower page
    }
}
let nFull = 0, nHalf = 0;
for (let ku = 1; ku <= 94; ku++)
    for (let ten = 1; ten <= 94; ten++) {
        const g = kanji.get(((ku + 0x20) << 8) | (ten + 0x20));
        if (!g) continue;
        putGlyph(FULL_OFS + ((ku - 1) * 94 + (ten - 1)) * 32, g, 16);
        nFull++;
    }
for (let c = 0; c < 256; c++) {
    const g = half.get(c);
    if (!g) continue;
    putGlyph(HALF_OFS + c * 16, g, 8);
    nHalf++;
}
fs.writeFileSync(outPath, out);
console.error(`${outPath}: ${out.length} bytes, ${nFull} full-width + ${nHalf} half-width glyphs`);

// ---- optional preview: text -> Shift_JIS -> the firmware's lookup ----
if (previewText) {
    const dec = new TextDecoder('shift_jis');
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
