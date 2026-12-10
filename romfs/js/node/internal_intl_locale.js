// Intl.Locale for nxsh's node: tags, their parts and -u- keywords,
// maximize() and minimize() with CLDR's likely subtags, and the facts of a
// locale (calendars, week, hour cycles, ...) as Node 22's ICU gives them.
// The data is in internal_intl_locale_data.js, made by tools/intl_locale.js.
'use strict';

const { canonicalizeTag, getOption, describe } = require('internal/intl');

let D;
function data() {
  if (D) return D;
  const d = require('internal/intl_locale_data');
  const likely = new Map();
  for (const g of d.likely.groups.split(';')) {
    const [sr, langs] = g.split(':');
    const [s, r] = sr.split('_');
    for (const l of langs.split(',')) likely.set(l, [l, s, r]);
  }
  for (const e of d.likely.other.split(',')) {
    const [from, to] = e.split('=');
    likely.set(from, to.split('_'));
  }
  const regions = new Map();
  for (const e of d.regions.split(';')) {
    const [r, ca, week, hc] = e.split(':');
    regions.set(r, [Number(ca), Number(week), Number(hc)]);
  }
  const zones = new Map();
  for (const e of d.zones.split(';')) {
    const [r, z] = e.split(':');
    zones.set(r, z.split(' '));
  }
  const languages = new Map();
  for (const e of d.languages.split(';')) {
    const [l, co, nu, hc, ex] = e.split(':');
    // by region or script: n numbering system, h hour cycle, c collations
    const ex_ = { n: new Map(), h: new Map(), c: new Map() };
    for (const x of ex ? ex.split(',') : []) {
      const [k, kind, v] = x.split('.');
      ex_[kind].set(k, kind === 'h' ? Number(v) : v.replace(/\+/g, ' '));
    }
    languages.set(l, { co, nu, hc: hc === '' ? -1 : Number(hc), nuR: ex_.n, hcR: ex_.h, coS: ex_.c });
  }
  const rtl = new Set(d.rtl.match(/..../g));
  return (D = { d, likely, regions, zones, languages, rtl });
}

// ── Tags ──

// The parts of a canonical tag
function parse(tag) {
  const p = tag.split('-');
  let i = 1;
  const o = { language: p[0], script: '', region: '', variants: [], rest: '', kw: new Map(), attrs: [] };
  if (i < p.length && /^[A-Z][a-z]{3}$/.test(p[i])) o.script = p[i++];
  if (i < p.length && /^([A-Z]{2}|[0-9]{3})$/.test(p[i])) o.region = p[i++];
  while (i < p.length && p[i].length > 1) o.variants.push(p[i++]);
  o.rest = p.slice(i).join('-');
  for (let k = i; k < p.length; k++) {
    if (p[k] === 'x') break;
    if (p[k] !== 'u') continue;
    k++;
    while (k < p.length && p[k].length >= 3) o.attrs.push(p[k++]);
    while (k < p.length && p[k].length === 2) {
      const key = p[k++], type = [];
      while (k < p.length && p[k].length >= 3) type.push(p[k++]);
      o.kw.set(key, type.join('-'));
    }
    break;
  }
  return o;
}

const baseOf = (o) => [o.language, o.script, o.region, ...o.variants].filter(Boolean).join('-');

// The tag with its -u- keywords set as in kw (a Map), canonical
function withKeywords(tag, kw) {
  const o = parse(tag);
  const p = o.rest ? o.rest.split('-') : [];
  const out = [];
  let k = 0;
  while (k < p.length && p[k] !== 'u' && p[k] !== 'x') {
    out.push(p[k++]);
    while (k < p.length && p[k].length > 1) out.push(p[k++]);
  }
  if (k < p.length && p[k] === 'u') {
    k++;
    while (k < p.length && p[k].length > 1) k++;
  }
  const rest = p.slice(k);
  const u = [...o.attrs];
  for (const [key, type] of kw) u.push(key, ...(type ? [type] : []));
  const ext = [...out, ...(u.length ? ['u', ...u] : []), ...rest];
  return canonicalizeTag([baseOf(o), ...ext].join('-'));
}

// ── Likely subtags ──

// [language, script, region] by CLDR's likely subtags, or undefined
function likely(language, script, region) {
  const { likely: L } = data();
  if (language === 'und') language = '';
  if (script === 'Zzzz') script = '';
  if (region === 'ZZ') region = '';
  if (language && script && region) return [language, script, region];
  const l = language || 'und';
  let m;
  if (script && region) m = L.get(`${l}_${script}_${region}`);
  if (!m && script) m = L.get(`${l}_${script}`);
  if (!m && region) m = L.get(`${l}_${region}`);
  if (!m) m = L.get(l);
  if (!m) return undefined;
  return [language || m[0], script || m[1], region || m[2]];
}

// The length of ICU's base name for these parts (V8 keeps the locale as it
// was when maximize() or minimize() leaves it as long)
const icuLength = (l, s, r, v) => (l === 'und' ? 0 : l.length) + (s ? 5 : 0) + (r ? r.length + 1 : 0) + v.reduce((n, x) => n + x.length + 1, 0) + (v.length && !r ? 1 : 0);

function replaceBase(tag, o, l, s, r) {
  // (ICU writes -u-va-posix as a variant)
  const v = o.kw.get('va') === 'posix' ? [...o.variants, 'posix'] : o.variants;
  if (icuLength(o.language, o.script, o.region, v) === icuLength(l, s, r, v)) return tag;
  return [l, s, r, ...o.variants, ...(o.rest ? [o.rest] : [])].filter(Boolean).join('-');
}

function maximize(tag) {
  const o = parse(tag);
  const m = likely(o.language, o.script, o.region);
  return m ? replaceBase(tag, o, m[0], m[1], m[2]) : tag;
}

function minimize(tag) {
  const o = parse(tag);
  const m = likely(o.language, o.script, o.region);
  if (!m) return tag;
  const same = (x) => x && x[0] === m[0] && x[1] === m[1] && x[2] === m[2];
  let r;
  if (same(likely(m[0], '', ''))) r = [m[0], '', ''];
  else if (same(likely(m[0], '', m[2]))) r = [m[0], '', m[2]];
  else if (same(likely(m[0], m[1], ''))) r = [m[0], m[1], ''];
  else r = m;
  return replaceBase(tag, o, r[0], r[1], r[2]);
}

// ── Intl.Locale ──

const C = 'Intl.Locale';
const STATE = new WeakMap();
const isLocale = (v) => v !== null && typeof v === 'object' && STATE.has(v);
const bad = () => new RangeError('Incorrect locale information provided');
const TYPE = /^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i;

function Locale(tag, options) {
  if (!new.target) throw new TypeError("Constructor Intl.Locale requires 'new'");
  if (typeof tag !== 'string' && (typeof tag !== 'object' || tag === null))
    throw new TypeError("First argument to Intl.Locale constructor can't be empty or missing");
  tag = isLocale(tag) ? STATE.get(tag).tag : `${tag}`;
  if (options === undefined) options = { __proto__: null };
  else if (options === null) throw new TypeError('Intl.Locale called on null or undefined');
  else options = Object(options);
  if (tag.length === 0) throw new RangeError("First argument to Intl.Locale constructor can't be empty or missing");
  try {
    tag = canonicalizeTag(tag);
  } catch {
    throw bad();
  }
  // ApplyOptionsToTag
  const language = getOption(options, 'language', 'string', undefined, undefined, 'locale');
  if (language !== undefined && !/^([a-z]{2,3}|[a-z]{5,8})$/i.test(language)) throw bad();
  const script = getOption(options, 'script', 'string', undefined, undefined, 'locale');
  if (script !== undefined && !/^[a-z]{4}$/i.test(script)) throw bad();
  const region = getOption(options, 'region', 'string', undefined, undefined, 'locale');
  if (region !== undefined && !/^([a-z]{2}|[0-9]{3})$/i.test(region)) throw bad();
  if (language !== undefined || script !== undefined || region !== undefined) {
    const o = parse(tag);
    if (language !== undefined) o.language = language;
    if (script !== undefined) o.script = script;
    if (region !== undefined) o.region = region;
    tag = canonicalizeTag([baseOf(o), ...(o.rest ? [o.rest] : [])].join('-'));
  }
  // ApplyUnicodeExtensionToTag
  const set = new Map();
  const ca = getOption(options, 'calendar', 'string', undefined, undefined, 'locale');
  if (ca !== undefined && !TYPE.test(ca)) throw bad();
  const co = getOption(options, 'collation', 'string', undefined, undefined, 'locale');
  if (co !== undefined && !TYPE.test(co)) throw bad();
  const hc = getOption(options, 'hourCycle', 'string', ['h11', 'h12', 'h23', 'h24'], undefined, 'locale');
  const kf = getOption(options, 'caseFirst', 'string', ['upper', 'lower', 'false'], undefined, 'locale');
  const kn = getOption(options, 'numeric', 'boolean', undefined, undefined, 'locale');
  const nu = getOption(options, 'numberingSystem', 'string', undefined, undefined, 'locale');
  if (nu !== undefined && !TYPE.test(nu)) throw bad();
  for (const [k, v] of [['ca', ca], ['co', co], ['hc', hc], ['kf', kf], ['kn', kn === undefined ? undefined : String(kn)], ['nu', nu]])
    if (v !== undefined) set.set(k, v.toLowerCase());
  if (set.size) {
    const kw = parse(tag).kw;
    for (const [k, v] of set) kw.set(k, v);
    tag = withKeywords(tag, kw);
  }
  STATE.set(this, { tag, parts: parse(tag) });
}

function state(v, method, getter) {
  const s = isLocale(v) ? STATE.get(v) : undefined;
  if (s) return s;
  throw new TypeError(`Method ${C}.prototype.${method} called on incompatible receiver ${describe(v)}`);
}

// The region a locale's facts come from: its own, its -u-rg-, its likely one
function factsRegion(p, rg) {
  if (rg) {
    const v = p.kw.get('rg');
    if (v && /^([a-z]{2}|[0-9]{3})zzzz$/.test(v)) return v.slice(0, -4).toUpperCase();
  }
  if (p.region) return p.region;
  const m = likely(p.language, p.script, '');
  return (m && m[2]) || '001';
}

function regionFacts(r) {
  const { d, regions } = data();
  return regions.get(r) || d.world;
}

const HC = ['h11', 'h12', 'h23', 'h24'];
const DAYS = ['mon', 'tue', 'wed', 'thu', 'fri', 'sat', 'sun'];

// The language a locale's facts come from: its own, or its likely one
function factsLanguage(p) {
  if (p.language !== 'und') return p.language;
  const m = likely(p.language, p.script, p.region);
  return m ? m[0] : 'und';
}

function hourCycle(p) {
  const { languages } = data();
  const lang = languages.get(factsLanguage(p));
  // (ICU's time data looks past an unknown region, ZZ, when the language is und)
  // (and at -u-rg- unless the language is und)
  const r = factsRegion(p.region === 'ZZ' && p.language === 'und' ? { ...p, region: '' } : p, p.language !== 'und');
  if (lang) {
    if (!p.region && lang.hc >= 0) return HC[lang.hc];
    if (lang.hcR.has(r)) return HC[lang.hcR.get(r)];
  }
  return HC[regionFacts(r)[2]];
}

// A script other than the language's own makes ICU fall back to its root
// data, unless the language has data for that script
const otherScript = (p) => {
  if (!p.script) return false;
  const m = likely(p.language, '', '');
  return !m || m[1] !== p.script;
};

function numberingSystem(p) {
  const lang = data().languages.get(p.language);
  if (!lang) return 'latn';
  if (p.script && lang.nuR.has(p.script)) return lang.nuR.get(p.script);
  if (otherScript(p)) return 'latn';
  if (p.region && lang.nuR.has(p.region)) return lang.nuR.get(p.region);
  return lang.nu || 'latn';
}

const keyword = (p, k) => (p.kw.has(k) ? p.kw.get(k) || 'true' : undefined);

const getters = {
  language: (p) => (p.language === 'und' ? undefined : p.language),
  script: (p) => p.script || undefined,
  region: (p) => p.region || undefined,
  baseName: (p) => baseOf(p),
  calendar: (p) => keyword(p, 'ca'),
  caseFirst: (p) => p.kw.get('kf'),
  collation: (p) => keyword(p, 'co'),
  hourCycle: (p) => keyword(p, 'hc'),
  numeric: (p) => p.kw.has('kn') && (p.kw.get('kn') === '' || p.kw.get('kn') === 'true'),
  numberingSystem: (p) => keyword(p, 'nu'),
  calendars: (p) => {
    if (p.kw.has('ca')) return [p.kw.get('ca') || 'yes'];
    const { d } = data();
    return d.calendars[regionFacts(factsRegion(p, true))[0]].split(' ');
  },
  collations: (p) => {
    if (p.kw.has('co')) return [p.kw.get('co') || 'yes'];
    const { d, languages } = data();
    const lang = languages.get(p.language);
    if (lang && p.script && lang.coS.has(p.script)) return lang.coS.get(p.script).split(' ');
    return ((lang && !otherScript(p) && lang.co) || d.collations).split(' ');
  },
  hourCycles: (p) => [p.kw.has('hc') ? p.kw.get('hc') || 'yes' : hourCycle(p)],
  numberingSystems: (p) => [p.kw.has('nu') ? p.kw.get('nu') : numberingSystem(p)],
  textInfo: (p) => {
    const m = likely(p.language, p.script, p.region);
    const s = p.script || (m && m[1]);
    return { direction: s && data().rtl.has(s) ? 'rtl' : 'ltr' };
  },
  timeZones: (p) => {
    if (!p.region) return undefined;
    const z = data().zones.get(p.region);
    return z ? z.slice() : [];
  },
  weekInfo: (p) => {
    const { d } = data();
    const w = d.weeks[regionFacts(factsRegion(p, true))[1]];
    const fw = DAYS.indexOf(p.kw.get('fw'));
    return { firstDay: fw >= 0 ? fw + 1 : w.firstDay, weekend: w.weekend.slice(), minimalDays: w.minimalDays };
  },
};

Object.defineProperties(Locale.prototype, {
  toString: {
    configurable: true, writable: true,
    value: function toString() { return state(this, 'toString').tag; },
  },
  maximize: {
    configurable: true, writable: true,
    value: function maximize_() { return new Locale(maximize(state(this, 'maximize').tag)); },
  },
  minimize: {
    configurable: true, writable: true,
    value: function minimize_() { return new Locale(minimize(state(this, 'minimize').tag)); },
  },
  [Symbol.toStringTag]: { configurable: true, value: C },
});
Object.defineProperty(Locale.prototype.maximize, 'name', { value: 'maximize' });
Object.defineProperty(Locale.prototype.minimize, 'name', { value: 'minimize' });
for (const [name, f] of Object.entries(getters)) {
  const get = {
    [name]() { return f(state(this, name, true).parts); },
  }[name];
  Object.defineProperty(get, 'name', { value: `get ${name}` });
  Object.defineProperty(Locale.prototype, name, { configurable: true, get });
}
Object.defineProperty(Locale, 'length', { value: 1 });

module.exports = { Locale, isLocale, maximize, minimize };
