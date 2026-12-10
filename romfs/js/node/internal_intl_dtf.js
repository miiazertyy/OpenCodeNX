// Intl.DateTimeFormat for nxsh's node, in English and the gregorian
// calendar: what Node 22 (ICU) prints for "en" and "en-US". The patterns,
// names and range patterns are in internal_intl_dtf_data.js and the time
// zones in internal_intl_tz_data.js, both read from Node's ICU by tools/.
'use strict';

const {
  canonicalizeLocaleList, resolveLocale, getOption, getNumberOption, toNumber, describe, defineSupportedLocalesOf,
  checkNumberingSystem, data,
} = require('internal/intl');

const nx = internal.nx;
let D_, Z_;
const D = () => D_ || (D_ = require('internal/intl_dtf_data'));
const Z = () => Z_ || (Z_ = require('internal/intl_tz_data'));

// ── Numbers in the data: base 32, the last digit from T32, the others from C32 ──

const T32 = '0123456789abcdefghijklmnopqrstuv', C32 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ!#$%&*';
const DIGIT = new Int16Array(128).fill(-1);
for (let i = 0; i < 32; i++) {
  DIGIT[T32.charCodeAt(i)] = i;
  DIGIT[C32.charCodeAt(i)] = 32 + i;
}
function reader(s) {
  let i = 0;
  return {
    more: () => i < s.length,
    int() {
      let n = 0;
      for (;;) {
        const v = DIGIT[s.charCodeAt(i++)];
        if (v < 32) return n * 32 + v;
        n = n * 32 + v - 32;
      }
    },
  };
}
const unzz = (n) => (n % 2 ? -(n + 1) / 2 : n / 2);
const tdelta = (v) => (v % 2 === 0 ? unzz(v / 2) * 60 : unzz((v - 1) / 2));   // whole minutes or seconds

// ── The calendar: proleptic gregorian, as V8 sets ICU's ──

function civil(days) {   // days since 1970-01-01: [year, month 0-11, day]
  const z = days + 719468;
  const era = Math.floor(z / 146097);
  const doe = z - era * 146097;
  const yoe = Math.floor((doe - Math.floor(doe / 1460) + Math.floor(doe / 36524) - Math.floor(doe / 146096)) / 365);
  const doy = doe - (365 * yoe + Math.floor(yoe / 4) - Math.floor(yoe / 100));
  const mp = Math.floor((5 * doy + 2) / 153);
  const d = doy - Math.floor((153 * mp + 2) / 5) + 1;
  const m = mp < 10 ? mp + 3 : mp - 9;
  return [yoe + era * 400 + (m <= 2 ? 1 : 0), m - 1, d];
}
function daysFrom(y, m, d) {   // m 1-12
  if (m <= 2) y--;
  const era = Math.floor(y / 400);
  const yoe = y - era * 400;
  const doy = Math.floor((153 * (m + (m > 2 ? -3 : 9)) + 2) / 5) + d - 1;
  return era * 146097 + yoe * 365 + Math.floor(yoe / 4) - Math.floor(yoe / 100) + doy - 719468;
}
const DAY = 86400;
const yearOf = (t) => civil(Math.floor(t / DAY))[0];

// ── Time zones ──

// A zone's rule for the future, as a TZif file's footer: "std offset [dst [offset] [,start[/time],end[/time]]]"
function parseRule(s) {
  const m = /^(<[^>]*>|[A-Za-z]+)([+-]?[\d:]+)(?:(<[^>]*>|[A-Za-z]+)([+-]?[\d:]+)?(?:,([^,/]+)(?:\/([+-]?[\d:]+))?,([^,/]+)(?:\/([+-]?[\d:]+))?)?)?$/.exec(s);
  const secs = (t) => {
    const neg = t[0] === '-';
    const p = t.replace(/^[+-]/, '').split(':').map(Number);
    const v = p[0] * 3600 + (p[1] || 0) * 60 + (p[2] || 0);
    return neg ? -v : v;
  };
  const std = -secs(m[2]);
  if (!m[3]) return { std };
  const date = (d) => {
    if (d[0] === 'M') {
      const [mo, w, wd] = d.slice(1).split('.').map(Number);
      return { kind: 'M', mo, w, wd };
    }
    return d[0] === 'J' ? { kind: 'J', n: +d.slice(1) } : { kind: 'n', n: +d };
  };
  return {
    std, dst: m[4] ? -secs(m[4]) : std + 3600,
    start: date(m[5]), startTime: m[6] ? secs(m[6]) : 7200, end: date(m[7]), endTime: m[8] ? secs(m[8]) : 7200,
  };
}
function ruleDay(r, y) {
  const jan1 = daysFrom(y, 1, 1);
  if (r.kind === 'J') return jan1 + r.n - 1 + ((y % 4 === 0 && y % 100 !== 0) || y % 400 === 0 ? (r.n >= 60 ? 1 : 0) : 0);
  if (r.kind === 'n') return jan1 + r.n;
  const first = daysFrom(y, r.mo, 1);
  let d = first + ((r.wd - (((first + 4) % 7) + 7) % 7 + 7) % 7) + (r.w - 1) * 7;
  if (r.w === 5) {
    const next = r.mo === 12 ? daysFrom(y + 1, 1, 1) : daysFrom(y, r.mo + 1, 1);
    while (d >= next) d -= 7;
  }
  return d;
}
function yearTransitions(r, y) {   // [[time, offset after], ...] in order
  const s = ruleDay(r.start, y) * DAY + r.startTime - r.std;
  const e = ruleDay(r.end, y) * DAY + r.endTime - r.dst;
  return s < e ? [[s, r.dst], [e, r.std]] : [[e, r.std], [s, r.dst]];
}
function ruleOffset(r, t) {
  if (r.dst === undefined) return r.std;
  const y = yearOf(t);
  let off = r.std;
  for (let yy = y - 1; yy <= y + 1; yy++) for (const [tt, o] of yearTransitions(r, yy)) if (tt <= t) off = o;
  return off;
}

let tuples_, strings_;
function tuple(i) {   // a zone's four names: short, long, short generic, long generic ('': the GMT format)
  if (!tuples_) {
    tuples_ = Z().tuples.split(',');
    strings_ = Z().strings.split('|');
  }
  let t = tuples_[i];
  if (typeof t === 'string') {
    const r = reader(t);
    t = tuples_[i] = [strings_[r.int()], strings_[r.int()], strings_[r.int()], strings_[r.int()]];
  }
  return t;
}

// A zone: its offsets over time (each change up to where the rule gives
// them), and its names (each change up to where they follow the model of
// namesAt).
const zones = new Map();
function zoneData(id) {
  let z = zones.get(id);
  if (z) return z;
  const f = Z().zones[id].split(';');
  const offs = [];
  for (const r = reader(f[1]); r.more();) offs.push(unzz(r.int()));
  const local = [];
  for (const r = reader(f[3]); r.more();) local.push(tuple(r.int()));
  const oT = [], oV = [], nT = [], nV = [];
  let t = 0;
  for (const r = reader(f[5]); r.more();) {
    t += tdelta(r.int());
    const v = r.int(), a = Math.floor(v / (local.length + 1)), b = v % (local.length + 1);
    if (a) oT.push(t), oV.push(offs[a - 1]);
    if (b) nT.push(t), nV.push(local[b - 1]);
  }
  const first = offs[reader(f[2]).int()];
  const tr = reader(f[7]), fr = reader(f[9]);
  z = {
    id, rule: parseRule(f[0]), first, oT, oV, nT, nV, firstName: local[reader(f[4]).int()],
    lastKept: oT.length ? oT[oT.length - 1] : -Infinity, lastOff: oV.length ? oV[oV.length - 1] : first,
    cutRule: f[6] ? (oT.length ? oT[oT.length - 1] : 0) + tdelta(reader(f[6]).int()) : undefined,
    std: tuple(tr.int()), dst: tuple(tr.int()), partial: tr.more() ? tuple(tr.int()) : null,
    golden: f[8] || null, farStd: tuple(fr.int()), farDst: tuple(fr.int()), perm: f[10] ? +f[10] * 60 : 0,
  };
  zones.set(id, z);
  return z;
}
const GMT_NAMES = ['', '', '', ''], GMT_ZONE = ['GMT', 'Greenwich Mean Time', 'GMT', 'Greenwich Mean Time'];
// a zone at a fixed offset: an offset id (+00:00 is GMT's), or the default zone when TZ names none
const fixedZone = (id, off, gmtZone) => ({ id, fixed: off, names: GMT_NAMES, gmtZone });
// ICU's metazones cover 1970-01-01 to 9999-12-31 23:59 UTC: outside them
// the names come from the zone itself (see tools/intl_tz.js)
const FAR = 253402300740;

// the number of entries of the sorted list a that are <= t
function upper(a, t) {
  let lo = 0, hi = a.length;
  while (lo < hi) {
    const m = (lo + hi) >> 1;
    if (a[m] <= t) lo = m + 1;
    else hi = m;
  }
  return lo;
}

function offsetAt(z, t) {   // seconds east of UTC at t (seconds)
  if (z.fixed !== undefined) return z.fixed;
  if (z.cutRule !== undefined && t >= z.cutRule) return ruleOffset(z.rule, t);
  const i = upper(z.oT, t);
  return i ? z.oV[i - 1] : z.first;
}

// The golden zone's offset at wall time W: the one after its last change T
// with T + offset <= W.
function wallOffset(g, W) {
  let v = g.lastKept + g.lastOff <= W ? g.lastOff : null;
  if (g.rule.dst !== undefined) {
    const y = yearOf(W);
    for (let yy = y - 1; yy <= y + 1; yy++) {
      for (const [T, o] of yearTransitions(g.rule, yy)) if (T > g.lastKept && T + o <= W) v = o;
    }
  }
  return v === null ? offsetAt(g, W - g.lastOff) : v;
}

// The names at t. Past the explicit ones, ICU's: the standard or daylight
// names by the rule; and for a zone that is not its metazone's golden one,
// the partial location names ("Central Time (Knox, Indiana)") while the
// golden zone's offset at the same wall time is another. A zone on
// permanent daylight time counts as standard time plus an hour of daylight
// saving, as in ICU.
function namesAt(z, t, off) {
  if (z.names) return z.gmtZone && t >= 0 && t < FAR ? GMT_ZONE : z.names;
  const n = z.nT.length;
  if (n && t < z.nT[n - 1]) {
    const i = upper(z.nT, t);
    return i ? z.nV[i - 1] : z.firstName;
  }
  const r = z.rule;
  const dst = r.dst !== undefined && off === r.dst;
  if (t >= FAR) return dst ? z.farDst : z.farStd;
  const spec = dst ? z.dst : z.std;
  if (!z.golden) return spec;
  const g = zoneData(z.golden), gr = g.rule;
  const gdst = gr.dst !== undefined && wallOffset(g, t + off) === gr.dst;
  const raw = r.std - z.perm, sav = dst ? r.dst - r.std : z.perm;
  if (raw === gr.std && sav === (gdst ? gr.dst - gr.std : 0)) return spec;
  return [spec[0], spec[1], z.partial[2], z.partial[3]];
}

function gmt(off, long) {
  const s = off < 0 ? '-' : '+', a = Math.abs(off), h = Math.floor(a / 3600), m = Math.floor(a / 60) % 60, sec = a % 60;
  const p2 = (v) => String(v).padStart(2, '0');
  if (long) return 'GMT' + s + p2(h) + ':' + p2(m) + (sec ? ':' + p2(sec) : '');
  return 'GMT' + s + h + (m || sec ? ':' + p2(m) : '') + (sec ? ':' + p2(sec) : '');
}

// The zone of a timeZone option: its canonical name, or null.
let lowerIds;
function canonicalTimeZone(tz) {
  const m = /^([+-])(\d\d)(?::?(\d\d))?$/.exec(tz);
  if (m) {
    const h = +m[2], mi = m[3] === undefined ? 0 : +m[3];
    if (h > 23 || mi > 59) return null;
    return (h || mi ? m[1] : '+') + m[2] + ':' + (m[3] || '00');
  }
  const z = Z();
  if (tz in z.zones) return tz;
  if (tz in z.ids) return z.ids[tz];
  if (!lowerIds) {
    lowerIds = new Map();
    for (const k of Object.keys(z.zones)) lowerIds.set(k.toLowerCase(), k);
    for (const [k, v] of Object.entries(z.ids)) if (!lowerIds.has(k.toLowerCase())) lowerIds.set(k.toLowerCase(), v);
  }
  return lowerIds.get(tz.toLowerCase()) || null;
}
function zoneFor(canonical) {
  if (/^[+-]/.test(canonical)) {
    const s = canonical[0] === '-' ? -1 : 1;
    const off = s * (+canonical.slice(1, 3) * 3600 + +canonical.slice(4, 6) * 60);
    return fixedZone(canonical, off, off === 0);
  }
  return zoneData(canonical);
}

// The default zone: TZ as Node takes it (exact names only; empty is
// Etc/Unknown, anything else unknown is no zone, both at GMT), else the
// system's (the console's location setting).
function defaultZone() {
  let tz = typeof process === 'object' && process.env ? process.env.TZ : undefined;
  if (tz !== undefined) {
    tz = String(tz).replace(/^:/, '');
    if (tz === '') return fixedZone('Etc/Unknown', 0);
    const z = Z();
    const c = tz in z.zones ? tz : tz in z.ids ? z.ids[tz] : null;
    return c ? zoneData(c) : fixedZone(undefined, 0);
  }
  const sys = nx.sysinfo().timeZone || 'UTC';
  return zoneFor(canonicalTimeZone(sys) || 'UTC');
}

// ── Patterns ──

const U = undefined;
const FIELDS = {
  weekday: [U, 'narrow', 'short', 'long'], era: [U, 'narrow', 'short', 'long'], year: [U, 'numeric', '2-digit'],
  month: [U, 'numeric', '2-digit', 'narrow', 'short', 'long'], day: [U, 'numeric', '2-digit'],
  hour: [U, 'numeric', '2-digit'], minute: [U, 'numeric', '2-digit'], second: [U, 'numeric', '2-digit'],
  fractionalSecondDigits: [U, 1, 2, 3], dayPeriod: [U, 'narrow', 'short', 'long'],
  timeZoneName: [U, 'short', 'long', 'shortOffset', 'longOffset', 'shortGeneric', 'longGeneric'],
};
const DATE = ['weekday', 'era', 'year', 'month', 'day'];
const TIME = ['hour', 'minute', 'second', 'fractionalSecondDigits', 'dayPeriod', 'timeZoneName'];
const HC = ['h11', 'h12', 'h23', 'h24'];
const STYLES = ['full', 'long', 'medium', 'short'];
// the options with each style's pattern (for the range patterns that add fields)
const DATE_STYLE = [
  { weekday: 'long', year: 'numeric', month: 'long', day: 'numeric' }, { year: 'numeric', month: 'long', day: 'numeric' },
  { year: 'numeric', month: 'short', day: 'numeric' }, { year: '2-digit', month: 'numeric', day: 'numeric' },
];
const TIME_STYLE = [
  { hour: 'numeric', minute: '2-digit', second: '2-digit', timeZoneName: 'long' },
  { hour: 'numeric', minute: '2-digit', second: '2-digit', timeZoneName: 'short' },
  { hour: 'numeric', minute: '2-digit', second: '2-digit' }, { hour: 'numeric', minute: '2-digit' },
];

const comboIndex = (keys, o) => keys.reduce((i, k) => i * FIELDS[k].length + FIELDS[k].indexOf(o[k]), 0);
function patAt(s, i) {
  const B64 = D().B64;
  if (s[2 * i] === '-') return -1;
  return B64.indexOf(s[2 * i]) * 64 + B64.indexOf(s[2 * i + 1]);
}
const swapMaps = {};
function timePattern(ti, hc) {
  const d = D(), base = hc === 'h11' || hc === 'h12' ? 'h12' : 'h23';
  const k = patAt(d.time[base], ti);
  if (k < 0) return null;
  if (hc === base) return d.pats[k];
  let sw = swapMaps[hc];
  if (!sw) {
    sw = swapMaps[hc] = new Map();
    const s = d.swaps[hc];
    for (let i = 0; i < s.length; i += 4) sw.set(patAt(s.slice(i, i + 2), 0), patAt(s.slice(i + 2, i + 4), 0));
  }
  if (sw.has(ti)) return d.pats[sw.get(ti)];
  return hc === 'h11' ? d.pats[k].replace(/h/g, 'K') : d.pats[k].replace(/H/g, 'k');
}
// The date part, time part and whole pattern of a set of options.
function patternsOf(o, hc) {
  const d = D();
  const di = comboIndex(DATE, o), ti = comboIndex(TIME, o);
  const dk = patAt(d.date, di);
  const dp = dk < 0 ? null : d.pats[dk], tp = timePattern(ti, hc);
  let p;
  if (!dp) p = tp;
  else if (!tp) p = dp;
  else if (DATE.every((k) => (k === 'weekday') === (o[k] !== undefined)) && d.weekdayJoin[hc].includes(ti)) p = dp + ' ' + tp;
  else p = dp + (/(^|[^ML])(MMMM|LLLL)(?![ML])/.test(dp) ? " 'at' " : ', ') + tp;   // the long month (ICU's long date)
  return { dp, tp, p };
}
// The patterns of dateStyle and timeStyle, and the options they stand for.
// ICU writes the time in the hour cycle of the locale's -u-hc (or its
// own); for another one V8 asks again with the hours changed, keeping
// their width.
function stylePatterns(ds, ts, hc, tagHc) {
  const d = D();
  const base = tagHc || 'h12';
  const dateOpts = ds === U ? {} : DATE_STYLE[STYLES.indexOf(ds)];
  const dp = ds === U ? null : d.pats[d.styles.date[STYLES.indexOf(ds)]];
  let tp = ts === U ? null : d.pats[d.styles.time[base][STYLES.indexOf(ts)]];
  if (ts === U || hc === base) {
    const p = !dp ? tp : !tp ? dp : dp + (ds === 'full' || ds === 'long' ? " 'at' " : ', ') + tp;
    return { dp, tp, p, opts: { ...dateOpts, ...(ts === U ? {} : TIME_STYLE[STYLES.indexOf(ts)]) } };
  }
  const timeOpts = {};
  for (const t of tokenize(tp)) {
    if (!t || typeof t !== 'object') continue;
    if ('hHkK'.includes(t.f)) timeOpts.hour = t.n === 2 ? '2-digit' : 'numeric';
    if (t.f === 'm') timeOpts.minute = t.n === 2 ? '2-digit' : 'numeric';
    if (t.f === 's') timeOpts.second = t.n === 2 ? '2-digit' : 'numeric';
    if (t.f === 'z') timeOpts.timeZoneName = t.n === 4 ? 'long' : 'short';
  }
  const opts = { ...dateOpts, ...timeOpts };
  return { ...patternsOf(opts, hc), opts };
}

// A pattern's fields and literals (ICU's quoting: '' is a quote).
function tokenize(p) {
  const out = [];
  let lit = '';
  for (let i = 0; i < p.length;) {
    const c = p[i];
    if (c === '\u0001') {
      if (lit) out.push(lit), lit = '';
      out.push(null);
      i++;
    } else if (c === "'") {
      if (p[i + 1] === "'") {
        lit += "'";
        i += 2;
        continue;
      }
      let j = i + 1;
      while (j < p.length) {
        if (p[j] === "'") {
          if (p[j + 1] !== "'") break;
          lit += "'";
          j += 2;
        } else lit += p[j++];
      }
      i = j + 1;
    } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
      let j = i;
      while (p[j] === c) j++;
      if (lit) out.push(lit), lit = '';
      out.push({ f: c, n: j - i });
      i = j;
    } else {
      lit += c;
      i++;
    }
  }
  if (lit) out.push(lit);
  return out;
}

// ── Formatting ──

// The fields of time x (ms) in the zone.
function fieldsAt(z, x) {
  const t = Math.floor(x / 1000);
  const off = offsetAt(z, t);
  const local = x + off * 1000;
  const days = Math.floor(local / 864e5);
  let ms = local - days * 864e5;
  const [y, mo, d] = civil(days);
  const h = Math.floor(ms / 3600000);
  ms -= h * 3600000;
  const mi = Math.floor(ms / 60000);
  ms -= mi * 60000;
  const s = Math.floor(ms / 1000);
  return { z, t, off, y, mo, d, wd: (((days + 4) % 7) + 7) % 7, h, mi, s, ms: ms - s * 1000 };
}

const TYPES = {
  G: 'era', y: 'year', M: 'month', L: 'month', d: 'day', E: 'weekday', c: 'weekday', a: 'dayPeriod', b: 'dayPeriod',
  B: 'dayPeriod', h: 'hour', H: 'hour', k: 'hour', K: 'hour', m: 'minute', s: 'second', S: 'fractionalSecond',
  z: 'timeZoneName', O: 'timeZoneName', v: 'timeZoneName',
};
const width = (n) => (n <= 3 ? 1 : n === 4 ? 0 : 2);   // the names' index: long, short, narrow

function fieldText(tok, f, st, hasMinute, hasSecond) {
  const names = D().names, n = tok.n;
  const num = (v) => {
    const s = String(v).padStart(n, '0');
    return st.digits ? s.replace(/[0-9]/g, (c) => st.digits[c]) : s;
  };
  switch (tok.f) {
    case 'G': return names.eras[width(n)][f.y > 0 ? 1 : 0];
    case 'y': {
      const ey = f.y > 0 ? f.y : 1 - f.y;
      return n === 2 ? num(ey % 100) : num(ey);
    }
    case 'M': case 'L': return n <= 2 ? num(f.mo + 1) : names.months[width(n)][f.mo];
    case 'd': return num(f.d);
    case 'E': case 'c': return names.weekdays[width(n)][f.wd];
    case 'a': case 'b': return names.ampm[0][f.h < 12 ? 0 : 1];
    case 'B':
      if (f.h === 12 && (!hasMinute || f.mi === 0) && (!hasSecond || f.s === 0)) return names.noon[width(n)];
      return names.dayPeriods[width(n)][f.h];
    case 'h': return num(f.h % 12 || 12);
    case 'K': return num(f.h % 12);
    case 'H': return num(f.h);
    case 'k': return num(f.h || 24);
    case 'm': return num(f.mi);
    case 's': return num(f.s);
    case 'S': {
      const s = String(f.ms).padStart(3, '0').padEnd(n, '0').slice(0, n);
      return st.digits ? s.replace(/[0-9]/g, (c) => st.digits[c]) : s;
    }
    default: {   // z, O, v
      const long = n >= 4;
      let v = '';
      if (tok.f !== 'O') v = namesAt(f.z, f.t, f.off)[(tok.f === 'v' ? 2 : 0) + (long ? 1 : 0)];
      if (!v) {
        v = gmt(f.off, long);
        if (st.digits) v = v.replace(/[0-9]/g, (c) => st.digits[c]);
      }
      return v;
    }
  }
}

// The parts of tokens formatted at the fields (one set, or two around the
// range's split); fields carry their pattern letter.
function formatTokens(st, tokens, fa, fb) {
  const hasMinute = tokens.some((t) => t && t.f === 'm'), hasSecond = tokens.some((t) => t && t.f === 's');
  const parts = [];
  let f = fa;
  for (let i = 0; i < tokens.length; i++) {
    const tok = tokens[i];
    if (tok === null) f = fb;
    else if (typeof tok === 'string') {
      const next = tokens[i + 1];
      const v = st.decimal && next && next.f === 'S' && tok.endsWith('.') ? tok.slice(0, -1) + st.decimal : tok;
      parts.push({ type: 'literal', value: v });
    }
    else parts.push({ type: TYPES[tok.f] || 'literal', value: fieldText(tok, f, st, hasMinute, hasSecond), f: tok.f });
  }
  return parts;
}

function joinLiterals(parts) {
  const out = [];
  for (const p of parts) {
    const q = out[out.length - 1];
    if (q && q.type === 'literal' && p.type === 'literal') q.value += p.value;
    else out.push({ ...p });
  }
  return out;
}

const text = (parts) => parts.map((p) => p.value).join('');

function timeClip(x) {
  if (!Number.isFinite(x) || Math.abs(x) > 8.64e15) return NaN;
  return Math.trunc(x) + 0;
}
function toTime(date) {
  const x = timeClip(date === undefined ? Date.now() : toNumber(date));
  if (Number.isNaN(x)) throw new RangeError('Invalid time value');
  return x;
}

function formatParts(st, x) {
  const parts = joinLiterals(formatTokens(st, st.tokens, fieldsAt(st.zone, x)));
  return parts.map((p) => ({ type: p.type, value: p.value }));
}

// format and toLocaleString: V8 undoes ICU 72's narrow no-break space before AM and PM (not in parts or ranges)
const formatText = (st, x) => text(formatParts(st, x)).replace(/\u202f/g, ' ');

// ── Ranges, as ICU's DateIntervalFormat ──

const SEP = ' – ';
const EXTRA = [['era', 'short'], ['year', 'numeric'], ['month', 'numeric'], ['day', 'numeric']];
const LEVEL_FIELD = ['era', 'year', 'month', 'day'];

// the largest field that differs: era, year, month, day, am/pm, hour, minute, second, millisecond
function diffLevel(a, b) {
  if ((a.y > 0) !== (b.y > 0)) return 0;
  if (a.y !== b.y) return 1;
  if (a.mo !== b.mo) return 2;
  if (a.d !== b.d) return 3;
  if ((a.h < 12) !== (b.h < 12)) return 4;
  if (a.h % 12 !== b.h % 12) return 5;
  if (a.mi !== b.mi) return 6;
  if (a.s !== b.s) return 7;
  if (a.ms !== b.ms) return 8;
  return -1;
}

let patIdx;
function patIndex(p) {
  if (!patIdx) {
    patIdx = new Map();
    D().pats.forEach((q, i) => patIdx.set(q, i));
  }
  return patIdx.get(p);
}
function ivCode(s, level) {   // the range pattern of a level: S (one date), F (fallback), +mask, or a pattern
  const d = D();
  return d.ivList[patAt(s, level)];
}
const fallback = (p) => p + SEP + '\u0001' + p;
function withExtra(st, mask) {
  const o = { ...st.fieldOpts };
  EXTRA.forEach(([k, v], i) => {
    if (mask & (1 << i) && o[k] === undefined) o[k] = v;
  });
  return patternsOf(o, st.patHc).p;
}
// The pattern of a range at a level, with \u0001 where the end date's part starts; null for one date.
function rangePattern(st, level) {
  const d = D();
  const plan = (code, P) => {
    if (code === 'S') return null;
    if (code === 'F') return fallback(P);
    if (code[0] === '+') return fallback(withExtra(st, parseInt(code.slice(1), 16)));
    return code;
  };
  const { dp, tp, p } = st;
  if (!tp) return level > 3 ? null : plan(ivCode(d.ivDate[patIndex(dp)], level), p);
  const iv = d.ivTime[patIndex(tp)];
  if (!dp) return plan(ivCode(iv, level), p);
  const found = +iv[18];
  if (found === 2) {   // a time part ICU's ranges do not know (O alone): the date's ranges, without it
    if (level > 3) return null;
    return plan(ivCode(d.ivDate[patIndex(dp)], level), dp);
  }
  if (level <= 3) {
    if (found === 0 || st.fieldOpts[LEVEL_FIELD[level]] !== undefined) return fallback(p);
    let mask = 0;
    for (let l = 3; l >= level; l--) if (st.fieldOpts[LEVEL_FIELD[l]] === undefined) mask |= 1 << l;
    return fallback(withExtra(st, mask));
  }
  // the same day: the date, then the time's range; with no range pattern,
  // the date and the time as ICU's normalized skeletons have them
  const code = ivCode(iv, level);
  if (code === 'S') return null;
  if (code !== 'F') return dp + ', ' + code;
  const n = normalized(st.fieldOpts);
  return patternsOf(n.date, st.patHc).dp + ', ' + fallback(patternsOf(n.time, st.patHc).tp);
}
// ICU's normalized skeletons of the date and the time: numeric month and
// day, one-letter hour and minute, short zone names, no GMT offsets.
function normalized(o) {
  const date = {}, time = {};
  for (const k of ['era', 'year', 'weekday']) if (o[k] !== U) date[k] = o[k];
  if (o.month !== U) date.month = o.month === '2-digit' ? 'numeric' : o.month;
  if (o.day !== U) date.day = 'numeric';
  if (o.hour !== U) time.hour = 'numeric';
  if (o.minute !== U) time.minute = 'numeric';
  for (const k of ['second', 'fractionalSecondDigits', 'dayPeriod']) if (o[k] !== U) time[k] = o[k];
  const tz = { short: 'short', long: 'short', shortGeneric: 'shortGeneric', longGeneric: 'shortGeneric' }[o.timeZoneName];
  if (tz) time.timeZoneName = tz;
  return { date, time };
}

function rangeParts(st, x, y) {
  const a = fieldsAt(st.zone, x), b = fieldsAt(st.zone, y);
  const level = diffLevel(a, b);
  const p = level < 0 ? null : rangePattern(st, level);
  if (p === null) return null;
  // ICU's own patterns: its hours are h and K in one digit, H and k in two
  const tokens = tokenize(p).map((t) => (t && typeof t === 'object' && 'hHkK'.includes(t.f) ? { f: t.f, n: 'hK'.includes(t.f) ? 1 : 2 } : t));
  const parts = formatTokens(st, tokens, a, b);
  // ICU's spans: of each field, its first copy and the next one
  let s0 = Infinity, e0 = 0, s1 = Infinity, e1 = 0, at = 0;
  for (const q of parts) {
    q.start = at;
    at += q.value.length;
    q.end = at;
  }
  const fields = parts.filter((q) => q.f);
  for (let i = 0; i < fields.length; i++) {
    for (let j = i + 1; j < fields.length; j++) {
      if (fields[j].f !== fields[i].f) continue;
      s0 = Math.min(s0, fields[i].start);
      e0 = Math.max(e0, fields[i].end);
      s1 = Math.min(s1, fields[j].start);
      e1 = Math.max(e1, fields[j].end);
      break;
    }
  }
  const out = [];
  for (const q of parts) {
    const prev = out[out.length - 1];
    if (prev && prev.type === 'literal' && q.type === 'literal') {
      prev.value += q.value;
      prev.end = q.end;
    } else out.push({ type: q.type, value: q.value, start: q.start, end: q.end });
  }
  return out.map((q) => ({
    type: q.type, value: q.value,
    source: s0 <= q.start && q.end <= e0 ? 'startRange' : s1 <= q.start && q.end <= e1 ? 'endRange' : 'shared',
  }));
}

// ── The constructor ──

const DTF = Symbol('DateTimeFormat');
// the decimal separator before fractional seconds, where the numbering system has its own
const DECIMAL = { arab: '\u066b', arabext: '\u066b' };
const TYPE_RE = /^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i;

// CreateDateTimeFormat, with V8's order of reads and its messages.
function createDTF(locales, options, required, defaults, caller) {
  const requested = canonicalizeLocaleList(locales);
  if (options === null) throw new TypeError(`${caller} called on null or undefined`);
  options = options === undefined ? { __proto__: null } : Object(options);
  const C = 'Intl.DateTimeFormat';
  getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', C);
  const calendar = getOption(options, 'calendar', 'string', U, U, C);
  if (calendar !== U && !TYPE_RE.test(calendar)) throw new RangeError(`Invalid calendar : ${calendar}`);
  const nu = getOption(options, 'numberingSystem', 'string', U, U, C);
  if (nu !== U && !TYPE_RE.test(nu)) throw new RangeError(`Invalid numberingSystem : ${nu}`);
  const hour12 = getOption(options, 'hour12', 'boolean', U, U, C);
  const hourCycle = getOption(options, 'hourCycle', 'string', HC, U, C);
  const r = resolveLocale(requested, ['ca', 'hc', 'nu'], { ca: calendar, nu },
    (k, v) => (k === 'ca' ? v === 'gregory' : k === 'hc' ? HC.includes(v) : checkNumberingSystem(v)));
  let zone, timeZone = options.timeZone;
  if (timeZone === U) {
    zone = defaultZone();
  } else {
    timeZone = String(timeZone);
    const c = canonicalTimeZone(timeZone);
    if (c === null) throw new RangeError(`Invalid time zone specified: ${timeZone}`);
    zone = zoneFor(c);
  }
  const o = {};
  o.weekday = getOption(options, 'weekday', 'string', FIELDS.weekday.slice(1), U, C);
  o.era = getOption(options, 'era', 'string', FIELDS.era.slice(1), U, C);
  o.year = getOption(options, 'year', 'string', FIELDS.year.slice(1), U, C);
  o.month = getOption(options, 'month', 'string', FIELDS.month.slice(1), U, C);
  o.day = getOption(options, 'day', 'string', FIELDS.day.slice(1), U, C);
  o.dayPeriod = getOption(options, 'dayPeriod', 'string', FIELDS.dayPeriod.slice(1), U, C);
  o.hour = getOption(options, 'hour', 'string', FIELDS.hour.slice(1), U, C);
  o.minute = getOption(options, 'minute', 'string', FIELDS.minute.slice(1), U, C);
  o.second = getOption(options, 'second', 'string', FIELDS.second.slice(1), U, C);
  o.fractionalSecondDigits = getNumberOption(options, 'fractionalSecondDigits', 1, 3, U);
  o.timeZoneName = getOption(options, 'timeZoneName', 'string', FIELDS.timeZoneName.slice(1), U, C);
  getOption(options, 'formatMatcher', 'string', ['basic', 'best fit'], 'best fit', C);
  const dateStyle = getOption(options, 'dateStyle', 'string', STYLES, U, C);
  const timeStyle = getOption(options, 'timeStyle', 'string', STYLES, U, C);
  if (dateStyle !== U || timeStyle !== U) {
    if (Object.values(o).some((v) => v !== U)) throw new TypeError('Invalid option : option');
    if (required === 'date' && timeStyle !== U) throw new TypeError('Invalid option : timeStyle');
    if (required === 'time' && dateStyle !== U) throw new TypeError('Invalid option : dateStyle');
  } else {
    let need = true;
    if (required !== 'time' && (o.weekday || o.year || o.month || o.day)) need = false;
    if (required !== 'date' && (o.dayPeriod || o.hour || o.minute || o.second || o.fractionalSecondDigits)) need = false;
    if (need && defaults !== 'time') o.year = o.month = o.day = 'numeric';
    if (need && defaults !== 'date') o.hour = o.minute = o.second = 'numeric';
  }
  // the hour cycle: hour12 keeps the locale's -u-hc if it is of its kind
  const tagHc = r.hc;
  let hc;
  if (hour12 !== U) hc = hour12 ? (tagHc === 'h11' || tagHc === 'h12' ? tagHc : 'h12') : (tagHc === 'h23' || tagHc === 'h24' ? tagHc : 'h23');
  else hc = hourCycle !== U ? hourCycle : tagHc || 'h12';
  let pats, fieldOpts;
  if (dateStyle !== U || timeStyle !== U) {
    pats = stylePatterns(dateStyle, timeStyle, hc, tagHc);
    fieldOpts = pats.opts;
  } else {
    pats = patternsOf(o, hc);
    fieldOpts = o;
  }
  const nuName = r.nu || 'latn';
  const st = {
    locale: r.locale, numberingSystem: nuName, timeZone: zone.id, zone, dateStyle, timeStyle,
    dp: pats.dp, tp: pats.tp, p: pats.p, tokens: tokenize(pats.p), fieldOpts, patHc: hc,
    digits: nuName === 'latn' ? null : [...data().digits[nuName]], decimal: DECIMAL[nuName],
  };
  // the hour cycle, as V8 reads it back: the first hour letter outside quotes
  for (const t of st.tokens) {
    if (t && typeof t === 'object' && 'hHkK'.includes(t.f)) {
      st.hourCycle = { h: 'h12', K: 'h11', H: 'h23', k: 'h24' }[t.f];
      break;
    }
  }
  // an hourCycle or hour12 option leaves the locale's -u-hc only where it is the pattern's
  if (tagHc !== U && (hour12 !== U || hourCycle !== U) && !(st.hourCycle && hc === tagHc))
    st.locale = st.locale.replace(/-hc-h\d\d/, '').replace(/-u$/, '');
  return st;
}

function DateTimeFormat(locales, options) {
  if (!new.target) return new DateTimeFormat(locales, options);
  Object.defineProperty(this, DTF, { value: createDTF(locales, options, 'any', 'date', 'Intl.DateTimeFormat') });
}

function dtfState(v, method, unwrap) {
  const s = v !== null && typeof v === 'object' ? v[DTF] : undefined;
  if (s) return s;
  if (unwrap && v !== null && (typeof v === 'object' || typeof v === 'function'))
    throw new TypeError(`Method UnwrapDateTimeFormat called on incompatible receiver ${describe(v)}`);
  throw new TypeError(`Method ${unwrap === 'get' ? 'get ' : ''}Intl.DateTimeFormat.prototype.${method} called on incompatible receiver ${describe(v)}`);
}

// resolvedOptions' fields, as V8 finds them in the pattern (anywhere in it)
const ITEMS = [
  ['weekday', [['EEEEE', 'narrow'], ['EEEE', 'long'], ['EEE', 'short'], ['ccccc', 'narrow'], ['cccc', 'long'], ['ccc', 'short']]],
  ['era', [['GGGGG', 'narrow'], ['GGGG', 'long'], ['G', 'short']]],
  ['year', [['yy', '2-digit'], ['y', 'numeric']]],
  ['month', [['MMMMM', 'narrow'], ['MMMM', 'long'], ['MMM', 'short'], ['MM', '2-digit'], ['M', 'numeric'],
    ['LLLLL', 'narrow'], ['LLLL', 'long'], ['LLL', 'short'], ['LL', '2-digit'], ['L', 'numeric']]],
  ['day', [['dd', '2-digit'], ['d', 'numeric']]],
  ['dayPeriod', [['BBBBB', 'narrow'], ['bbbbb', 'narrow'], ['BBBB', 'long'], ['bbbb', 'long'], ['B', 'short'], ['b', 'short']]],
  ['hour', [['HH', '2-digit'], ['H', 'numeric'], ['hh', '2-digit'], ['h', 'numeric'], ['kk', '2-digit'], ['k', 'numeric'],
    ['KK', '2-digit'], ['K', 'numeric']]],
  ['minute', [['mm', '2-digit'], ['m', 'numeric']]],
  ['second', [['ss', '2-digit'], ['s', 'numeric']]],
  ['timeZoneName', [['zzzz', 'long'], ['z', 'short'], ['OOOO', 'longOffset'], ['O', 'shortOffset'], ['vvvv', 'longGeneric'],
    ['v', 'shortGeneric']]],
];

const BOUND_FORMAT = Symbol('boundFormat');

Object.defineProperties(DateTimeFormat.prototype, {
  resolvedOptions: {
    configurable: true, writable: true,
    value: function resolvedOptions() {
      const st = dtfState(this, 'resolvedOptions', true);
      const r = { locale: st.locale, calendar: 'gregory', numberingSystem: st.numberingSystem, timeZone: st.timeZone };
      if (st.hourCycle) {
        r.hourCycle = st.hourCycle;
        r.hour12 = st.hourCycle === 'h11' || st.hourCycle === 'h12';
      }
      if (st.dateStyle === U && st.timeStyle === U) {
        for (const [prop, pairs] of ITEMS) {
          if (prop === 'timeZoneName') {
            const m = /S+/.exec(st.p);
            if (m) r.fractionalSecondDigits = m[0].length;
          }
          for (const [pat, v] of pairs) {
            if (st.p.includes(pat)) {
              r[prop] = v;
              break;
            }
          }
        }
      }
      if (st.dateStyle !== U) r.dateStyle = st.dateStyle;
      if (st.timeStyle !== U) r.timeStyle = st.timeStyle;
      return r;
    },
  },
  formatToParts: {
    configurable: true, writable: true,
    value: function formatToParts(date) {
      const st = dtfState(this, 'formatToParts');
      return formatParts(st, toTime(date));
    },
  },
  format: {
    configurable: true,
    get() {
      const st = dtfState(this, 'format', 'get');
      if (!st[BOUND_FORMAT]) {
        const f = (date) => formatText(st, toTime(date));
        Object.defineProperty(f, 'name', { value: '' });
        st[BOUND_FORMAT] = f;
      }
      return st[BOUND_FORMAT];
    },
  },
  formatRange: {
    configurable: true, writable: true,
    value: function formatRange(startDate, endDate) {
      return rangeOf(dtfState(this, 'formatRange'), startDate, endDate, false);
    },
  },
  formatRangeToParts: {
    configurable: true, writable: true,
    value: function formatRangeToParts(startDate, endDate) {
      return rangeOf(dtfState(this, 'formatRangeToParts'), startDate, endDate, true);
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: 'Intl.DateTimeFormat' },
});
defineSupportedLocalesOf(DateTimeFormat);
Object.defineProperty(DateTimeFormat, 'length', { value: 0 });

// formatRange and formatRangeToParts; one date is V8's own format (its parts all shared)
function rangeOf(st, startDate, endDate, parts) {
  if (startDate === U || endDate === U) throw new TypeError('Invalid time value');
  const x = timeClip(toNumber(startDate)), y = timeClip(toNumber(endDate));
  if (Number.isNaN(x) || Number.isNaN(y)) throw new RangeError('Invalid time value');
  const r = rangeParts(st, x, y);
  if (r) return parts ? r : text(r);
  return parts ? formatParts(st, x).map((q) => ({ ...q, source: 'shared' })) : formatText(st, x);
}

// Date.prototype.toLocaleString, toLocaleDateString, toLocaleTimeString
const REQUIRED = { toLocaleString: ['any', 'all'], toLocaleDateString: ['date', 'date'], toLocaleTimeString: ['time', 'time'] };
const cached = new Map();
function dateToLocale(method, date, locales, options) {
  let x;
  try {
    x = Date.prototype.getTime.call(date);
  } catch {
    throw new TypeError(`Method Date.prototype.${method} called on incompatible receiver ${describe(date)}`);
  }
  if (Number.isNaN(x)) return 'Invalid Date';
  const [required, defaults] = REQUIRED[method];
  let st;
  if (locales === U && options === U) {
    const key = method + '\0' + (typeof process === 'object' && process.env ? process.env.TZ : '');
    st = cached.get(key);
    if (!st) cached.set(key, (st = createDTF(U, U, required, defaults, `Date.prototype.${method}`)));
  } else {
    st = createDTF(locales, options, required, defaults, `Date.prototype.${method}`);
  }
  return formatText(st, x);
}

// The long name of the default zone at time x, for Date.prototype.toString.
// V8 names the zone of Date's toString at a time from 1970 to 2038; before
// and after, at the same day of a year from 2008 to 2035 that starts on the
// same weekday and has the same length.
function equivalentTime(x) {
  const days = Math.floor(x / 864e5), [y, m, d] = civil(days);
  const leap = (y % 4 === 0 && y % 100 !== 0) || y % 400 === 0;
  const wd = (((daysFrom(y, 1, 1) + 4) % 7) + 7) % 7;
  const recent = (leap ? 1956 : 1967) + ((wd * 12) % 28);
  const ey = 2008 + ((recent + 3 * 28 - 2008) % 28);
  return (daysFrom(ey, m + 1, d) * 864e5) + (x - days * 864e5);
}
function defaultZoneName(x) {
  const f = fieldsAt(defaultZone(), x < 0 || x > 2147483647000 ? equivalentTime(x) : x);
  return namesAt(f.z, f.t, f.off)[1] || gmt(f.off, true);
}

// Local time for Date while TZ is set (see nxsh_js.cpp): the offset in
// seconds at a UTC time, or at a local time: the earlier of two where the
// clocks go back, and the offset before a gap, as V8.
let localKey, localZone;
function localOffset(t, isLocal) {
  const tz = process.env.TZ;
  if (tz !== localKey || !localZone) {
    localZone = defaultZone();
    localKey = tz;
  }
  const z = localZone, s = t / 1000;
  if (!isLocal) return offsetAt(z, Math.floor(s));
  const a = offsetAt(z, Math.floor(s - DAY)), b = offsetAt(z, Math.floor(s + DAY));
  if (offsetAt(z, Math.floor(s - a)) === a) return a;
  if (offsetAt(z, Math.floor(s - b)) === b) return b;
  return a;
}

module.exports = { DateTimeFormat, dateToLocale, defaultZoneName, localOffset };
