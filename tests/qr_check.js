// Decodes the QR codes in a screenshot of the console UI and checks their
// texts: one for each text given, in any order.
// Usage: node tests/qr_check.js shot.png <expected substring>...
// Needs the jsqr and pngjs packages (npm install --no-save jsqr pngjs).
const fs = require("fs");
const { PNG } = require("pngjs");
const jsQR = require("jsqr");
const [file, ...want] = process.argv.slice(2);
const png = PNG.sync.read(fs.readFileSync(file));

// jsQR reads one code at a time, so each white square (a code and its quiet
// zone) is cut out first: its top edge is a long white run under a row that
// isn't white there.
const white = (x, y) => {
  const i = (y * png.width + x) * 4;
  return y >= 0 && png.data[i] > 250 && png.data[i + 1] > 250 && png.data[i + 2] > 250;
};
const squares = [];
for (let y = 0; y < png.height; y++)
  for (let x = 0; x < png.width; x++) {
    let n = 0;
    while (x + n < png.width && white(x + n, y) && !white(x + n, y - 1)) n++;
    if (n >= 80 && y + n <= png.height) squares.push([x, y, n]);
    x += n;
  }

const found = [];
for (const [x, y, n] of squares) {
  const cut = new PNG({ width: n, height: n });
  PNG.bitblt(png, cut, x, y, n, n, 0, 0);
  const qr = jsQR(new Uint8ClampedArray(cut.data), n, n);
  if (qr) found.push(qr.data);
}
for (const text of found) console.log(file + ": " + text);
if (!found.length) { console.error(file + ": no QR code found"); process.exit(1); }
const missing = want.filter((w) => !found.some((text) => text.includes(w)));
if (missing.length) { console.error("expected " + missing.join(" and ")); process.exit(1); }
