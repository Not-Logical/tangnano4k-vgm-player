// Unpacks *.vgz (gzip-compressed VGM) to *.vgm, so the player can read them.
//
//   node tools/unvgz.js <folder> [--delete]
//
// Walks the folder recursively. Existing .vgm files are not overwritten;
// --delete removes each .vgz after it was unpacked successfully.
'use strict';
const fs = require('fs');
const path = require('path');
const zlib = require('zlib');

const root = process.argv[2];
const del = process.argv.includes('--delete');
if (!root) {
  console.error('usage: node tools/unvgz.js <folder> [--delete]');
  process.exit(1);
}
let done = 0, skipped = 0, failed = 0;
(function walk(dir) {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const p = path.join(dir, e.name);
    if (e.isDirectory()) { walk(p); continue; }
    if (!/\.vgz$/i.test(e.name)) continue;
    const dst = p.replace(/\.vgz$/i, e.name.endsWith('VGZ') ? '.VGM' : '.vgm');
    if (fs.existsSync(dst)) { skipped++; continue; }
    try {
      const raw = fs.readFileSync(p);
      const data = (raw[0] === 0x1F && raw[1] === 0x8B) ? zlib.gunzipSync(raw) : raw;
      if (data.toString('latin1', 0, 4) !== 'Vgm ') throw new Error('not a VGM file');
      fs.writeFileSync(dst, data);
      if (del) fs.unlinkSync(p);
      done++;
      console.log(`${p} -> ${path.basename(dst)} (${data.length} bytes)`);
    } catch (err) {
      failed++;
      console.error(`${p}: ${err.message}`);
    }
  }
})(root);
console.log(`unpacked ${done}, skipped ${skipped} (already there), failed ${failed}`);
