// Writes romfs/js/node/internal_intl_segmenter_data.js: the break properties
// nxsh's Intl.Segmenter uses, from the Unicode Character Database:
//   node tools/intl_segmenter.js <dir> > romfs/js/node/internal_intl_segmenter_data.js
// <dir> holds these files of the Unicode version this Node has (17.0.0 for
// Node 22's ICU 78), from https://www.unicode.org/Public/17.0.0/ucd/:
//   auxiliary/GraphemeBreakProperty.txt, auxiliary/WordBreakProperty.txt,
//   auxiliary/SentenceBreakProperty.txt, emoji/emoji-data.txt,
//   DerivedCoreProperties.txt and LineBreak.txt
// (Unicode License v3). Read here as data only. Scripts and Ideographic come
// from this Node's own regular expressions, which are the same version.
'use strict';
const fs = require('fs');
const path = require('path');

const dir = process.argv[2];
const read = (name) => {
  const text = fs.readFileSync(path.join(dir, name), 'utf8');
  const m = /-(\d+\.\d+\.\d+)\.txt/.exec(text.slice(0, 200)) || /^# Version: (\d+\.\d+)/m.exec(text);
  const v = m[1].replace(/\.0$/, '');
  if (v !== process.versions.unicode && v !== `${process.versions.unicode}.0`) {
    throw new Error(`${name} is Unicode ${m[1]}, this Node's Unicode is ${process.versions.unicode}`);
  }
  return text;
};
// The value of a property for every code point: lines "a..b ; Value # ..."
// (or "a..b ; Prop ; Value" with prop)
function property(text, prop, fallback) {
  const out = new Array(0x110000).fill(fallback);
  for (const line of text.split('\n')) {
    const l = line.replace(/#.*/, '').trim();
    if (!l) continue;
    const f = l.split(';').map((x) => x.trim());
    let v = f[1];
    if (prop !== undefined) {
      if (f[1] !== prop) continue;
      v = f[2];
    }
    const [a, b] = f[0].split('..').map((x) => parseInt(x, 16));
    for (let c = a; c <= (b === undefined ? a : b); c++) out[c] = v;
  }
  return out;
}

const gcb = property(read('GraphemeBreakProperty.txt'), undefined, 'Other');
const wb = property(read('WordBreakProperty.txt'), undefined, 'Other');
const sb = property(read('SentenceBreakProperty.txt'), undefined, 'Other');
const emoji = property(fs.readFileSync(path.join(dir, 'emoji-data.txt'), 'utf8'), undefined, '');
const incb = property(read('DerivedCoreProperties.txt'), 'InCB', 'None');
const lb = property(read('LineBreak.txt'), undefined, 'XX');
const extPict = new Uint8Array(0x110000);
for (const line of fs.readFileSync(path.join(dir, 'emoji-data.txt'), 'utf8').split('\n')) {
  const m = /^([0-9A-F]+)(?:\.\.([0-9A-F]+))?\s*;\s*Extended_Pictographic\b/.exec(line);
  if (m) for (let c = parseInt(m[1], 16); c <= parseInt(m[2] || m[1], 16); c++) extPict[c] = 1;
}
void emoji;

const is = (re) => (c) => re.test(String.fromCodePoint(c));
const han = is(/\p{Script=Han}/u), hiragana = is(/\p{Script=Hiragana}/u), ideographic = is(/\p{Ideographic}/u);

// ── Grapheme clusters: Grapheme_Cluster_Break, + 16 when
// Extended_Pictographic, + 32 * Indic_Conjunct_Break ──
const GCB = ['Other', 'CR', 'LF', 'Control', 'Extend', 'ZWJ', 'Regional_Indicator', 'Prepend', 'SpacingMark', 'L', 'V', 'T', 'LV', 'LVT'];
const INCB = ['None', 'Consonant', 'Extend', 'Linker'];
const grapheme = new Array(0x110000);
for (let c = 0; c < 0x110000; c++) {
  const g = GCB.indexOf(gcb[c]), i = INCB.indexOf(incb[c]);
  if (g < 0 || i < 0) throw new Error(`grapheme ${c.toString(16)}`);
  grapheme[c] = g + 16 * extPict[c] + 32 * i;
}

// ── Words: Word_Break as ICU's word rules see it, + 32 when
// Extended_Pictographic, + 64 for a Hangul syllable, + 128 for kana and
// kanji (ICU's dictionary characters), + 256 when one such character alone
// is a word (ICU's status 400) ──
const WB = ['Other', 'CR', 'LF', 'Newline', 'Extend', 'ZWJ', 'Regional_Indicator', 'Format', 'Katakana', 'Hebrew_Letter',
  'ALetter', 'Single_Quote', 'Double_Quote', 'MidNumLet', 'MidLetter', 'MidNum', 'Numeric', 'ExtendNumLet', 'WSegSpace'];
const word = new Array(0x110000);
for (let c = 0; c < 0x110000; c++) {
  let w = WB.indexOf(wb[c]);
  if (w < 0) throw new Error(`word ${c.toString(16)}`);
  const hangul = c >= 0xac00 && c <= 0xd7a3;
  const kanaKanji = han(c) || hiragana(c) || wb[c] === 'Katakana';
  let alone = ideographic(c) || hiragana(c) || wb[c] === 'Katakana';
  // ICU's ALetterPlus: ALetter without the dictionary characters, and the
  // Complex_Context (Thai, Lao, ...) letters
  if (w === 10 && (hangul || kanaKanji)) w = 0;
  if (w === 0 && lb[c] === 'SA' && gcb[c] !== 'Control' && !kanaKanji && !hangul) w = 10;
  // Han marks that are Extend (U+16FF0) are dictionary characters in ICU
  if (w === 4 && kanaKanji) { w = 0; alone = true; }
  word[c] = w + 32 * extPict[c] + 64 * hangul + 128 * kanaKanji + 256 * alone;
}

// ── Sentences: Sentence_Break ──
const SB = ['Other', 'CR', 'LF', 'Extend', 'Sep', 'Format', 'Sp', 'Lower', 'Upper', 'OLetter', 'Numeric', 'ATerm', 'SContinue', 'STerm', 'Close'];
const sentence = new Array(0x110000);
for (let c = 0; c < 0x110000; c++) {
  sentence[c] = SB.indexOf(sb[c]);
  if (sentence[c] < 0) throw new Error(`sentence ${c.toString(16)}`);
}

// ── Encoding: runs of one value as (length - 1, index in the values) ──
// Numbers: base 32, the last digit from T, the others from C.
const T = '0123456789abcdefghijklmnopqrstuv', C = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ!#$%&*';
const vint = (n) => { if (n < 0 || !Number.isSafeInteger(n)) throw new Error('vint ' + n); let s = T[n % 32]; n = Math.floor(n / 32); while (n > 0) { s = C[n % 32] + s; n = Math.floor(n / 32); } return s; };
function runs(values) {
  // the values, most frequent first, so that their indexes are short
  const count = new Map();
  for (const v of values) count.set(v, (count.get(v) || 0) + 1);
  const order = [...count.keys()].sort((a, b) => count.get(b) - count.get(a) || a - b);
  const index = new Map(order.map((v, i) => [v, i]));
  let s = '';
  for (let c = 0; c < values.length;) {
    let e = c + 1;
    while (e < values.length && values[e] === values[c]) e++;
    s += vint(e - c - 1) + vint(index.get(values[c]));
    c = e;
  }
  return { values: order, runs: s };
}

const data = { version: process.versions.unicode, grapheme: runs(grapheme), word: runs(word), sentence: runs(sentence) };
process.stdout.write(`// Generated by tools/intl_segmenter.js from the Unicode Character Database
// ${process.versions.unicode}.0, Copyright © Unicode, Inc., under the Unicode License v3 (see LICENSE-unicode.txt).
// The break properties of Intl.Segmenter (see internal_intl_segmenter.js).
'use strict';
module.exports = ${JSON.stringify(data)};
`);
