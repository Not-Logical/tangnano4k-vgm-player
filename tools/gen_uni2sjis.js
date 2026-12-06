// Builds UNI2SJIS.TBL: Unicode (BMP) -> Shift_JIS, 65536 entries of 2 bytes
// (big endian; 0x00xx = single byte, 0 = no mapping). The player loads it from
// the microSD root to show Japanese GD3 titles with FONT16.FNT.
//
//   node tools/gen_uni2sjis.js sd/UNI2SJIS.TBL
//
// The table is derived from Node's own Shift_JIS decoder (WHATWG encoding).
'use strict';
const fs = require('fs');
const out = process.argv[2] || 'UNI2SJIS.TBL';
const dec = new TextDecoder('shift_jis', { fatal: false });
const tbl = new Uint16Array(65536);

function add(code, bytes) {
  const s = dec.decode(Uint8Array.from(bytes));
  if (s.length !== 1) return;
  const u = s.charCodeAt(0);
  if (u === 0xFFFD || tbl[u]) return;   // keep the first (JIS X 0208) code
  tbl[u] = code;
}

for (let b = 0x20; b < 0x7F; b++) add(b, [b]);
for (let b = 0xA1; b <= 0xDF; b++) add(b, [b]);              // half-width katakana
for (let l = 0x81; l <= 0xFC; l++) {
  if (l > 0x9F && l < 0xE0) continue;
  if (l >= 0xF0) continue;                                    // user-defined area
  for (let t = 0x40; t <= 0xFC; t++) {
    if (t === 0x7F) continue;
    add((l << 8) | t, [l, t]);
  }
}
// common look-alikes found in tags
const alias = { 0xFF5E: 0x301C, 0x2225: 0x2016, 0xFFE0: 0x00A2, 0xFFE1: 0x00A3,
                0xFFE2: 0x00AC, 0x2015: 0x2014, 0x00A0: 0x0020, 0x2212: 0xFF0D };
for (const [a, b] of Object.entries(alias)) {      // either direction
  const u = +a, v = b;
  if (!tbl[u] && tbl[v]) tbl[u] = tbl[v];
  if (!tbl[v] && tbl[u]) tbl[v] = tbl[u];
}
const buf = Buffer.alloc(131072);
for (let u = 0; u < 65536; u++) buf.writeUInt16BE(tbl[u], 2 * u);
fs.writeFileSync(out, buf);
let n = 0;
for (let u = 0; u < 65536; u++) if (tbl[u]) n++;
console.log(`${out}: ${n} code points mapped`);
