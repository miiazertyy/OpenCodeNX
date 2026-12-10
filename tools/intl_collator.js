// Writes romfs/js/node/internal_intl_collator_data.js: the root collation
// order nxsh's Intl.Collator and localeCompare use (English has no
// tailoring of its own), from CLDR's allkeys_CLDR.txt:
//   node tools/intl_collator.js allkeys_CLDR.txt > romfs/js/node/internal_intl_collator_data.js
// allkeys_CLDR.txt is the one of the CLDR that Node 22's ICU has (CLDR 48,
// UCA 17.0.0): https://raw.githubusercontent.com/unicode-org/cldr/release-48/common/uca/allkeys_CLDR.txt
// (Unicode License v3). Read here as data only.
'use strict';
const fs = require('fs');

const text = fs.readFileSync(process.argv[2], 'utf8');
const version = /^@version (\S+)/m.exec(text)[1];
if (version !== process.versions.unicode && version.replace(/\.0$/, '') !== process.versions.unicode) {
  throw new Error(`allkeys_CLDR.txt is UCA ${version}, this Node's Unicode is ${process.versions.unicode}`);
}

// ── The table: a sequence of code points -> its collation elements ──
// A collation element: [primary, secondary, tertiary, variable]
const tab = new Map();
for (const line of text.split('\n')) {
  const m = /^([0-9A-F ]+);\s*((?:\[[*.][0-9A-F.]+\])+)/.exec(line);
  if (!m) continue;
  const key = String.fromCodePoint(...m[1].trim().split(/\s+/).map((h) => parseInt(h, 16)));
  const ces = [...m[2].matchAll(/\[([*.])([0-9A-F]+)\.([0-9A-F]+)\.([0-9A-F]+)\]/g)]
    .map((x) => [parseInt(x[2], 16), parseInt(x[3], 16), parseInt(x[4], 16), x[1] === '*' ? 1 : 0]);
  tab.set(key, ces);
}

// Implicit weights (UCA 17.0.0, as allkeys.txt's @implicitweights and
// UTS #10's table of bases give them): the scripts with a base of their
// own; Han by Unified_Ideograph; anything else unassigned.
const SCRIPTS = [[0x17000, 0x187ff, 0xfb00], [0x18800, 0x18aff, 0xfb01], [0x18d00, 0x18d7f, 0xfb00],
  [0x18d80, 0x18dff, 0xfb01], [0x1b170, 0x1b2ff, 0xfb02], [0x18b00, 0x18cff, 0xfb03]];
const ideo = [];
{
  let start = -1;
  for (let cp = 0; cp <= 0x110000; cp++) {
    const ok = cp < 0x110000 && /\p{Unified_Ideograph}/u.test(String.fromCodePoint(cp));
    if (ok && start < 0) start = cp;
    if (!ok && start >= 0) { ideo.push([start, cp - 1]); start = -1; }
  }
}
function implicit(cp) {
  for (const [a, b, base] of SCRIPTS) if (cp >= a && cp <= b) return [[base, 0x20, 2, 0], [(cp - a) | 0x8000, 0, 0, 0]];
  let base = 0xfbc0;
  if (ideo.some(([a, b]) => cp >= a && cp <= b)) base = (cp >= 0x4e00 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfaff) ? 0xfb40 : 0xfb80;
  return [[base + (cp >> 15), 0x20, 2, 0], [(cp & 0x7fff) | 0x8000, 0, 0, 0]];
}
// the elements of NFD text, contiguous contractions only
function elements(s) {
  const cps = [...s], out = [];
  for (let i = 0; i < cps.length;) {
    let n = Math.min(3, cps.length - i);
    for (; n > 1; n--) if (tab.has(cps.slice(i, i + n).join(''))) break;
    const k = cps.slice(i, i + n).join('');
    out.push(...(tab.get(k) || implicit(k.codePointAt(0))));
    i += n;
  }
  return out;
}

// Characters that decompose (NFD) to text with the same elements are left
// out: the runtime normalizes first.
const singles = [], contractions = [];
for (const [k, v] of tab) {
  if ([...k].length > 1) { contractions.push([k, v]); continue; }
  const d = k.normalize('NFD');
  if (d !== k && JSON.stringify(elements(d)) === JSON.stringify(v)) continue;
  singles.push([k.codePointAt(0), v]);
}
singles.sort((a, b) => a[0] - b[0]);
contractions.sort((a, b) => (a[0] < b[0] ? -1 : 1));

// ── Encoding ──
// Numbers: base 32, the last digit from T, the others from C.
const T = '0123456789abcdefghijklmnopqrstuv', C = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ!#$%&*';
const vint = (n) => { if (n < 0 || !Number.isSafeInteger(n)) throw new Error('vint ' + n); let s = T[n % 32]; n = Math.floor(n / 32); while (n > 0) { s = C[n % 32] + s; n = Math.floor(n / 32); } return s; };
const zz = (n) => (n < 0 ? -2 * n - 1 : 2 * n);
// the secondary, tertiary and variable flag of an element, as an index
const stv = [], stvIdx = new Map();
const STV = (c) => { const k = c[1] + ',' + c[2] + ',' + c[3]; if (!stvIdx.has(k)) { stvIdx.set(k, stv.length); stv.push([c[1], c[2], c[3]]); } return stvIdx.get(k); };
for (const [, v] of singles) for (const c of v) STV(c);
for (const [, v] of contractions) for (const c of v) STV(c);
// an element: (stv index * 2 + has primary), then the primary less the last one
let prevP = 0;
const ce = (c) => {
  let s = vint(stvIdx.get(c[1] + ',' + c[2] + ',' + c[3]) * 2 + (c[0] ? 1 : 0));
  if (c[0]) { s += vint(zz(c[0] - prevP)); prevP = c[0]; }
  return s;
};
// singles: runs of code points; a run's first code point less the one after
// the run before, its length less one, its elements; the others in the run
// have one element each, the primary one more than the one before.
let out = '', next = 0;
for (let i = 0; i < singles.length;) {
  const [cp, v] = singles[i];
  let n = 1;
  if (v.length === 1 && v[0][0]) {
    while (i + n < singles.length) {
      const [cq, w] = singles[i + n];
      if (cq !== cp + n || w.length !== 1 || w[0][0] !== v[0][0] + n || w[0][1] !== v[0][1] || w[0][2] !== v[0][2] || w[0][3] !== v[0][3]) break;
      n++;
    }
  }
  out += vint(cp - next) + vint(n - 1) + vint(v.length) + v.map(ce).join('');
  if (n > 1) prevP = v[0][0] + n - 1;
  next = cp + n;
  i += n;
}
const cont = contractions.map(([k, v]) => { prevP = 0; return [k, v.map(ce).join('')]; });

// Decimal digits (Nd) for numeric collation: runs of code points whose
// values go up by one, [first, count, its value]; a digit's value is that
// of the ASCII digit with its primary weight.
const zero = tab.get('0')[0][0];
const digits = [];
for (let cp = 0; cp < 0x110000; cp++) {
  const ch = String.fromCodePoint(cp);
  if (!/\p{Nd}/u.test(ch)) continue;
  const p = elements(ch.normalize('NFD'))[0][0], v = p - zero;
  if (v < 0 || v > 9) throw new Error('digit ' + cp.toString(16));
  const last = digits[digits.length - 1];
  if (last && last[0] + last[1] === cp && last[2] + last[1] === v) last[1]++;
  else digits.push([cp, 1, v]);
}

// ICU's "unsafe backward" UTF-16 units, where its compare backs up from the
// end of the two strings' identical start: those of characters starting
// with a combining mark (lccc not 0), the later characters of contractions,
// and the lead surrogates of such supplementary ones (trail surrogates are
// all unsafe). As BMP ranges.
const unsafe = new Set();
for (let c = 0; c < 0x10000; c++) {
  if (c >= 0xd800 && c <= 0xdfff) continue;
  const d = String.fromCharCode(c).normalize('NFD');
  if (d[0] === '\u0345' || ('\u0345' + d).normalize('NFD')[0] !== '\u0345') unsafe.add(c);
}
for (const [k] of contractions) {
  for (const ch of [...k].slice(1)) {
    const cp = ch.codePointAt(0);
    unsafe.add(cp < 0x10000 ? cp : 0xd800 + ((cp - 0x10000) >> 10));
  }
}
const unsafeRanges = [];
for (const c of [...unsafe].sort((a, b) => a - b)) {
  const last = unsafeRanges[unsafeRanges.length - 1];
  if (last && last[1] === c - 1) last[1] = c;
  else unsafeRanges.push([c, c]);
}

// Non-starters (combining class not 0) for discontiguous contractions:
// runs [first, count, rank of the class], the ranks in the order NFD sorts
// them in.
const ns = [];
for (let c = 0; c < 0x110000; c++) {
  if (c >= 0xd800 && c <= 0xdfff) continue;
  const ch = String.fromCodePoint(c);
  if (ch.normalize('NFD') !== ch) continue;
  if (c === 0x345 || ('\u0345' + ch).normalize('NFD')[0] !== '\u0345') ns.push(ch);
}
const cccCmp = (a, b) => (a === b ? 0 : ('x' + b + a).normalize('NFD') === 'x' + a + b ? -1 : ('x' + a + b).normalize('NFD') === 'x' + b + a ? 1 : 0);
ns.sort(cccCmp);
const nonStarters = [];
let rank = 0;
const rankOf = new Map();
ns.forEach((ch, i) => { if (i && cccCmp(ns[i - 1], ch)) rank++; rankOf.set(ch.codePointAt(0), rank + 1); });
for (const cp of [...rankOf.keys()].sort((a, b) => a - b)) {
  const last = nonStarters[nonStarters.length - 1], r = rankOf.get(cp);
  if (last && last[0] + last[1] === cp && last[2] === r) last[1]++;
  else nonStarters.push([cp, 1, r]);
}

const data = {
  version, singles: out, contractions: cont, stv, ideo, scripts: SCRIPTS, zero, digits, unsafe: unsafeRanges, nonStarters,
};
process.stdout.write(`// Generated by tools/intl_collator.js from CLDR's allkeys_CLDR.txt (UCA ${version}),
// Copyright © Unicode, Inc., under the Unicode License v3 (see LICENSE-unicode.txt).
// The root collation order of Intl.Collator (see internal_intl_collator.js).
'use strict';
module.exports = ${JSON.stringify(data)};
`);
