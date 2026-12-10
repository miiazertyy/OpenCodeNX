// Intl.Segmenter for nxsh's node: grapheme clusters, words and sentences
// as Node 22's ICU finds them in English (the rules of UAX #29, with ICU's
// word statuses for isWordLike). ICU splits Chinese, Japanese, Thai, Lao,
// Khmer and Burmese words with dictionaries; here Han and hiragana
// characters are words of their own and the others make one word per run.
// The break properties are in internal_intl_segmenter_data.js, made by
// tools/intl_segmenter.js from the Unicode Character Database.
'use strict';

const { canonicalizeLocaleList, resolveLocale, getOption, describe, defineSupportedLocalesOf } = require('internal/intl');

// ── The properties ──

const T32 = '0123456789abcdefghijklmnopqrstuv', C32 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ!#$%&*';
const DIGIT = new Int16Array(128).fill(-1);
for (let i = 0; i < 32; i++) {
  DIGIT[T32.charCodeAt(i)] = i;
  DIGIT[C32.charCodeAt(i)] = 32 + i;
}

const tables = { __proto__: null };
// A property's values: a table for the BMP, and runs above it
function table(name) {
  if (tables[name]) return tables[name];
  const d = require('internal/intl_segmenter_data')[name];
  const str = d.runs;
  let i = 0;
  const int = () => {
    let n = 0;
    for (;;) {
      const v = DIGIT[str.charCodeAt(i++)];
      if (v < 32) return n * 32 + v;
      n = n * 32 + v - 32;
    }
  };
  const bmp = new Uint16Array(0x10000), starts = [], vals = [];
  for (let cp = 0; i < str.length;) {
    const len = int() + 1, v = d.values[int()];
    if (cp < 0x10000) bmp.fill(v, cp, Math.min(cp + len, 0x10000));
    if (cp + len > 0x10000) {
      starts.push(Math.max(cp, 0x10000));
      vals.push(v);
    }
    cp += len;
  }
  return (tables[name] = { bmp, starts: Int32Array.from(starts), vals: Uint16Array.from(vals) });
}

function lookup(t, cp) {
  if (cp < 0x10000) return t.bmp[cp];
  const s = t.starts;
  let lo = 0, hi = s.length - 1;
  while (lo < hi) {
    const m = (lo + hi + 1) >> 1;
    if (s[m] <= cp) lo = m;
    else hi = m - 1;
  }
  return t.vals[lo];
}

// ── Grapheme clusters ──
// Grapheme_Cluster_Break, + 16 when Extended_Pictographic, + 32 * InCB

const G_CR = 1, G_LF = 2, G_CONTROL = 3, G_EXTEND = 4, G_ZWJ = 5, G_RI = 6, G_PREPEND = 7, G_SPACING = 8,
  G_L = 9, G_V = 10, G_T = 11, G_LV = 12, G_LVT = 13;
const INCB_CONSONANT = 1, INCB_EXTEND = 2, INCB_LINKER = 3;

function nextGrapheme(str, i) {
  const G = table('grapheme'), n = str.length;
  let cp = str.codePointAt(i), j = i + (cp > 0xffff ? 2 : 1);
  const v = lookup(G, cp);
  let p = v & 15;
  if (p === G_CR) return j < n && str.charCodeAt(j) === 10 ? j + 1 : j;
  if (p === G_LF || p === G_CONTROL) return j;
  let ri = p === G_RI ? 1 : 0;
  // GB11: 1 after ExtPict Extend*, 2 after ExtPict Extend* ZWJ
  let emoji = v & 16 ? 1 : 0;
  // GB9c: 1 after Consonant [Extend Linker]*, 2 once a Linker is in it
  let incb = v >> 5 === INCB_CONSONANT ? 1 : 0;
  while (j < n) {
    cp = str.codePointAt(j);
    const c = lookup(G, cp), g = c & 15, ic = c >> 5;
    if (g === G_CR || g === G_LF || g === G_CONTROL) break;
    const join = (p === G_L && (g === G_L || g === G_V || g === G_LV || g === G_LVT))
      || ((p === G_LV || p === G_V) && (g === G_V || g === G_T))
      || ((p === G_LVT || p === G_T) && g === G_T)
      || g === G_EXTEND || g === G_ZWJ || g === G_SPACING || p === G_PREPEND
      || (incb === 2 && ic === INCB_CONSONANT)
      || (emoji === 2 && (c & 16) !== 0)
      || (ri % 2 === 1 && g === G_RI);
    if (!join) break;
    if (ic === INCB_CONSONANT) incb = 1;
    else if (incb && ic === INCB_LINKER) incb = 2;
    else if (!(incb && ic === INCB_EXTEND)) incb = 0;
    if (c & 16) emoji = 1;
    else if (emoji === 1 && g === G_ZWJ) emoji = 2;
    else if (!(emoji === 1 && g === G_EXTEND)) emoji = 0;
    ri = g === G_RI ? ri + 1 : 0;
    p = g;
    j += cp > 0xffff ? 2 : 1;
  }
  return j;
}

// ── Words ──
// Word_Break as ICU's rules see it, + 32 when Extended_Pictographic, + 64
// for a Hangul syllable, + 128 for kana and kanji, + 256 when one such
// character alone is a word

const W_CR = 1, W_LF = 2, W_NEWLINE = 3, W_EXTEND = 4, W_ZWJ = 5, W_RI = 6, W_FORMAT = 7, W_KATAKANA = 8, W_HEBREW = 9,
  W_ALETTER = 10, W_SQ = 11, W_DQ = 12, W_MIDNUMLET = 13, W_MIDLETTER = 14, W_MIDNUM = 15, W_NUMERIC = 16,
  W_EXTENDNUMLET = 17, W_WSEGSPACE = 18;
const EXT_PICT = 32, HANGUL = 64, KANA_KANJI = 128, ALONE = 256;
const isExFm = (w) => w === W_EXTEND || w === W_ZWJ || w === W_FORMAT;
const isAHLetter = (w) => w === W_ALETTER || w === W_HEBREW;

// ICU's rule status (0 none, 100 number, 200 letter, 400 kana or ideograph)
// of the rules that join a unit of class q (a character and the Extend,
// Format and ZWJ after it) to one of class p, or -1
function pairStatus(p, q) {
  if (isAHLetter(p)) {
    if (isAHLetter(q) || q === W_NUMERIC || q === W_EXTENDNUMLET) return 200;
    if (p === W_HEBREW && q === W_SQ) return 200;
  } else if (p === W_NUMERIC) {
    if (q === W_NUMERIC || q === W_EXTENDNUMLET) return 100;
    if (isAHLetter(q)) return 200;
  } else if (p === W_KATAKANA) {
    if (q === W_KATAKANA || q === W_EXTENDNUMLET) return 400;
  } else if (p === W_EXTENDNUMLET) {
    if (isAHLetter(q) || q === W_EXTENDNUMLET) return 200;
    if (q === W_NUMERIC) return 100;
    if (q === W_KATAKANA) return 400;
  }
  return -1;
}

// p q r with q in the middle: the status, or -1
function tripleStatus(p, q, r) {
  if (isAHLetter(p) && isAHLetter(r) && (q === W_MIDLETTER || q === W_MIDNUMLET || q === W_SQ)) return 200;
  if (p === W_HEBREW && r === W_HEBREW && q === W_DQ) return 200;
  if (p === W_NUMERIC && r === W_NUMERIC && (q === W_MIDNUM || q === W_MIDNUMLET || q === W_SQ)) return 100;
  return -1;
}

// The status of a word that is (or ends with) one unit
function unitStatus(v, extended) {
  const w = v & 31;
  if (w === W_NUMERIC) return 100;
  if (isAHLetter(w)) return 200;
  if (v & HANGUL) return extended ? 0 : 200;
  if (v & ALONE) return 400;
  return 0;
}

let wordLike = false;
function nextWord(str, i) {
  const W = table('word'), n = str.length;
  let cp = str.codePointAt(i), j = i + (cp > 0xffff ? 2 : 1);
  let v = lookup(W, cp), w = v & 31;
  wordLike = false;
  if (w === W_CR) return j < n && str.charCodeAt(j) === 10 ? j + 1 : j;
  if (w === W_LF || w === W_NEWLINE) return j;
  // the end of the unit that starts at k, and the class of its last character
  let last = v, end = j;
  const unit = (k) => {
    for (;;) {
      if (k >= n) return k;
      const c = str.codePointAt(k), x = lookup(W, c);
      if (!isExFm(x & 31)) return k;
      last = x;
      k += c > 0xffff ? 2 : 1;
    }
  };
  // ICU's ^$ExFm+: at the start, Extend and Format are a unit of their own
  let base = isExFm(w) ? -1 : v;
  end = unit(j);
  let extended = end !== j, units = 1, status = 0, marks = base === -1 ? i : j;
  while (end < n) {
    cp = str.codePointAt(end);
    const c = lookup(W, cp), q = c & 31;
    if (q === W_CR || q === W_LF || q === W_NEWLINE) break;
    let st = -1, next = -1;
    // WB3c, WB3d, and ICU's Hangul syllables (before WB4: no Extend between)
    if ((last & 31) === W_ZWJ && c & EXT_PICT) st = 0;
    if (base !== -1 && !extended) {
      if (w === W_WSEGSPACE && q === W_WSEGSPACE) st = 0;
      if (base & HANGUL && c & HANGUL) st = 200;
    }
    if (base !== -1) {
      const p = base & 31;
      // WB6, WB7, WB7b, WB7c, WB11, WB12: the unit after q decides
      if (q === W_MIDLETTER || q === W_MIDNUMLET || q === W_MIDNUM || q === W_SQ || q === W_DQ) {
        const save = last, e = unit(end + (cp > 0xffff ? 2 : 1));
        last = save;
        if (e < n) {
          const s3 = tripleStatus(p, q, lookup(W, str.codePointAt(e)) & 31);
          if (s3 >= 0) {
            st = s3;
            next = e;
          }
        }
      }
      if (next < 0) {
        // WB15, WB16: a pair of regional indicators
        if (units === 1 && p === W_RI && q === W_RI) st = Math.max(st, 0);
        st = Math.max(st, pairStatus(p, q));
      }
    }
    if (st < 0) break;
    status = st;
    units++;
    if (next >= 0) {
      cp = str.codePointAt(next);
      units++;
    } else next = end;
    v = lookup(W, cp);
    w = v & 31;
    base = v;
    last = v;
    const k = next + (cp > 0xffff ? 2 : 1);
    end = unit(k);
    extended = end !== k;
    marks = k;
  }
  // (an ideograph that is Extend, U+16FE4, makes a word of the unit it ends)
  let mark = 0;
  for (let k = marks; k < end; k += cp > 0xffff ? 2 : 1) {
    cp = str.codePointAt(k);
    if (lookup(W, cp) & ALONE) mark = 400;
  }
  if (base === -1) {
    wordLike = mark > 0;
    return end;
  }
  let s = extended ? Math.max(unitStatus(base, true), mark) : Math.max(status, unitStatus(base, false));
  // ICU keeps runs of kana and kanji for its dictionary, which makes each of
  // their words a word, even of marks such as 々
  if (s === 0 && units === 1 && !extended && base & KANA_KANJI) {
    const before = i > 0 ? lookup(W, str.codePointAt(i - 1 - ((str.charCodeAt(i - 1) & 0xfc00) === 0xdc00 && i > 1 ? 1 : 0))) : 0;
    const after = end < n ? lookup(W, str.codePointAt(end)) : 0;
    if ((before | after) & KANA_KANJI) s = 400;
  }
  wordLike = s > 0;
  return end;
}

// ── Sentences ──

const S_CR = 1, S_LF = 2, S_EXTEND = 3, S_SEP = 4, S_FORMAT = 5, S_SP = 6, S_LOWER = 7, S_UPPER = 8, S_OLETTER = 9,
  S_NUMERIC = 10, S_ATERM = 11, S_SCONTINUE = 12, S_STERM = 13, S_CLOSE = 14;
const isParaSep = (c) => c === S_SEP || c === S_CR || c === S_LF;

function nextSentence(str, i) {
  const S = table('sentence'), n = str.length;
  let pos = i, prev = -1;
  // 0, or the terminator (S_ATERM, S_STERM) the sentence may end after
  let term = 0, before = -1, close = false, sp = false;
  // SB8: is there a lowercase letter after the terminator, before a letter or a terminator?
  const lower = (k) => {
    while (k < n) {
      const cp = str.codePointAt(k), c = lookup(S, cp);
      if (c === S_LOWER) return true;
      if (c === S_OLETTER || c === S_UPPER || isParaSep(c) || c === S_ATERM || c === S_STERM) return false;
      k += cp > 0xffff ? 2 : 1;
    }
    return false;
  };
  while (pos < n) {
    const cp = str.codePointAt(pos), c = lookup(S, cp);
    let end = pos + (cp > 0xffff ? 2 : 1);
    if (isParaSep(c)) {
      // SB3, SB4 (SB9 and SB10 keep it after a terminator)
      return c === S_CR && end < n && str.charCodeAt(end) === 10 ? end + 1 : end;
    }
    // SB5: Extend and Format belong to the character before them
    for (;;) {
      if (end >= n) break;
      const x = str.codePointAt(end), k = lookup(S, x);
      if (k !== S_EXTEND && k !== S_FORMAT) break;
      end += x > 0xffff ? 2 : 1;
    }
    if (term) {
      const direct = !close && !sp;
      if (term === S_ATERM && direct && c === S_NUMERIC) term = 0; // SB6
      else if (term === S_ATERM && direct && (before === S_UPPER || before === S_LOWER) && c === S_UPPER) term = 0; // SB7
      else if (c === S_CLOSE && !sp) { close = true; pos = end; continue; } // SB9
      else if (c === S_SP) { sp = true; pos = end; continue; } // SB9, SB10
      else if (c === S_SCONTINUE || c === S_ATERM || c === S_STERM) term = 0; // SB8a
      else if (term === S_ATERM && lower(pos)) term = 0; // SB8
      else return pos; // SB11
    }
    if (c === S_ATERM || c === S_STERM) {
      term = c;
      before = prev;
      close = sp = false;
    }
    prev = c;
    pos = end;
  }
  return n;
}

// ── Intl.Segmenter ──

const C = 'Intl.Segmenter';
const SEGMENTER = new WeakMap(), SEGMENTS = new WeakMap(), ITERATOR = new WeakMap();

function toStr(v) {
  if (typeof v === 'symbol') throw new TypeError('Cannot convert a Symbol value to a string');
  return `${v}`;
}

function Segmenter(locales, options) {
  if (!new.target) throw new TypeError("Constructor Intl.Segmenter requires 'new'");
  const requested = canonicalizeLocaleList(locales);
  if (options === undefined) options = { __proto__: null };
  else if (options === null || (typeof options !== 'object' && typeof options !== 'function')) throw new TypeError('invalid_argument');
  getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', C);
  const r = resolveLocale(requested, [], {}, () => false);
  const granularity = getOption(options, 'granularity', 'string', ['grapheme', 'word', 'sentence'], 'grapheme', C);
  SEGMENTER.set(this, { locale: r.locale, granularity });
}

function segmenterState(v, method) {
  const s = v !== null && typeof v === 'object' ? SEGMENTER.get(v) : undefined;
  if (s) return s;
  throw new TypeError(`Method Intl.Segmenter.prototype.${method} called on incompatible receiver ${describe(v)}`);
}

// The end of the segment at i, and wordLike for words
function nextBoundary(granularity, str, i) {
  if (granularity === 'grapheme') return nextGrapheme(str, i);
  if (granularity === 'word') return nextWord(str, i);
  return nextSentence(str, i);
}

function segmentData(st, start, end, like) {
  const o = { segment: st.str.slice(start, end), index: start, input: st.str };
  if (st.granularity === 'word') o.isWordLike = like;
  return o;
}

const SegmentsPrototype = {};
Object.defineProperties(SegmentsPrototype, {
  containing: {
    configurable: true, writable: true,
    value: function containing(index) {
      const st = this !== null && typeof this === 'object' ? SEGMENTS.get(this) : undefined;
      if (!st) throw new TypeError(`Method %Segments.prototype%.containing called on incompatible receiver ${describe(this)}`);
      let k = Number(index);
      k = Number.isNaN(k) ? 0 : Math.trunc(k);
      const str = st.str;
      if (k < 0 || k >= str.length) return undefined;
      // the boundaries from the start, as far as needed
      const b = st.bounds, like = st.likes;
      while (b[b.length - 1] <= k) {
        b.push(nextBoundary(st.granularity, str, b[b.length - 1]));
        like.push(wordLike);
      }
      let lo = 0, hi = b.length - 1;
      while (hi - lo > 1) {
        const m = (lo + hi) >> 1;
        if (b[m] <= k) lo = m;
        else hi = m;
      }
      return segmentData(st, b[lo], b[hi], like[hi]);
    },
  },
  [Symbol.iterator]: {
    configurable: true, writable: true,
    value: {
      [Symbol.iterator]() {
        const st = this !== null && typeof this === 'object' ? SEGMENTS.get(this) : undefined;
        if (!st) throw new TypeError(`Method %Segments.prototype%[@@iterator] called on incompatible receiver ${describe(this)}`);
        const it = Object.create(SegmentIteratorPrototype);
        ITERATOR.set(it, { st, pos: 0 });
        return it;
      },
    }[Symbol.iterator],
  },
});

const SegmentIteratorPrototype = Object.create(Object.getPrototypeOf(Object.getPrototypeOf([][Symbol.iterator]())));
Object.defineProperties(SegmentIteratorPrototype, {
  next: {
    configurable: true, writable: true,
    value: function next() {
      const it = this !== null && typeof this === 'object' ? ITERATOR.get(this) : undefined;
      if (!it) throw new TypeError(`Method %SegmentIterator.prototype%.next called on incompatible receiver ${describe(this)}`);
      const st = it.st;
      if (it.pos >= st.str.length) return { value: undefined, done: true };
      const start = it.pos;
      it.pos = nextBoundary(st.granularity, st.str, start);
      return { value: segmentData(st, start, it.pos, wordLike), done: false };
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: 'Segmenter String Iterator' },
});

Object.defineProperties(Segmenter.prototype, {
  resolvedOptions: {
    configurable: true, writable: true,
    value: function resolvedOptions() {
      const s = segmenterState(this, 'resolvedOptions');
      return { locale: s.locale, granularity: s.granularity };
    },
  },
  segment: {
    configurable: true, writable: true,
    value: function segment(string) {
      const s = segmenterState(this, 'segment');
      const segments = Object.create(SegmentsPrototype);
      SEGMENTS.set(segments, { granularity: s.granularity, str: toStr(string), bounds: [0], likes: [false] });
      return segments;
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: C },
});
defineSupportedLocalesOf(Segmenter);
Object.defineProperty(Segmenter, 'length', { value: 0 });

module.exports = { Segmenter, nextGrapheme, nextWord, nextSentence };
