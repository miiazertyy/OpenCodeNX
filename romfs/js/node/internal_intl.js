// Intl for nxsh's node. QuickJS has none, so this is ECMA-402 written in
// JavaScript for English: what Node 22 (ICU) prints for "en" and "en-US".
// Other locales resolve to en-US, as in a Node built with only English
// (small-icu). The English data (CLDR) is in internal_intl_data.js.
'use strict';

let data_;
function data() {
  if (!data_) data_ = require('internal/intl_data');
  return data_;
}

const DEFAULT_LOCALE = 'en-US';

// ── Options ──

function toObject(v) {
  if (v === undefined) return { __proto__: null };
  if (v === null) throw new TypeError('Cannot convert undefined or null to object');
  return Object(v);
}

// GetOption: undefined when absent and no fallback
function getOption(options, prop, type, values, fallback, ctor) {
  let v = options[prop];
  if (v === undefined) return fallback;
  if (type === 'boolean') v = Boolean(v);
  else v = String(v);
  if (values !== undefined && !values.includes(v))
    throw new RangeError(`Value ${v} out of range for ${ctor} options property ${prop}`);
  return v;
}

function defaultNumberOption(v, min, max, fallback, prop) {
  if (v === undefined) return fallback;
  v = Number(v);
  if (Number.isNaN(v) || v < min || v > max) throw new RangeError(`${prop} value is out of range.`);
  return Math.floor(v);
}

function getNumberOption(options, prop, min, max, fallback) {
  return defaultNumberOption(options[prop], min, max, fallback, prop);
}

// ── Locales ──

// V8's check before ICU's: a unicode_language_id up to the end or the first
// extension (tokens as C++'s getline makes them: no empty last one).
function startsWithLanguageId(tag) {
  const t = tag.split('-');
  if (t[t.length - 1] === '') t.pop();
  if (!t.length || !/^([A-Za-z]{2,3}|[A-Za-z]{5,8})$/.test(t[0])) return false;
  const singleton = (x) => /^[A-Za-z0-9]$/.test(x);
  let i = 1;
  if (i === t.length || singleton(t[i])) return true;
  if (/^[A-Za-z]{4}$/.test(t[i]) && ++i === t.length) return true;
  if (/^([A-Za-z]{2}|[0-9]{3})$/.test(t[i])) i++;
  for (; i < t.length; i++) {
    if (singleton(t[i])) return true;
    if (!/^([A-Za-z0-9]{5,8}|[0-9][A-Za-z0-9]{3})$/.test(t[i])) return false;
  }
  return true;
}

const LEGACY = ['in', 'iw', 'ji', 'jw', 'mo', 'sh', 'tl', 'no'];

// A BCP 47 tag in its canonical form, as V8 and ICU make it (UTS 35 with
// CLDR's aliases), or a RangeError.
function canonicalizeTag(tag) {
  if (!startsWithLanguageId(tag)) throw new RangeError('Incorrect locale information provided');
  // V8 returns a two-letter code, but for the old ones, as it is
  if ((/^[a-z]{2}$/.test(tag) && !LEGACY.includes(tag)) || tag === 'fil') return tag;
  const low = tag.toLowerCase();
  const bad = () => new RangeError(`Invalid language tag: ${low}`);
  const parts = low.split('-');
  if (parts.some((p) => !/^[a-z0-9]{1,8}$/.test(p))) throw bad();
  let i = 0;
  const raw = parts[i++];
  let lang = raw, script = '', region = '';
  let variants = [];
  if (i < parts.length && /^[a-z]{4}$/.test(parts[i])) {
    script = parts[i][0].toUpperCase() + parts[i].slice(1);
    i++;
  }
  if (i < parts.length && /^([a-z]{2}|[0-9]{3})$/.test(parts[i])) region = parts[i++].toUpperCase();
  while (i < parts.length && /^([a-z0-9]{5,8}|[0-9][a-z0-9]{3})$/.test(parts[i])) {
    if (variants.includes(parts[i])) throw bad();
    variants.push(parts[i++]);
  }
  const exts = [];
  const seen = new Set();
  let priv = '';
  let kw = null;
  while (i < parts.length) {
    const sgl = parts[i++];
    if (sgl.length !== 1) throw bad();
    if (sgl === 'x') {
      if (i >= parts.length) throw bad();
      priv = '-x-' + parts.slice(i).join('-');
      break;
    }
    if (seen.has(sgl)) throw bad();
    seen.add(sgl);
    const sub = [];
    while (i < parts.length && parts[i].length > 1) sub.push(parts[i++]);
    if (!sub.length) throw bad();
    if (sgl === 'u') {
      const attrs = [];
      let k = 0;
      while (k < sub.length && sub[k].length >= 3) attrs.push(sub[k++]);
      kw = [];
      while (k < sub.length) {
        const key = sub[k++];
        if (!/^[a-z0-9][a-z]$/.test(key)) throw bad();
        const type = [];
        while (k < sub.length && sub[k].length >= 3) type.push(sub[k++]);
        if (!kw.some((e) => e[0] === key)) kw.push([key, type.join('-')]);
      }
      exts.push(['u', attrs]);
    } else {
      // CLDR's one alias in -t- fields: m0-names is m0-prprname
      if (sgl === 't') for (let k = 1; k < sub.length; k++) if (sub[k - 1] === 'm0' && sub[k] === 'names') sub[k] = 'prprname';
      exts.push([sgl, sgl + '-' + sub.join('-')]);
    }
  }
  const AL = data().aliases;
  if (region && AL.langRegion[raw + '-' + region]) {
    lang = AL.langRegion[raw + '-' + region];
    region = '';
  }
  let posix = false;
  const renamed = [];
  variants = variants.filter((v) => {
    const lv = AL.langVariant[raw + '-' + v];
    if (lv !== undefined) {
      lang = lv;
      return false;
    }
    const g = AL.variant[v];
    if (g === undefined || g === '-' + v) return true;
    if (g === '-u-va-posix') posix = true;
    else if (/^-[A-Z]{2}$/.test(g)) region = region || g.slice(1);
    else if (/^-[A-Z][a-z]{3}$/.test(g)) {
      if (script || region) return true;
      script = g.slice(1);
    } else if (g) renamed.push(g.slice(1));
    return false;
  });
  for (const v of renamed) if (!variants.includes(v)) variants.push(v);
  if (lang === raw && AL.lang[raw]) {
    const [l, ...rest] = AL.lang[raw].split('-');
    lang = l;
    for (const r of rest) {
      if (/^[A-Z][a-z]{3}$/.test(r)) script = script || r;
      else region = region || r;
    }
  }
  if (AL.script[script]) script = AL.script[script];
  if (AL.region[region]) {
    const by = AL.regionByLang[region];
    region = (by && by[raw]) || AL.region[region];
  }
  if (posix) {
    if (!kw) {
      kw = [];
      exts.push(['u', []]);
    }
    if (!kw.some((e) => e[0] === 'va')) kw.push(['va', 'posix']);
  }
  const ext = exts.map(([sgl, v]) => {
    if (sgl !== 'u') return [sgl, v];
    const k = kw.map(([key, type]) => {
      const u = AL.u[key === 'rg' ? 'sd' : key];
      const a = u && u[type];
      const t = a || type;
      return t && t !== 'true' ? key + '-' + t : key;
    });
    k.sort();
    return ['u', ['u', ...v, ...k].join('-')];
  });
  variants.sort();
  ext.sort((x, y) => (x[0] < y[0] ? -1 : 1));
  return [lang, script, region, ...variants].filter(Boolean).join('-') + ext.map((e) => '-' + e[1]).join('') + priv;
}

function canonicalizeLocaleList(locales) {
  if (locales === undefined) return [];
  const seen = [];
  const list = typeof locales === 'string' || locales instanceof Locale ? [locales] : toObject(locales);
  const len = typeof locales === 'string' || locales instanceof Locale ? 1 : Math.min(Number(list.length) || 0, 2 ** 32 - 1);
  for (let k = 0; k < len; k++) {
    if (!(k in list)) continue;
    const v = list[k];
    if (typeof v !== 'string' && (typeof v !== 'object' || v === null))
      throw new TypeError('Language ID should be string or object.');
    const tag = v instanceof Locale ? v.toString() : String(v);
    const c = canonicalizeTag(tag);
    if (!seen.includes(c)) seen.push(c);
  }
  return seen;
}

// The tag without its extensions, and its -u- keywords.
function splitExtensions(tag) {
  const m = /-u((?:-[a-z0-9]{2,8})+?)(?=-[a-z0-9]-|$)/.exec(tag);
  const base = tag.replace(/-[a-wyz0-9](?:-[a-z0-9]{2,8})+/g, '').replace(/-x(-[a-z0-9]{1,8})+$/, '');
  const kw = { __proto__: null };
  if (m) {
    const sub = m[1].slice(1).split('-');
    let k = 0;
    while (k < sub.length && sub[k].length >= 3) k++;
    while (k < sub.length) {
      const key = sub[k++];
      const type = [];
      while (k < sub.length && sub[k].length >= 3) type.push(sub[k++]);
      if (!(key in kw)) kw[key] = type.join('-') || 'true';
    }
  }
  return { base, kw };
}

// The English locale a tag falls back to, or undefined.
function lookupEn(base) {
  if (base === 'en' || base.startsWith('en-')) {
    if (base === 'en-US' || base.startsWith('en-US-')) return 'en-US';
    return 'en';
  }
  return undefined;
}

// ResolveLocale over the locales here (en, en-US): the locale and the
// -u- keywords of `keys` that it takes, checked by `check(key, value)`.
function resolveLocale(requested, keys, options, check) {
  let found, kw = { __proto__: null };
  for (const tag of requested) {
    const { base, kw: k } = splitExtensions(tag);
    const en = lookupEn(base);
    if (en) {
      found = en;
      kw = k;
      break;
    }
  }
  if (!found) found = DEFAULT_LOCALE;
  const out = { locale: found };
  let ext = '';
  for (const key of keys) {
    let v = kw[key];
    let fromTag = v !== undefined && check(key, v);
    if (!fromTag) v = undefined;
    const opt = options[key];
    if (opt !== undefined) {
      if (opt !== v) fromTag = false;
      if (check(key, opt)) v = opt;
    }
    if (fromTag) ext += '-' + key + (v === 'true' ? '' : '-' + v);
    out[key] = v;
  }
  if (ext) out.locale += '-u' + ext;
  return out;
}

function supportedLocales(requested, options, ctor) {
  if (options !== undefined) {
    options = toObject(options);
    getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', `Intl.${ctor}.supportedLocalesOf`);
  }
  return requested.filter((t) => lookupEn(splitExtensions(t).base) !== undefined);
}

// Ctor.supportedLocalesOf, defined on each constructor
function defineSupportedLocalesOf(Ctor) {
  Object.defineProperty(Ctor, 'supportedLocalesOf', {
    configurable: true, writable: true,
    value: function supportedLocalesOf(locales, options) {
      return supportedLocales(canonicalizeLocaleList(locales), options, Ctor.name);
    },
  });
}

// ── Exact decimals: m × 10^e, m a BigInt ≥ 0 ──

function normalize(d) {
  if (d.m === 0n) {
    d.e = 0;
    return d;
  }
  while (d.m % 10n === 0n) {
    d.m /= 10n;
    d.e++;
  }
  return d;
}

const NUMERIC = /^[+-]?(\d+\.?\d*|\.\d+)(e[+-]?\d+)?$/i;

// ToIntlMathematicalValue
function toDecimal(x) {
  if (x !== null && (typeof x === 'object' || typeof x === 'function')) x = toPrimitive(x, 'number');
  if (typeof x === 'symbol') throw new TypeError('Cannot convert a Symbol value to a number');
  if (typeof x === 'bigint') return normalize({ neg: x < 0n, m: x < 0n ? -x : x, e: 0 });
  if (typeof x === 'string') {
    const s = x.trim();
    if (s === '') return { neg: false, m: 0n, e: 0 };
    if (/^[+-]?Infinity$/.test(s)) return { neg: s[0] === '-', inf: true };
    if (/^0[xob]/i.test(s)) {
      try {
        return normalize({ neg: false, m: BigInt(s), e: 0 });
      } catch {
        return { nan: true };
      }
    }
    if (!NUMERIC.test(s)) return { nan: true };
    const n = Number(s);
    if (!Number.isFinite(n)) return { neg: n < 0, inf: true };
    const neg = s[0] === '-';
    const body = s.replace(/^[+-]/, '');
    const [mant, ex = '0'] = body.toLowerCase().split('e');
    const [ip, fp = ''] = mant.split('.');
    const digits = (ip + fp).replace(/^0+/, '') || '0';
    return normalize({ neg, m: BigInt(digits), e: Number(ex) - fp.length });
  }
  const n = Number(x);
  if (Number.isNaN(n)) return { nan: true };
  if (!Number.isFinite(n)) return { neg: n < 0, inf: true };
  const neg = n < 0 || Object.is(n, -0);
  if (n === 0) return { neg, m: 0n, e: 0 };
  const [mant, ex] = Math.abs(n).toExponential().split('e');
  const digits = mant.replace('.', '');
  return normalize({ neg, m: BigInt(digits), e: Number(ex) - (digits.length - 1) });
}

const isPrimitive = (v) => v === null || (typeof v !== 'object' && typeof v !== 'function');

function toPrimitive(o, hint) {
  const ex = o[Symbol.toPrimitive];
  if (ex !== undefined && ex !== null) {
    if (typeof ex !== 'function') throw new TypeError(`${String(ex)} is not a function`);
    const r = ex.call(o, hint);
    if (isPrimitive(r)) return r;
    throw new TypeError('Cannot convert object to primitive value');
  }
  for (const m of hint === 'string' ? ['toString', 'valueOf'] : ['valueOf', 'toString']) {
    const f = o[m];
    if (typeof f === 'function') {
      const r = f.call(o);
      if (isPrimitive(r)) return r;
    }
  }
  throw new TypeError('Cannot convert object to primitive value');
}

// ToNumber, with V8's messages
function toNumber(v) {
  if (!isPrimitive(v)) v = toPrimitive(v, 'number');
  if (typeof v === 'bigint') throw new TypeError('Cannot convert a BigInt value to a number');
  if (typeof v === 'symbol') throw new TypeError('Cannot convert a Symbol value to a number');
  return Number(v);
}

function magnitude(m, e) {
  return m === 0n ? 0 : m.toString().length - 1 + e;
}

function pow10(n) {
  return 10n ** BigInt(n);
}

// m × 10^e rounded to a multiple of inc × 10^u, by mode; [m, e]
function roundTo(m, e, u, inc, mode, neg) {
  if (e >= u && inc === 1n) return [m, e];
  const s = Math.min(e, u);
  const a = m * pow10(e - s);
  const unit = inc * pow10(u - s);
  let q = a / unit;
  const r = a % unit;
  if (r !== 0n) {
    const c = 2n * r === unit ? 0 : 2n * r > unit ? 1 : -1;
    let up;
    switch (mode) {
      case 'ceil': up = !neg; break;
      case 'floor': up = neg; break;
      case 'expand': up = true; break;
      case 'trunc': up = false; break;
      case 'halfCeil': up = c > 0 || (c === 0 && !neg); break;
      case 'halfFloor': up = c > 0 || (c === 0 && neg); break;
      case 'halfTrunc': up = c > 0; break;
      case 'halfEven': up = c > 0 || (c === 0 && q % 2n === 1n); break;
      default: up = c >= 0;
    }
    if (up) q += 1n;
  }
  return [q * inc, u];
}

// ToRawFixed / ToRawPrecision and the choice between them: the rounded
// value with the number of fraction digits to show.
function roundDecimal(o, m, e, neg) {
  const fixed = () => {
    const [rm, re] = roundTo(m, e, -o.maximumFractionDigits, BigInt(o.roundingIncrement), o.roundingMode, neg);
    let fd = o.maximumFractionDigits;
    const s = digitsOf(rm, re, fd).padStart(fd + 1, '0');
    while (fd > o.minimumFractionDigits && s[s.length - (o.maximumFractionDigits - fd) - 1] === '0') fd--;
    return { m: rm, e: re, fd, mag: -o.maximumFractionDigits };
  };
  const precision = () => {
    const p = o.maximumSignificantDigits;
    if (m === 0n) return { m: 0n, e: 0, fd: o.minimumSignificantDigits - 1, mag: 1 - p };
    const [rm, re] = roundTo(m, e, magnitude(m, e) - p + 1, 1n, o.roundingMode, neg);
    const nm = magnitude(rm, re);
    let fd = Math.max(0, p - 1 - nm);
    const minfd = Math.max(0, o.minimumSignificantDigits - 1 - nm);
    const s = digitsOf(rm, re, fd);
    let k = 0;
    while (fd > minfd && s[s.length - 1 - k] === '0') {
      fd--;
      k++;
    }
    return { m: rm, e: re, fd, mag: nm - p + 1 };
  };
  let r;
  if (o.roundingType === 'significantDigits') r = precision();
  else if (o.roundingType === 'fractionDigits') r = fixed();
  else {
    const s = precision(), f = fixed();
    if (o.roundingType === 'morePrecision') r = s.mag <= f.mag ? s : f;
    else r = s.mag <= f.mag ? f : s;
  }
  normalize(r);
  if (o.trailingZeroDisplay === 'stripIfInteger' && r.e >= 0) r.fd = 0;
  return r;
}

// The digits of m × 10^e with fd fraction digits (no point)
function digitsOf(m, e, fd) {
  if (e >= -fd) return (m * pow10(e + fd)).toString();
  return (m / pow10(-e - fd)).toString();
}

function splitDigits(r, minInt) {
  const s = digitsOf(r.m, r.e, r.fd).padStart(r.fd + 1, '0');
  const int = s.slice(0, s.length - r.fd).padStart(minInt, '0');
  return [int, s.slice(s.length - r.fd)];
}

// ── NumberFormat ──

const SANCTIONED = ['acre', 'bit', 'byte', 'celsius', 'centimeter', 'day', 'degree', 'fahrenheit', 'fluid-ounce',
  'foot', 'gallon', 'gigabit', 'gigabyte', 'gram', 'hectare', 'hour', 'inch', 'kilobit', 'kilobyte', 'kilogram',
  'kilometer', 'liter', 'megabit', 'megabyte', 'meter', 'microsecond', 'mile', 'mile-scandinavian', 'milliliter',
  'millimeter', 'millisecond', 'minute', 'month', 'nanosecond', 'ounce', 'percent', 'petabyte', 'pound', 'second',
  'stone', 'terabit', 'terabyte', 'week', 'yard', 'year'];

function isWellFormedUnit(u) {
  if (SANCTIONED.includes(u)) return true;
  const i = u.indexOf('-per-');
  return i > 0 && SANCTIONED.includes(u.slice(0, i)) && SANCTIONED.includes(u.slice(i + 5));
}

function checkNumberingSystem(nu) {
  return nu === 'latn' || nu in data().digits;
}

const INCREMENTS = [1, 2, 5, 10, 20, 25, 50, 100, 200, 250, 500, 1000, 2000, 2500, 5000];
const ROUNDING_MODES = ['ceil', 'floor', 'expand', 'trunc', 'halfCeil', 'halfFloor', 'halfExpand', 'halfTrunc', 'halfEven'];

// SetNumberFormatDigitOptions
function setDigitOptions(o, options, mnfdDefault, mxfdDefault, notation, ctor) {
  const mnid = getNumberOption(options, 'minimumIntegerDigits', 1, 21, 1);
  const mnfd = options.minimumFractionDigits;
  const mxfd = options.maximumFractionDigits;
  const mnsd = options.minimumSignificantDigits;
  const mxsd = options.maximumSignificantDigits;
  o.minimumIntegerDigits = mnid;
  const inc = getNumberOption(options, 'roundingIncrement', 1, 5000, 1);
  if (!INCREMENTS.includes(inc)) throw new RangeError('roundingIncrement value is out of range.');
  const roundingMode = getOption(options, 'roundingMode', 'string', ROUNDING_MODES, 'halfExpand', ctor);
  const roundingPriority = getOption(options, 'roundingPriority', 'string', ['auto', 'morePrecision', 'lessPrecision'], 'auto', ctor);
  const trailingZeroDisplay = getOption(options, 'trailingZeroDisplay', 'string', ['auto', 'stripIfInteger'], 'auto', ctor);
  if (inc !== 1) mxfdDefault = mnfdDefault;
  o.roundingIncrement = inc;
  o.roundingMode = roundingMode;
  o.trailingZeroDisplay = trailingZeroDisplay;
  const hasSd = mnsd !== undefined || mxsd !== undefined;
  const hasFd = mnfd !== undefined || mxfd !== undefined;
  let needSd = true, needFd = true;
  if (roundingPriority === 'auto') {
    needSd = hasSd;
    if (needSd || (!hasFd && notation === 'compact')) needFd = false;
  }
  if (needSd) {
    if (hasSd) {
      o.minimumSignificantDigits = defaultNumberOption(mnsd, 1, 21, 1, 'minimumSignificantDigits');
      o.maximumSignificantDigits = defaultNumberOption(mxsd, o.minimumSignificantDigits, 21, 21, 'maximumSignificantDigits');
    } else {
      o.minimumSignificantDigits = 1;
      o.maximumSignificantDigits = 21;
    }
  }
  if (needFd) {
    if (hasFd) {
      let a = defaultNumberOption(mnfd, 0, 100, undefined, 'minimumFractionDigits');
      let b = defaultNumberOption(mxfd, 0, 100, undefined, 'maximumFractionDigits');
      if (a === undefined) a = Math.min(mnfdDefault, b);
      else if (b === undefined) b = Math.max(mxfdDefault, a);
      else if (a > b) throw new RangeError('maximumFractionDigits value is out of range.');
      o.minimumFractionDigits = a;
      o.maximumFractionDigits = b;
    } else {
      o.minimumFractionDigits = mnfdDefault;
      o.maximumFractionDigits = mxfdDefault;
    }
  }
  if (!needSd && !needFd) {
    o.minimumFractionDigits = 0;
    o.maximumFractionDigits = 0;
    o.minimumSignificantDigits = 1;
    o.maximumSignificantDigits = 2;
    o.roundingType = 'morePrecision';
    o.roundingPriority = 'morePrecision';
  } else if (roundingPriority === 'auto') {
    o.roundingType = needSd ? 'significantDigits' : 'fractionDigits';
    o.roundingPriority = 'auto';
  } else {
    o.roundingType = roundingPriority;
    o.roundingPriority = roundingPriority;
  }
  if (inc !== 1) {
    if (o.roundingType !== 'fractionDigits')
      throw new TypeError('RoundingType is not fractionDigits');
    if (o.maximumFractionDigits !== o.minimumFractionDigits)
      throw new RangeError('maximumFractionDigits value is out of range.');
  }
}

const NF = Symbol('NumberFormat');
const COMPACT_LONG = ['thousand', 'million', 'billion', 'trillion'];
const COMPACT_SHORT = ['K', 'M', 'B', 'T'];
const NBSP = ' ';

function NumberFormat(locales, options) {
  if (!new.target) return new NumberFormat(locales, options);
  const nf = this;
  const requested = canonicalizeLocaleList(locales);
  options = toObject(options);
  const C = 'Intl.NumberFormat';
  const o = { __proto__: null };
  getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', C);
  let nu = getOption(options, 'numberingSystem', 'string', undefined, undefined, C);
  if (nu !== undefined && !/^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i.test(nu))
    throw new RangeError(`Invalid numberingSystem : ${nu}`);
  const r = resolveLocale(requested, ['nu'], { nu }, (k, v) => checkNumberingSystem(v));
  o.locale = r.locale;
  o.numberingSystem = r.nu || 'latn';
  const style = getOption(options, 'style', 'string', ['decimal', 'percent', 'currency', 'unit'], 'decimal', C);
  o.style = style;
  let currency = getOption(options, 'currency', 'string', undefined, undefined, C);
  if (currency !== undefined && !/^[A-Za-z]{3}$/.test(currency)) throw new RangeError(`Invalid currency code : ${currency}`);
  const currencyDisplay = getOption(options, 'currencyDisplay', 'string', ['code', 'symbol', 'narrowSymbol', 'name'], 'symbol', C);
  const currencySign = getOption(options, 'currencySign', 'string', ['standard', 'accounting'], 'standard', C);
  let unit = getOption(options, 'unit', 'string', undefined, undefined, C);
  if (unit !== undefined && !isWellFormedUnit(unit))
    throw new RangeError(`Invalid unit argument for Intl.NumberFormat() '${unit}'`);
  const unitDisplay = getOption(options, 'unitDisplay', 'string', ['short', 'narrow', 'long'], 'short', C);
  if (style === 'currency') {
    if (currency === undefined) throw new TypeError('Currency code is required with currency style.');
    currency = currency.toUpperCase();
    o.currency = currency;
    o.currencyDisplay = currencyDisplay;
    o.currencySign = currencySign;
    o.accounting = currencySign === 'accounting';
  }
  if (style === 'unit') {
    if (unit === undefined) throw new TypeError("Invalid unit argument for Intl.NumberFormat() ''");
    o.unit = unit;
    o.unitDisplay = unitDisplay;
  }
  const notation = getOption(options, 'notation', 'string', ['standard', 'scientific', 'engineering', 'compact'], 'standard', C);
  let mnfd = 0, mxfd = 3;
  if (style === 'currency') {
    const c = data().currencies[currency];
    mnfd = mxfd = c ? c[0] : 2;
  } else if (style === 'percent') {
    mxfd = 0;
  }
  const digits = { __proto__: null };
  setDigitOptions(digits, options, mnfd, mxfd, notation, C);
  const compactDisplay = getOption(options, 'compactDisplay', 'string', ['short', 'long'], 'short', C);
  const defaultGrouping = notation === 'compact' ? 'min2' : 'auto';
  let useGrouping = options.useGrouping;
  if (useGrouping === undefined) useGrouping = defaultGrouping;
  else if (useGrouping === true) useGrouping = 'always';
  else if (typeof useGrouping !== 'boolean' && typeof useGrouping !== 'string' && !Boolean(useGrouping)) useGrouping = false;
  else {
    const s = typeof useGrouping === 'string' ? useGrouping : String(Boolean(useGrouping));
    if (!Boolean(useGrouping)) useGrouping = false;
    else if (s === 'true' || s === 'false') useGrouping = defaultGrouping;
    else if (['min2', 'auto', 'always'].includes(s)) useGrouping = s;
    else throw new RangeError(`Value ${s} out of range for Intl.NumberFormat options property useGrouping`);
  }
  const signDisplay = getOption(options, 'signDisplay', 'string', ['auto', 'never', 'always', 'exceptZero', 'negative'], 'auto', C);
  o.minimumIntegerDigits = digits.minimumIntegerDigits;
  if (digits.minimumFractionDigits !== undefined && digits.roundingType !== 'significantDigits') {
    o.minimumFractionDigits = digits.minimumFractionDigits;
    o.maximumFractionDigits = digits.maximumFractionDigits;
  }
  if (digits.minimumSignificantDigits !== undefined && digits.roundingType !== 'fractionDigits') {
    o.minimumSignificantDigits = digits.minimumSignificantDigits;
    o.maximumSignificantDigits = digits.maximumSignificantDigits;
  }
  o.useGrouping = useGrouping;
  o.notation = notation;
  if (notation === 'compact') o.compactDisplay = compactDisplay;
  o.signDisplay = signDisplay;
  // V8 reads it back from ICU, which has no accounting form of "never"
  if (o.currencySign && signDisplay === 'never') o.currencySign = 'standard';
  o.roundingIncrement = digits.roundingIncrement;
  o.roundingMode = digits.roundingMode;
  o.roundingPriority = digits.roundingPriority;
  o.trailingZeroDisplay = digits.trailingZeroDisplay;
  Object.defineProperty(nf, NF, { value: { o, digits } });
}

// The state of a NumberFormat; the format getter and resolvedOptions go
// through V8's UnwrapNumberFormat, which names no receiver for an object.
function nfState(nf, method, unwrap) {
  const s = nf !== null && typeof nf === 'object' ? nf[NF] : undefined;
  if (s) return s;
  if (unwrap && !isPrimitive(nf)) throw new TypeError('Method UnwrapNumberFormat called on incompatible receiver undefined');
  throw new TypeError(`Method ${unwrap === 'get' ? 'get ' : ''}Intl.NumberFormat.prototype.${method} called on incompatible receiver ${describe(nf)}`);
}

function describe(v) {
  if (v === null) return 'null';
  if (typeof v === 'object' || typeof v === 'function') {
    const c = v.constructor;
    return '#<' + (c && c.name ? c.name : 'Object') + '>';
  }
  return typeof v === 'string' ? v : String(v);
}

// en's grouping: groups of three, from four digits ("min2": five)
function group(int, useGrouping) {
  if (useGrouping === false || int.length < (useGrouping === 'min2' ? 5 : 4)) return [int];
  const g = [];
  let i = int.length % 3 || 3;
  g.push(int.slice(0, i));
  for (; i < int.length; i += 3) g.push(int.slice(i, i + 3));
  return g;
}

// The symbols of the numbering systems that have their own in ICU (en
// falls back to root's); the others use latn's.
const L = (v) => ({ type: 'literal', value: v });
const NU_SYMBOLS = {
  arab: { group: '٬', decimal: '٫', exp: 'اس', minus: [L('\u061c'), { type: 'minusSign', value: '-' }],
    plus: [L('\u061c'), { type: 'plusSign', value: '+' }], percent: [{ type: 'percentSign', value: '٪' }, L('\u061c')] },
  arabext: { group: '٬', decimal: '٫', exp: '×۱۰^', minus: [L('\u200e'), { type: 'minusSign', value: '-' }, L('\u200e')],
    plus: [L('\u200e'), { type: 'plusSign', value: '+' }, L('\u200e')], percent: [{ type: 'percentSign', value: '٪' }] },
};
const LATN_SYMBOLS = { group: ',', decimal: '.', exp: 'E', minus: [{ type: 'minusSign', value: '-' }],
  plus: [{ type: 'plusSign', value: '+' }], percent: [{ type: 'percentSign', value: '%' }] };
const symbols = (nu) => NU_SYMBOLS[nu] || LATN_SYMBOLS;

function nuDigits(s, nu) {
  if (nu === 'latn') return s;
  const d = [...data().digits[nu]];
  return s.replace(/[0-9]/g, (c) => d[c]);
}

// The rounded number: the parts of its digits, its exponent (ICU's inner
// modifier) and its compact suffix (part of the middle one).
// { parts, inner, compact, zero, plural, key }
function numberParts(st, dec) {
  const o = st.o, dg = st.digits;
  const nu = o.numberingSystem;
  const none = { inner: [], compact: [], zero: false, plural: 'other' };
  if (dec.nan) return { parts: [{ type: 'nan', value: 'NaN' }], ...none, key: 'nan' };
  if (dec.inf) return { parts: [{ type: 'infinity', value: '∞' }], ...none, key: 'inf' };
  let { m, e } = dec;
  if (o.style === 'percent') e += 2;
  let exp = 0, compact = -1;
  const sci = o.notation === 'scientific' || o.notation === 'engineering';
  const chooseExp = (mg) => {
    if (sci) return o.notation === 'engineering' ? Math.floor(mg / 3) * 3 : mg;
    if (o.notation === 'compact') {
      if (mg < 3) return 0;
      return Math.min(Math.floor(mg / 3), 4) * 3;
    }
    return 0;
  };
  let r;
  if (o.notation === 'standard') {
    r = roundDecimal(dg, m, e, dec.neg);
  } else {
    exp = chooseExp(magnitude(m, e));
    r = roundDecimal(dg, m, e - exp, dec.neg);
    const again = chooseExp(magnitude(r.m, r.e) + exp);
    if (again !== exp && r.m !== 0n) {
      exp = again;
      r = roundDecimal(dg, m, e - exp, dec.neg);
    }
    if (o.notation === 'compact') compact = exp ? exp / 3 - 1 : -1;
  }
  const [int, frac] = splitDigits(r, dg.minimumIntegerDigits);
  const parts = [];
  const sy = symbols(nu);
  const groups = group(int, o.useGrouping);
  groups.forEach((g, i) => {
    if (i) parts.push({ type: 'group', value: sy.group });
    parts.push({ type: 'integer', value: nuDigits(g, nu) });
  });
  if (frac) {
    parts.push({ type: 'decimal', value: sy.decimal });
    parts.push({ type: 'fraction', value: nuDigits(frac, nu) });
  }
  const cp = [];
  if (compact >= 0) {
    // currencies have only the short patterns, but for their long names
    const long = o.compactDisplay === 'long' && !(o.style === 'currency' && o.currencyDisplay !== 'name');
    if (long) cp.push({ type: 'literal', value: ' ' }, { type: 'compact', value: COMPACT_LONG[compact] });
    else cp.push({ type: 'compact', value: COMPACT_SHORT[compact] });
  }
  const inner = [];
  if (sci) {
    inner.push({ type: 'exponentSeparator', value: sy.exp });
    if (exp < 0) inner.push(...sy.minus.map((q) => q.type === 'minusSign' ? { type: 'exponentMinusSign', value: '-' } : q));
    inner.push({ type: 'exponentInteger', value: nuDigits(String(Math.abs(exp)), nu) });
  }
  // en: "one" for exactly 1 with no fraction digits and no exponent
  const plural = int === '1' && !frac && exp === 0 ? 'one' : 'other';
  return { parts, inner, compact: cp, zero: r.m === 0n, plural, key: `${r.m}e${r.m === 0n ? 0 : r.e + exp}` };
}

function signOf(o, dec, zero) {
  if (dec.nan) return o.signDisplay === 'always' ? '+' : '';
  const neg = dec.neg;
  switch (o.signDisplay) {
    case 'never': return '';
    case 'always': return neg ? '-' : '+';
    case 'exceptZero': return zero ? '' : neg ? '-' : '+';
    case 'negative': return neg && !zero ? '-' : '';
    default: return neg ? '-' : '';
  }
}

function unitPattern(o, plural) {
  const D = data();
  const i = ['short', 'narrow', 'long'].indexOf(o.unitDisplay) * 2 + (plural === 'one' ? 0 : 1);
  const u = o.unit;
  if (D.units[u]) return D.units[u][i];
  if (D.perSpecial[u]) return D.perSpecial[u][i];
  const k = u.indexOf('-per-');
  const a = u.slice(0, k), b = u.slice(k + 5);
  return D.units[a][i] + D.per[b][(i / 2) | 0];
}

// A pattern "{0} km" around number parts: [prefix parts, suffix parts],
// spaces as literals and the rest as `type`.
function affixParts(text, type) {
  const out = [];
  const m = /^(\s*)(.*?)(\s*)$/su.exec(text);
  if (m[1]) out.push({ type: 'literal', value: m[1] });
  if (m[2]) out.push({ type, value: m[2] });
  if (m[3]) out.push({ type: 'literal', value: m[3] });
  return out;
}

function splitPattern(p, type) {
  const k = p.indexOf('{0}');
  return [affixParts(p.slice(0, k), type), affixParts(p.slice(k + 3), type)];
}

const cpLength = (parts) => [...text(parts)].length;

// The parts around the number, as ICU's modifiers: middle (sign, currency
// symbol or code, compact suffix, percent sign) and outer (unit, currency
// name). `approx` is where "~" goes in pre (-1: nowhere); a literal with
// `spacing` is the one ICU adds between a currency and a digit.
// A percent unit in short or narrow form is written as a percent sign,
// dropping any "per" unit, but in a range.
function modifiers(st, dec, np, inRange) {
  const o = st.o;
  const sign = signOf(o, dec, np.zero);
  const sy = symbols(o.numberingSystem);
  const signPart = sign ? (sign === '-' ? sy.minus : sy.plus) : [];
  const digitFirst = !dec.nan && !dec.inf;
  const compact = o.notation === 'compact';
  const percentUnit = o.style === 'unit' && o.unitDisplay !== 'long' && !compact &&
    (o.unit === 'percent' || (!inRange && o.unit.startsWith('percent-per-')));
  let pre = signPart, suf = np.compact, outPre = [], outSuf = [], approx = 0;
  if (o.style === 'currency' && o.currencyDisplay !== 'name') {
    const c = data().currencies[o.currency];
    let sym = o.currency;
    if (c && o.currencyDisplay === 'symbol') sym = c[1] || o.currency;
    else if (c && o.currencyDisplay === 'narrowSymbol') sym = c[2] || c[1] || o.currency;
    const cur = [{ type: 'currency', value: sym }];
    if (o.numberingSystem === 'arab' && !compact) {
      // root's arab pattern "#,##0.00 ¤", for accounting too
      suf = [{ type: 'literal', value: NBSP }, ...cur];
    } else {
      if (digitFirst && /[^\p{S}\p{Z}]$/u.test(sym)) cur.push({ type: 'literal', value: NBSP, spacing: true });
      if (o.accounting && sign === '-' && !compact) {
        pre = [{ type: 'literal', value: '(' }, ...cur];
        suf = [...np.compact, { type: 'literal', value: ')' }];
        approx = -1;
      } else {
        pre = [...signPart, ...cur];
      }
    }
  } else if (o.style === 'percent' && !compact) {
    suf = sy.percent;
  } else if (percentUnit) {
    suf = sy.percent.map((q) => q.type === 'percentSign' ? { type: 'unit', value: q.value } : q);
  }
  if (o.style === 'currency' && o.currencyDisplay === 'name') {
    const c = data().currencies[o.currency];
    const name = c ? (np.plural === 'one' ? c[3] : c[4] || c[3]) : o.currency;
    outSuf = [{ type: 'literal', value: ' ' }, { type: 'currency', value: name }];
  } else if (o.style === 'percent' && compact) {
    outSuf = [{ type: 'unit', value: '%' }];
  } else if (o.style === 'unit' && !percentUnit) {
    [outPre, outSuf] = splitPattern(unitPattern(o, np.plural), 'unit');
  }
  return { pre, suf, outPre, outSuf, approx };
}

const text = (parts) => parts.map((p) => p.value).join('');

// ICU's literals are the text between fields: adjacent ones are one part.
function joinLiterals(parts) {
  const out = [];
  for (const p of parts) {
    const q = out[out.length - 1];
    if (q && q.type === 'literal' && p.type === 'literal') out[out.length - 1] = { ...q, value: q.value + p.value };
    else out.push(p);
  }
  return out;
}

const plain = (parts) => parts.map((p) => ({ type: p.type, value: p.value }));

function formatToPartsImpl(st, x) {
  const dec = toDecimal(x);
  const np = numberParts(st, dec);
  const m = modifiers(st, dec, np, false);
  return plain(joinLiterals([...m.outPre, ...m.pre, ...np.parts, ...np.inner, ...m.suf, ...m.outSuf]));
}

// FormatNumericRange, as ICU's range formatter (collapse "auto"): values
// equal once rounded get "~"; the outer modifier (unit, currency name) is
// written once, in the plural of the range (en: always "other"); the middle
// one once when both are the same and it is more than one character;
// spaces around the dash when anything is repeated. Each part's source is
// V8's: the side whose span holds it, where ICU's spans miss the space it
// adds after a currency written once.
function formatRangeImpl(st, x, y) {
  if (x === undefined) throw new TypeError(`Invalid start : ${x}`);
  if (y === undefined) throw new TypeError(`Invalid end : ${y}`);
  const a = toDecimal(x), b = toDecimal(y);
  if (a.nan) throw new RangeError(`Invalid start : ${typeof x === 'bigint' ? x + 'n' : String(x)}`);
  if (b.nan) throw new RangeError(`Invalid end : ${typeof y === 'bigint' ? y + 'n' : String(y)}`);
  const na = numberParts(st, a), nb = numberParts(st, b);
  if (na.key === nb.key && a.neg === b.neg) {
    const m = modifiers(st, a, na, true);
    const pre = m.pre.slice();
    if (m.approx >= 0) pre.splice(m.approx, 0, { type: 'approximatelySign', value: '~' });
    const parts = joinLiterals([...m.outPre, ...pre, ...na.parts, ...na.inner, ...m.suf, ...m.outSuf]);
    return parts.map((p) => ({ type: p.type, value: p.value, source: 'shared' }));
  }
  const ma = modifiers(st, a, { ...na, plural: 'other' }, true);
  const mb = modifiers(st, b, { ...nb, plural: 'other' }, true);
  const noSpacing = (parts) => text(parts.filter((p) => !p.spacing));
  const midLen = [...noSpacing(ma.pre) + noSpacing(ma.suf)].length;
  const collapse = midLen > 1 && noSpacing(ma.pre) === noSpacing(mb.pre) && noSpacing(ma.suf) === noSpacing(mb.suf);
  const repeat = na.inner.length > 0 || (!collapse && midLen > 0);
  const head = [...ma.outPre, ...(collapse ? ma.pre : [])];
  const start = [...(collapse ? [] : ma.pre), ...na.parts, ...na.inner, ...(collapse ? [] : ma.suf)];
  const dash = [{ type: 'literal', value: repeat ? ' – ' : '–' }];
  const end = [...(collapse ? [] : mb.pre), ...nb.parts, ...nb.inner, ...(collapse ? [] : mb.suf)];
  const tail = [...(collapse ? ma.suf : []), ...ma.outSuf];
  const shift = collapse ? cpLength(ma.pre.filter((p) => p.spacing)) : 0;
  const len = (parts) => text(parts).length;
  const s0 = len(head) - shift, e0 = s0 + len(start);
  const s1 = e0 + len(dash), e1 = s1 + len(end);
  let at = 0;
  return joinLiterals([...head, ...start, ...dash, ...end, ...tail]).map((p) => {
    const from = at;
    at += p.value.length;
    const source = s0 <= from && at <= e0 ? 'startRange' : s1 <= from && at <= e1 ? 'endRange' : 'shared';
    return { type: p.type, value: p.value, source };
  });
}

const BOUND_FORMAT = Symbol('boundFormat');

Object.defineProperties(NumberFormat.prototype, {
  resolvedOptions: {
    configurable: true, writable: true,
    value: function resolvedOptions() {
      const r = { ...nfState(this, 'resolvedOptions', true).o };
      delete r.accounting;
      return r;
    },
  },
  formatToParts: {
    configurable: true, writable: true,
    value: function formatToParts(x) {
      return formatToPartsImpl(nfState(this, 'formatToParts'), x);
    },
  },
  format: {
    configurable: true,
    get() {
      const st = nfState(this, 'format', 'get');
      if (!st[BOUND_FORMAT]) {
        const f = (x) => text(formatToPartsImpl(st, x));
        Object.defineProperty(f, 'name', { value: '' });
        st[BOUND_FORMAT] = f;
      }
      return st[BOUND_FORMAT];
    },
  },
  formatRange: {
    configurable: true, writable: true,
    value: function formatRange(x, y) {
      return text(formatRangeImpl(nfState(this, 'formatRange'), x, y));
    },
  },
  formatRangeToParts: {
    configurable: true, writable: true,
    value: function formatRangeToParts(x, y) {
      return formatRangeImpl(nfState(this, 'formatRangeToParts'), x, y);
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: 'Intl.NumberFormat' },
});
defineSupportedLocalesOf(NumberFormat);

// ── PluralRules ──

const PR = Symbol('PluralRules');

function PluralRules(locales, options) {
  if (!new.target) throw new TypeError("Constructor Intl.PluralRules requires 'new'");
  const requested = canonicalizeLocaleList(locales);
  options = toObject(options);
  const C = 'Intl.PluralRules';
  getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', C);
  const type = getOption(options, 'type', 'string', ['cardinal', 'ordinal'], 'cardinal', C);
  const digits = { __proto__: null };
  setDigitOptions(digits, options, 0, 3, 'standard', C);
  const r = resolveLocale(requested, [], {}, () => false);
  const o = { locale: r.locale, type, minimumIntegerDigits: digits.minimumIntegerDigits };
  if (digits.minimumFractionDigits !== undefined && digits.roundingType !== 'significantDigits') {
    o.minimumFractionDigits = digits.minimumFractionDigits;
    o.maximumFractionDigits = digits.maximumFractionDigits;
  }
  if (digits.minimumSignificantDigits !== undefined && digits.roundingType !== 'fractionDigits') {
    o.minimumSignificantDigits = digits.minimumSignificantDigits;
    o.maximumSignificantDigits = digits.maximumSignificantDigits;
  }
  o.pluralCategories = type === 'ordinal' ? ['few', 'one', 'two', 'other'] : ['one', 'other'];
  o.roundingIncrement = digits.roundingIncrement;
  o.roundingMode = digits.roundingMode;
  o.roundingPriority = digits.roundingPriority;
  o.trailingZeroDisplay = digits.trailingZeroDisplay;
  Object.defineProperty(this, PR, { value: { o, digits } });
}

function prState(p, method) {
  const s = p !== null && typeof p === 'object' ? p[PR] : undefined;
  if (!s) throw new TypeError(`Method Intl.PluralRules.prototype.${method} called on incompatible receiver ${describe(p)}`);
  return s;
}

function pluralOf(st, n) {
  const dec = toDecimal(toNumber(n));
  if (dec.nan || dec.inf) return 'other';
  const r = roundDecimal(st.digits, dec.m, dec.e, dec.neg);
  const [int, frac] = splitDigits(r, 1);
  if (st.o.type === 'cardinal') return int.replace(/^0+(?=.)/, '') === '1' && !frac ? 'one' : 'other';
  if (/[1-9]/.test(frac)) return 'other';
  const n10 = Number(int.slice(-1)), n100 = Number(int.slice(-2));
  if (n10 === 1 && n100 !== 11) return 'one';
  if (n10 === 2 && n100 !== 12) return 'two';
  if (n10 === 3 && n100 !== 13) return 'few';
  return 'other';
}

Object.defineProperties(PluralRules.prototype, {
  resolvedOptions: {
    configurable: true, writable: true,
    value: function resolvedOptions() {
      const o = prState(this, 'resolvedOptions').o;
      return { ...o, pluralCategories: o.pluralCategories.slice() };
    },
  },
  select: {
    configurable: true, writable: true,
    value: function select(n) { return pluralOf(prState(this, 'select'), n); },
  },
  selectRange: {
    configurable: true, writable: true,
    value: function selectRange(x, y) {
      prState(this, 'selectRange');
      if (x === undefined) throw new TypeError('Invalid startRange : undefined');
      if (y === undefined) throw new TypeError('Invalid endRange : undefined');
      const a = toNumber(x), b = toNumber(y);
      if (Number.isNaN(a)) throw new RangeError('Invalid startRange : NaN');
      if (Number.isNaN(b)) throw new RangeError('Invalid endRange : NaN');
      return 'other';
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: 'Intl.PluralRules' },
});
defineSupportedLocalesOf(PluralRules);

// ── Locale (internal_intl_locale.js, set at the end) ──

let Locale = function Locale() {};

// ── The Intl object ──

function supportedValuesOf(key) {
  key = `${key}`;
  const D = data();
  switch (key) {
    case 'calendar': case 'collation': case 'currency': case 'timeZone': return D.values[key].slice();
    case 'numberingSystem': return [...Object.keys(D.digits), 'latn'].sort();
    case 'unit': return SANCTIONED.slice();
    default: throw new RangeError(`Invalid key : ${key}`);
  }
}

function getCanonicalLocales(locales) {
  return canonicalizeLocaleList(locales);
}

const Intl = {};
for (const [k, v] of Object.entries({ getCanonicalLocales, supportedValuesOf })) {
  Object.defineProperty(Intl, k, { value: v, writable: true, configurable: true });
}
for (const f of [NumberFormat, PluralRules]) Object.defineProperty(f, 'length', { value: 0 });

module.exports = {
  Intl, NumberFormat, PluralRules, Locale, canonicalizeLocaleList, canonicalizeTag, defineSupportedLocalesOf,
  resolveLocale, getOption, getNumberOption, toObject, toDecimal, toNumber, describe, data, checkNumberingSystem,
  DEFAULT_LOCALE,
};

// The constructors in other files use the helpers above.
const { DateTimeFormat, dateToLocale, defaultZoneName, localOffset } = require('internal/intl_dtf');
Object.assign(module.exports, { DateTimeFormat, dateToLocale, defaultZoneName, localOffset });
const { Collator, localeCompare } = require('internal/intl_collator');
Object.assign(module.exports, { Collator, localeCompare });
const { Segmenter } = require('internal/intl_segmenter');
const { ListFormat } = require('internal/intl_listformat');
const { RelativeTimeFormat } = require('internal/intl_rtf');
Object.assign(module.exports, { Segmenter, ListFormat, RelativeTimeFormat });
Locale = require('internal/intl_locale').Locale;
module.exports.Locale = Locale;
for (const [k, v] of Object.entries({ Collator, DateTimeFormat, ListFormat, Locale, NumberFormat, PluralRules, RelativeTimeFormat, Segmenter })) {
  Object.defineProperty(Intl, k, { value: v, writable: true, configurable: true });
  Object.defineProperty(v, 'prototype', { writable: false, enumerable: false, configurable: false });
  Object.defineProperty(v.prototype, 'constructor', { value: v, writable: true, configurable: true });
}
Object.defineProperty(Intl, Symbol.toStringTag, { value: 'Intl', configurable: true });
