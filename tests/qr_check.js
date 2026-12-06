// Decodes the QR code in a screenshot of the console UI and checks the text.
// Usage: node tests/qr_check.js shot.png <expected substring>
// Needs the jsqr and pngjs packages (npm install --no-save jsqr pngjs).
const fs = require("fs");
const { PNG } = require("pngjs");
const jsQR = require("jsqr");
const [file, want] = process.argv.slice(2);
const png = PNG.sync.read(fs.readFileSync(file));
const qr = jsQR(new Uint8ClampedArray(png.data), png.width, png.height);
if (!qr) { console.error(file + ": no QR code found"); process.exit(1); }
console.log(file + ": " + qr.data);
if (want && !qr.data.includes(want)) { console.error("expected " + want); process.exit(1); }
