// Convert the existing macOS ICNS PNG representations into a Windows ICO.
// No recoloring, resizing or platform-specific artwork. Both containers
// use the very same PNG payloads for each supported icon resolution.
import fs from 'node:fs';
import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import os from 'node:os';
import path from 'node:path';
import { fileURLToPath } from 'node:url';
const source = new URL('../assets/movebit.icns', import.meta.url);
const target = new URL('../assets/icon.ico', import.meta.url);
const input = fs.readFileSync(source);
assert.equal(input.toString('ascii', 0, 4), 'icns');
assert.equal(input.readUInt32BE(4), input.length);
const pngSignature = Buffer.from([137,80,78,71,13,10,26,10]);
const frames = new Map();
for (let offset=8; offset<input.length;) {
  assert.ok(offset+8<=input.length, 'truncated ICNS entry');
  const length=input.readUInt32BE(offset+4);
  assert.ok(length>=8 && offset+length<=input.length, 'invalid ICNS entry');
  const png=input.subarray(offset+8, offset+length);
  if(png.length>=33 && png.subarray(0,8).equals(pngSignature)) {
    const w=png.readUInt32BE(16), h=png.readUInt32BE(20);
    if(w===h && w<=256 && w>=16 && !frames.has(w)) frames.set(w,png);
  }
  offset+=length;
}
// Older ICNS representations may use packed RGB or JPEG2000 rather
// than PNG. Apple's decoder preserves the actual master artwork.
const required = [16,32,64,128,256];
if(required.some(size => !frames.has(size))) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'movebit-icon-'));
  try {
    const iconset = path.join(tmp, 'master.iconset');
    execFileSync('iconutil', ['-c','iconset',fileURLToPath(source),'-o',iconset]);
    for(const name of fs.readdirSync(iconset).sort()) {
      if(!name.endsWith('.png')) continue;
      const png = fs.readFileSync(path.join(iconset,name));
      assert.ok(png.subarray(0,8).equals(pngSignature));
      const w=png.readUInt32BE(16), h=png.readUInt32BE(20);
      if(w===h && required.includes(w) && !frames.has(w)) frames.set(w,png);
    }
  } finally { fs.rmSync(tmp,{recursive:true,force:true}); }
}
for(const size of required) assert.ok(frames.has(size), 'ICNS missing decoded frame '+size);
const entries=[...frames].sort(([a],[b])=>b-a);
const header=Buffer.alloc(6+entries.length*16);
header.writeUInt16LE(1,2);
header.writeUInt16LE(entries.length,4);
let offset=header.length;
for(const [i,[size,png]] of entries.entries()) {
  const p=6+i*16;
  header[p]=header[p+1]=size%256;
  header.writeUInt16LE(1,p+4);
  header.writeUInt16LE(32,p+6);
  header.writeUInt32LE(png.length,p+8);
  header.writeUInt32LE(offset,p+12);
  offset+=png.length;
}
const output=Buffer.concat([header,...entries.map(([,png])=>png)]);
if(process.argv.includes('--check')) {
  assert.ok(fs.readFileSync(target).equals(output),'Windows ICO differs from macOS master; regenerate with node scripts/gen-windows-icon.mjs');
} else {
  fs.writeFileSync(target, output);
}
console.log('Shared icon frames:', entries.map(([size])=>size).join(', '));
