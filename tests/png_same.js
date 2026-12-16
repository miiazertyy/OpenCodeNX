// Compares two screenshots of the console UI: the same size, and no channel
// of any pixel more than 8 apart (SDL2's blending rounds a little
// differently from the CPU drawing's).
// Usage: node tests/png_same.js a.png b.png
// Needs the pngjs package (npm install --no-save pngjs).
const fs = require("fs");
const { PNG } = require("pngjs");
const [fa, fb] = process.argv.slice(2);
const a = PNG.sync.read(fs.readFileSync(fa)), b = PNG.sync.read(fs.readFileSync(fb));
if (a.width !== b.width || a.height !== b.height) {
  console.error(`${fa} is ${a.width}x${a.height}, ${fb} is ${b.width}x${b.height}`);
  process.exit(1);
}
let worst = 0, off = 0;
for (let i = 0; i < a.data.length; i += 4) {
  let d = 0;
  for (let c = 0; c < 3; c++) d = Math.max(d, Math.abs(a.data[i + c] - b.data[i + c]));
  worst = Math.max(worst, d);
  if (d > 8) off++;
}
console.log(`${fa} / ${fb}: ${off} pixels apart, largest difference ${worst}`);
if (off) process.exit(1);
