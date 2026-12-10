// Intl.Collator and String.prototype.localeCompare for nxsh's node: the
// root collation order of CLDR (UCA), which is English's, as Node 22's ICU
// compares. The weights are in internal_intl_collator_data.js, made by
// tools/intl_collator.js from CLDR's allkeys_CLDR.txt.
'use strict';

const { canonicalizeLocaleList, resolveLocale, getOption, toObject, describe, defineSupportedLocalesOf } = require('internal/intl');

// ── The weights ──
// An element (one collation element) is a number: P * 32768 + secondary *
// 64 + tertiary * 2 + variable, where P is twice the primary weight (an odd
// P is a number in numeric collation, just before the digits).

const T32 = '0123456789abcdefghijklmnopqrstuv', C32 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ!#$%&*';
const DIGIT = new Int16Array(128).fill(-1);
for (let i = 0; i < 32; i++) {
  DIGIT[T32.charCodeAt(i)] = i;
  DIGIT[C32.charCodeAt(i)] = 32 + i;
}
const unzz = (n) => (n % 2 ? -(n + 1) / 2 : n / 2);
const PSHIFT = 32768;
const pack = (p, s, t, v) => p * 2 * PSHIFT + s * 64 + t * 2 + v;

let W;   // the tables, made at first use
function weights() {
  if (W) return W;
  const d = require('internal/intl_collator_data');
  let str = '', i = 0, prevP = 0;
  const int = () => {
    let n = 0;
    for (;;) {
      const v = DIGIT[str.charCodeAt(i++)];
      if (v < 32) return n * 32 + v;
      n = n * 32 + v - 32;
    }
  };
  const element = () => {
    const k = int(), [s, t, v] = d.stv[k >> 1];
    let p = 0;
    if (k & 1) prevP = p = prevP + unzz(int());
    return pack(p, s, t, v);
  };
  // runs of code points: start, length, where their elements start in pool
  const start = [], len = [], at = [], count = [], pool = [];
  str = d.singles;
  let next = 0;
  while (i < str.length) {
    const cp = next + int(), n = int() + 1, m = int();
    start.push(cp), len.push(n), at.push(pool.length), count.push(m);
    for (let k = 0; k < m; k++) pool.push(element());
    if (n > 1) prevP += n - 1;
    next = cp + n;
  }
  const bmp = new Uint16Array(0x10000);   // a BMP code point's run, plus one
  for (let r = 0; r < start.length && start[r] < 0x10000; r++) {
    for (let cp = start[r]; cp < start[r] + len[r] && cp < 0x10000; cp++) bmp[cp] = r + 1;
  }
  // contractions by their first code point, the longest first
  const cont = new Map();
  for (const [k, e] of d.contractions) {
    str = e;
    i = 0;
    prevP = 0;
    const els = [];
    while (i < str.length) els.push(element());
    const first = k.codePointAt(0), rest = [...k].slice(1).map((c) => c.codePointAt(0));
    if (!cont.has(first)) cont.set(first, []);
    cont.get(first).push([rest, els]);
  }
  for (const l of cont.values()) l.sort((a, b) => b[0].length - a[0].length);
  const contKey = new Map();   // "cp,cp,..." -> elements
  for (const [first, l] of cont) for (const [rest, els] of l) contKey.set([first, ...rest].join(), els);
  const ccc = new Map();   // non-starters: the rank of their combining class
  for (const [cp, n, r] of d.nonStarters) for (let k = 0; k < n; k++) ccc.set(cp + k, r);
  const digitOf = new Map();
  for (const [cp, n, v] of d.digits) for (let k = 0; k < n; k++) digitOf.set(cp + k, v + k);
  // UTF-16 units ICU does not back up over (see compareStrings): 1 unsafe, 2 a digit
  const unsafe = new Uint8Array(0x10000);
  for (const [a, b] of d.unsafe) unsafe.fill(1, a, b + 1);
  unsafe.fill(1, 0xdc00, 0xe000);
  for (const [cp, n] of d.digits) if (cp < 0x10000) unsafe.fill(2, cp, cp + n);
  W = {
    start: Int32Array.from(start), len: Int32Array.from(len), at: Int32Array.from(at), count: Uint8Array.from(count),
    pool: Float64Array.from(pool), bmp, cont, contKey, ccc, ideo: d.ideo, scripts: d.scripts, zero: d.zero, digitOf, unsafe,
  };
  return W;
}

// The elements of one code point, pushed onto out.
function pushElements(w, cp, out) {
  let r;
  if (cp < 0x10000) r = w.bmp[cp] - 1;
  else {
    let lo = 0, hi = w.start.length - 1;
    r = -1;
    while (lo <= hi) {
      const m = (lo + hi) >> 1;
      if (w.start[m] <= cp) {
        r = m;
        lo = m + 1;
      } else hi = m - 1;
    }
    if (r >= 0 && cp >= w.start[r] + w.len[r]) r = -1;
  }
  if (r >= 0) {
    const a = w.at[r];
    if (w.len[r] > 1) out.push(w.pool[a] + (cp - w.start[r]) * 2 * PSHIFT);
    else for (let k = 0; k < w.count[r]; k++) out.push(w.pool[a + k]);
    return;
  }
  // implicit weights: Tangut, Nushu, Khitan; Han; anything else unassigned
  for (const [a, b, base] of w.scripts) {
    if (cp >= a && cp <= b) {
      out.push(pack(base, 0x20, 2, 0), pack((cp - a) | 0x8000, 0, 0, 0));
      return;
    }
  }
  let base = 0xfbc0;
  for (const [a, b] of w.ideo) {
    if (cp >= a && cp <= b) {
      base = (cp >= 0x4e00 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfaff) ? 0xfb40 : 0xfb80;
      break;
    }
  }
  out.push(pack(base + (cp >> 15), 0x20, 2, 0), pack((cp & 0x7fff) | 0x8000, 0, 0, 0));
}

function pushNumber(w, ds, out) {
  let z = 0;
  while (z < ds.length - 1 && ds[z] === 0) z++;
  out.push((w.zero * 2 - 1) * PSHIFT + 0x20 * 64 + 2 * 2, (ds.length - z + 1) * PSHIFT + 0x20 * 64 + 4);
  for (let k = z; k < ds.length; k++) out.push((ds[k] + 1) * PSHIFT + 0x20 * 64 + 4);
}

// The elements of a string, in NFD; with numeric, each run of decimal
// digits is one number: an odd P (between the primaries before the digits
// and digit zero's), its count of digits without the leading zeros, then
// those digits.
function elements(s, numeric) {
  const w = weights();
  const cps = [];
  for (const ch of s.normalize('NFD')) cps.push(ch.codePointAt(0));
  const out = [];
  for (let i = 0; i < cps.length;) {
    const cp = cps[i];
    if (numeric && w.digitOf.has(cp)) {
      const ds = [];
      while (i < cps.length && w.digitOf.has(cps[i])) ds.push(w.digitOf.get(cps[i++]));
      pushNumber(w, ds, out);
      continue;
    }
    const list = w.cont.get(cp);
    if (list) {
      // the longest contraction here, then the non-starters after it that
      // nothing blocks (UCA's discontiguous match)
      let key = [cp], els = null;
      for (const c of list) {
        const rest = c[0];
        if (i + rest.length >= cps.length) continue;
        let ok = true;
        for (let k = 0; k < rest.length; k++) {
          if (cps[i + 1 + k] !== rest[k]) {
            ok = false;
            break;
          }
        }
        if (ok) {
          key = [cp, ...rest];
          els = c[1];
          break;
        }
      }
      const end = i + key.length;
      let last = 0;
      for (let k = end; k < cps.length;) {
        const c = w.ccc.get(cps[k]);
        if (!c) break;
        const e = c > last && w.contKey.get(key.join() + ',' + cps[k]);
        if (e) {
          key.push(cps[k]);
          els = e;
          cps.splice(k, 1);
        } else {
          last = c;
          k++;
        }
      }
      if (els) {
        for (const e of els) out.push(e);
        i = end;
        continue;
      }
    }
    pushElements(w, cp, out);
    i++;
  }
  return out;
}

// UCA's uppercase tertiary weights
const UPPER = new Uint8Array(32);
for (const t of [0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0e, 0x11, 0x12, 0x1d]) UPPER[t] = 1;

// A string's sort key: its weights level by level as UTF-16 units (each
// above 0, which ends a level), so that keys compare as the strings do:
// primary (two units each), then by sensitivity case, or secondary and
// tertiary. With shifted (ignorePunctuation), variable elements and the
// ignorable ones after them count for nothing.
function sortKey(st, str) {
  if (!st.shifted) {
    const k = quickKey(st, str);
    if (k !== undefined) return k;
  }
  return sortKeyOf(st, elements(str, st.numeric), st.sensitivity);
}
function sortKeyOf(st, els, sensitivity = 'all') {
  const l1 = [], l2 = [], l3 = [], lc = [];
  const upperFirst = st.caseFirst === 'upper', caseFirst = st.caseFirst !== 'false';
  let afterVariable = false;
  for (let i = 0; i < els.length; i++) {
    const e = els[i];
    const P = Math.floor(e / PSHIFT), rest = e - P * PSHIFT;
    const sec = rest >> 6, t = (rest >> 1) & 31;
    if (st.shifted) {
      if (rest & 1) {
        afterVariable = true;
        continue;
      }
      if (P || !e) afterVariable = false;   // ICU: a completely ignorable one ends it too
      else if (afterVariable) continue;
    }
    const cs = upperFirst ? 1 - UPPER[t] : UPPER[t];
    if (P) {
      l1.push(1 + Math.floor(P / 0xfffe), 1 + (P % 0xfffe));
      lc.push(1 + cs);
    }
    if (sec) l2.push(sec);
    if (t) l3.push(caseFirst ? 1 + cs * 64 + t : t);
  }
  return levelKey(sensitivity, l1, l2, l3, lc);
}
function levelKey(sensitivity, l1, l2, l3, lc) {
  const k = String.fromCharCode.apply(null, l1);
  switch (sensitivity) {
    case 'all': return [k, String.fromCharCode.apply(null, l2), String.fromCharCode.apply(null, l3), String.fromCharCode.apply(null, lc)].join('\0');
    case 'base': return k;
    case 'case': return k + '\0' + String.fromCharCode.apply(null, lc);
    case 'accent': return k + '\0' + String.fromCharCode.apply(null, l2);
    default: return k + '\0' + String.fromCharCode.apply(null, l2) + '\0' + String.fromCharCode.apply(null, l3);
  }
}
// The same, one BMP character (or number) at a time, each one's part of
// every level kept, for text with no contraction and no supplementary
// character, not shifted; undefined for the rest.
const parts = { false: new Map(), upper: new Map(), lower: new Map() };
function quickKey(st, str) {
  const w = weights(), nf = str.normalize('NFD'), cache = parts[st.caseFirst];
  let k1 = '', k2 = '', k3 = '', kc = '';
  for (let i = 0; i < nf.length; i++) {
    const cp = nf.charCodeAt(i);
    if (st.numeric && w.digitOf.has(cp)) {
      const ds = [];
      while (i < nf.length && w.digitOf.has(nf.charCodeAt(i))) ds.push(w.digitOf.get(nf.charCodeAt(i++)));
      if (i < nf.length && (nf.charCodeAt(i) & 0xfc00) === 0xd800) return undefined;
      i--;
      const els = [];
      pushNumber(w, ds, els);
      const k = sortKeyOf(st, els).split('\0');
      k1 += k[0];
      k2 += k[1];
      k3 += k[2];
      kc += k[3];
      continue;
    }
    let e = cache.get(cp);
    if (e === undefined) {
      if ((cp >= 0xd800 && cp <= 0xdfff) || w.cont.has(cp)) return undefined;
      const els = [];
      pushElements(w, cp, els);
      const k = sortKeyOf(st, els).split('\0');
      e = [k[0], k[1], k[2], k[3]];
      cache.set(cp, e);
    }
    k1 += e[0];
    k2 += e[1];
    k3 += e[2];
    kc += e[3];
  }
  switch (st.sensitivity) {
    case 'base': return k1;
    case 'case': return k1 + '\0' + kc;
    case 'accent': return k1 + '\0' + k2;
    default: return k1 + '\0' + k2 + '\0' + k3;
  }
}

// the keys of the strings a collator saw last
function keyOf(st, s) {
  let k = st.keys.get(s);
  if (k === undefined) {
    if (st.keys.size >= 65536) st.keys.clear();
    k = sortKey(st, s);
    st.keys.set(s, k);
  }
  return k;
}

// ICU compares from where the strings first differ (in UTF-16 units),
// backed up while the unit there is unsafe: part of a contraction or
// combining sequence, or with numeric a digit. That is the whole strings'
// order, but where a run of digits goes on in a supplementary digit: the
// number then starts anew after the split.
function compareStrings(st, x, y) {
  if (x === y) return 0;
  if (st.numeric) {
    const w = weights(), unsafe = w.unsafe, n = Math.min(x.length, y.length);
    let eq = 0;
    while (eq < n && x.charCodeAt(eq) === y.charCodeAt(eq)) eq++;
    if (eq > 0) {
      const bad = (u) => unsafe[u] !== 0;
      if ((eq !== x.length && bad(x.charCodeAt(eq))) || (eq !== y.length && bad(y.charCodeAt(eq)))) {
        while (--eq > 0 && bad(x.charCodeAt(eq)));
      }
      const before = x.codePointAt(eq - 1 - (eq > 1 && (x.charCodeAt(eq - 1) & 0xfc00) === 0xdc00 ? 1 : 0));
      if (eq > 0 && w.digitOf.has(before)) {
        const a = sortKey(st, x.slice(eq)), b = sortKey(st, y.slice(eq));
        return a < b ? -1 : a > b ? 1 : 0;
      }
    }
  }
  const a = keyOf(st, x), b = keyOf(st, y);
  return a < b ? -1 : a > b ? 1 : 0;
}

// ── Intl.Collator ──

const COLL = Symbol('Collator');
const C = 'Intl.Collator';
// the collations V8 takes for English: ICU's root ones
const COLLATIONS = ['emoji', 'eor'];

function createCollator(locales, options) {
  const requested = canonicalizeLocaleList(locales);
  options = options === undefined ? { __proto__: null } : toObject(options);
  const usage = getOption(options, 'usage', 'string', ['sort', 'search'], 'sort', C);
  getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', C);
  const co = getOption(options, 'collation', 'string', undefined, undefined, C);
  if (co !== undefined && !/^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i.test(co)) throw new RangeError(`Invalid collation : ${co}`);
  let kn = getOption(options, 'numeric', 'boolean', undefined, undefined, C);
  if (kn !== undefined) kn = String(kn);
  const kf = getOption(options, 'caseFirst', 'string', ['upper', 'lower', 'false'], undefined, C);
  const r = resolveLocale(requested, ['co', 'kf', 'kn'], { co: co && co.toLowerCase(), kf, kn }, (k, v) => {
    if (k === 'co') return COLLATIONS.includes(v);
    if (k === 'kf') return ['upper', 'lower', 'false'].includes(v);
    return v === 'true' || v === 'false';
  });
  const sensitivity = getOption(options, 'sensitivity', 'string', ['base', 'accent', 'case', 'variant'], 'variant', C);
  const ignorePunctuation = getOption(options, 'ignorePunctuation', 'boolean', undefined, false, C);
  return {
    locale: r.locale, usage, sensitivity, ignorePunctuation, collation: r.co || 'default',
    numeric: r.kn === 'true', caseFirst: r.kf || 'false', shifted: ignorePunctuation, keys: new Map(),
  };
}

function Collator(locales, options) {
  if (!new.target) return new Collator(locales, options);
  Object.defineProperty(this, COLL, { value: createCollator(locales, options) });
}

function collState(v, method, getter) {
  const s = v !== null && typeof v === 'object' ? v[COLL] : undefined;
  if (s) return s;
  throw new TypeError(`Method ${getter ? 'get ' : ''}Intl.Collator.prototype.${method} called on incompatible receiver ${describe(v)}`);
}

const BOUND = Symbol('boundCompare');
Object.defineProperties(Collator.prototype, {
  resolvedOptions: {
    configurable: true, writable: true,
    value: function resolvedOptions() {
      const s = collState(this, 'resolvedOptions');
      return {
        locale: s.locale, usage: s.usage, sensitivity: s.sensitivity, ignorePunctuation: s.ignorePunctuation,
        collation: s.collation, numeric: s.numeric, caseFirst: s.caseFirst,
      };
    },
  },
  compare: {
    configurable: true,
    get() {
      const s = collState(this, 'compare', true);
      if (!s[BOUND]) {
        const f = (x, y) => compareStrings(s, `${x}`, `${y}`);
        Object.defineProperty(f, 'name', { value: '' });
        s[BOUND] = f;
      }
      return s[BOUND];
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: 'Intl.Collator' },
});
defineSupportedLocalesOf(Collator);
Object.defineProperty(Collator, 'length', { value: 0 });

// String.prototype.localeCompare; with no locales or options, one collator
let plain;
function localeCompare(that, locales, options) {
  if (this === undefined || this === null) throw new TypeError('String.prototype.localeCompare called on null or undefined');
  const s = `${this}`, t = `${that}`;
  const st = locales === undefined && options === undefined ? plain || (plain = createCollator()) : createCollator(locales, options);
  return compareStrings(st, s, t);
}

module.exports = { Collator, localeCompare };
