// Writes romfs/js/node/internal_intl_dtf_data.js: the English (en) data of
// nxsh's Intl.DateTimeFormat (gregorian calendar), read from the ICU of the
// Node 22 it runs on:
//   node tools/intl_dtf.js > romfs/js/node/internal_intl_dtf_data.js
// ICU picks a pattern for each set of options; they are read back here from
// formatToParts of chosen dates, for every set of date options and every set
// of time options. A pattern with both is the two joined (see
// internal_intl_dtf.js), which is checked here on every pair.
'use strict';

const TZ = 'America/Los_Angeles';
const probe = Date.UTC(2009, 0, 5, 11, 4, 6, 789);   // Mon Jan 5 2009 03:04:06.789 PST
const noon = Date.UTC(2009, 0, 5, 20, 0, 0, 0);      // 12:00:00.000 PST
const MAP = {
  weekday: { Monday: 'EEEE', Mon: 'EEE', M: 'EEEEE' }, era: { AD: 'G', 'Anno Domini': 'GGGG', A: 'GGGGG' },
  year: { 2009: 'y', '09': 'yy' }, month: { January: 'MMMM', Jan: 'MMM', J: 'MMMMM', 1: 'M', '01': 'MM' },
  day: { 5: 'd', '05': 'dd' }, minute: { 4: 'm', '04': 'mm' }, second: { 6: 's', '06': 'ss' },
  fractionalSecond: { 7: 'S', 78: 'SS', 789: 'SSS' },
  timeZoneName: { PST: 'z', 'Pacific Standard Time': 'zzzz', 'GMT-8': 'O', 'GMT-08:00': 'OOOO', PT: 'v', 'Pacific Time': 'vvvv' },
};
const quote = (s) => s.replace(/[A-Za-z']+/g, (m) => /^'+$/.test(m) ? m.replace(/'/g, "''") : "'" + m.replace(/'/g, "''") + "'");
const dtf = (o) => new Intl.DateTimeFormat('en', { timeZone: TZ, ...o });

// the pattern behind a set of options
function pattern(o) {
  const f = dtf(o);
  const hc = f.resolvedOptions().hourCycle;
  const a = f.formatToParts(probe), b = f.formatToParts(noon);
  if (a.length !== b.length) throw new Error('parts differ ' + JSON.stringify(o));
  return a.map((p, i) => {
    if (p.type === 'literal') {
      if (b[i].value !== p.value) throw new Error('literal differs ' + JSON.stringify(o));
      return quote(p.value);
    }
    if (p.type === 'hour') return { h11: 'K', h12: 'h', h23: 'H', h24: 'k' }[hc].repeat(p.value.length);
    if (p.type === 'dayPeriod') {
      const n = b[i].value;   // at noon: "PM"/"p" for a, "noon"/"n" for B
      const r = { PM: 'a', p: 'aaaaa', noon: f.resolvedOptions().dayPeriod === 'long' ? 'BBBB' : 'B', n: 'BBBBB' }[n];
      if (!r) throw new Error('dayPeriod ' + n);
      return r;
    }
    const m = MAP[p.type] && MAP[p.type][p.value];
    if (!m) throw new Error('field ' + p.type + ':' + p.value + ' ' + JSON.stringify(o));
    return m;
  }).join('');
}

const U = undefined;
const F = {
  weekday: [U, 'narrow', 'short', 'long'], era: [U, 'narrow', 'short', 'long'], year: [U, 'numeric', '2-digit'],
  month: [U, 'numeric', '2-digit', 'narrow', 'short', 'long'], day: [U, 'numeric', '2-digit'],
  hour: [U, 'numeric', '2-digit'], minute: [U, 'numeric', '2-digit'], second: [U, 'numeric', '2-digit'],
  fractionalSecondDigits: [U, 1, 2, 3], dayPeriod: [U, 'narrow', 'short', 'long'],
  timeZoneName: [U, 'short', 'long', 'shortOffset', 'longOffset', 'shortGeneric', 'longGeneric'],
};
const DATE = ['weekday', 'era', 'year', 'month', 'day'];
const TIME = ['hour', 'minute', 'second', 'fractionalSecondDigits', 'dayPeriod', 'timeZoneName'];
function* combos(keys) {
  const idx = keys.map(() => 0);
  for (;;) {
    const o = {};
    keys.forEach((k, i) => { if (F[k][idx[i]] !== U) o[k] = F[k][idx[i]]; });
    yield o;
    let i = keys.length - 1;
    while (i >= 0 && ++idx[i] === F[keys[i]].length) idx[i--] = 0;
    if (i < 0) return;
  }
}

const pats = [], pidx = new Map();
const P = (p) => { if (!pidx.has(p)) { pidx.set(p, pats.length); pats.push(p); } return pidx.get(p); };
const B64 = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
const code = (n) => { if (n >= 4096) throw new Error('too many'); return B64[n >> 6] + B64[n & 63]; };
const HC = ['h11', 'h12', 'h23', 'h24'];

// The date part of each set of date options (era alone gets ToDateTimeOptions'
// defaults, so it is read off "era + hour"); '--' for none.
const datePat = [], dateOpts = new Map();
let date = '';
for (const o of combos(DATE)) {
  const k = Object.keys(o);
  let p = null;
  if (!k.length) { date += '--'; datePat.push(null); continue; }
  if (k.length === 1 && o.era) {
    const q = pattern({ era: o.era, hour: 'numeric', hourCycle: 'h23' });
    if (!/, HH$/.test(q)) throw new Error('era alone ' + q);
    p = q.slice(0, -4);
  } else p = pattern(o);
  // ICU writes some months L (standalone): the same text, but V8's
  // resolvedOptions, looking for "M" anywhere in the pattern, finds the one
  // of an "AM/PM" in the text before an L. Told by a time part that has one.
  if (o.month && o.month !== 'numeric') {
    const t0 = { dayPeriod: 'narrow', timeZoneName: 'longOffset' };
    const q = pattern({ ...o, ...t0 });
    if (!q.startsWith(p) || !q.includes("'AM'/'PM'")) throw new Error('month probe ' + q);
    const m = dtf({ ...o, ...t0 }).resolvedOptions().month;
    if (m === 'numeric') p = p.replace(/'[^']*'|M+/g, (x) => (x[0] === 'M' ? 'L'.repeat(x.length) : x));
    else if (m !== o.month) throw new Error('month ' + m + ' ' + q);
  }
  date += code(P(p));
  datePat.push(p);
  if (!dateOpts.has(p)) dateOpts.set(p, o);
}
// The time part of each set of time options, for each hour cycle (time zone
// name alone is read off "year + timeZoneName").
const time = {}, timePat = {}, timeOpts = new Map();
for (const hc of HC) {
  time[hc] = '';
  timePat[hc] = [];
  for (const o of combos(TIME)) {
    const k = Object.keys(o);
    if (!k.length) { time[hc] += '--'; timePat[hc].push(null); continue; }
    let p;
    if (k.length === 1 && o.timeZoneName) {
      const y = pattern({ year: 'numeric', timeZoneName: o.timeZoneName, hourCycle: hc });
      if (!y.startsWith('y, ')) throw new Error('tz alone ' + y);
      p = y.slice(3);
    } else p = pattern({ ...o, hourCycle: hc });
    time[hc] += code(P(p));
    timePat[hc].push(p);
    if (!timeOpts.has(p)) timeOpts.set(p, { ...o, hourCycle: hc });
  }
}
// h11 and h24 are h12 and h23 with K for h and k for H, but for these
const swaps = {};
for (const [hc, base, from, to] of [['h11', 'h12', /h/g, 'K'], ['h24', 'h23', /H/g, 'k']]) {
  let s = '';
  for (let i = 0; i < timePat[hc].length; i++) {
    const p = timePat[hc][i], q = timePat[base][i];
    if (p !== null && p !== q.replace(from, to)) s += code(i) + code(P(p));
  }
  swaps[hc] = s;
}
// weekday alone with a time: the ones ICU writes "E time", not "E, time"
const weekdayJoin = {};
for (const hc of HC) {
  const list = [];
  let i = -1;
  for (const o of combos(TIME)) {
    i++;
    const tp = timePat[hc][i];
    if (tp === null || (Object.keys(o).length === 1 && o.timeZoneName)) continue;
    let join = null;
    for (const [w, wp] of [['narrow', 'EEEEE'], ['short', 'EEE'], ['long', 'EEEE']]) {
      const got = pattern({ weekday: w, ...o, hourCycle: hc });
      const j = got === wp + ', ' + tp ? 0 : got === wp + ' ' + tp ? 1 : -1;
      if (j < 0 || (join !== null && join !== j)) throw new Error('weekday + time ' + JSON.stringify(o) + ' ' + got);
      join = j;
    }
    if (join) list.push(i);
  }
  weekdayJoin[hc] = list;
}

// dateStyle and timeStyle
const STYLES = ['full', 'long', 'medium', 'short'];
const styles = { date: STYLES.map((s) => P(pattern({ dateStyle: s }))), time: {} };
for (const hc of HC) styles.time[hc] = STYLES.map((s) => P(pattern({ timeStyle: s, hourCycle: hc })));
for (const d of STYLES) for (const t of STYLES) for (const hc of HC) {
  const want = pattern({ dateStyle: d, timeStyle: t, hourCycle: hc });
  const got = pats[styles.date[STYLES.indexOf(d)]] + (d === 'full' || d === 'long' ? " 'at' " : ', ') + pats[styles.time[hc][STYLES.indexOf(t)]];
  if (want !== got) throw new Error('styles ' + d + ' ' + t + ' ' + hc + ': ' + want);
}

// Names
const parts = (o, d) => new Intl.DateTimeFormat('en', { timeZone: 'UTC', ...o }).formatToParts(d);
const value = (o, d, type) => parts(o, d).find((p) => p.type === type).value;
const W = ['long', 'short', 'narrow'];
const names = {
  months: W.map((w) => [...Array(12).keys()].map((m) => value({ month: w }, Date.UTC(2009, m, 5), 'month'))),
  weekdays: W.map((w) => [4, 5, 6, 7, 8, 9, 10].map((d) => value({ weekday: w }, Date.UTC(2009, 0, d), 'weekday'))),
  eras: W.map((w) => [Date.UTC(-5, 0, 1), Date.UTC(2009, 0, 1)].map((d) => value({ era: w, year: 'numeric' }, d, 'era'))),
  ampm: [[3, 15].map((h) => value({ hour: 'numeric' }, Date.UTC(2009, 0, 5, h), 'dayPeriod'))],
  // flexible day periods (B) by hour, and noon
  dayPeriods: W.map((w) => [...Array(24).keys()].map((h) => value({ hour: 'numeric', minute: 'numeric', dayPeriod: w }, Date.UTC(2009, 0, 5, h, 1), 'dayPeriod'))),
  noon: W.map((w) => value({ hour: 'numeric', dayPeriod: w }, Date.UTC(2009, 0, 5, 12), 'dayPeriod')),
};
// narrow a (aaaaa), if a pattern has it
{
  const k = pats.findIndex((p) => /aaaaa/.test(p));
  if (k >= 0) {
    const o = timeOpts.get(pats[k]) || dateOpts.get(pats[k]);
    names.ampm.push([3, 15].map((h) => value(o, Date.UTC(2009, 0, 5, h), 'dayPeriod')));
  }
}

// ── Ranges ──
// A range's pattern is that of the largest field that differs; '' (S) is
// one date, F the pattern of each date with " – " between; otherwise the
// pattern, with \u0001 where the end date's part starts.
const ivDates = {
  year: Date.UTC(2010, 1, 9, 21, 21, 37, 456), month: Date.UTC(2009, 1, 9, 21, 21, 37, 456), day: Date.UTC(2009, 0, 9, 21, 21, 37, 456),
  ampm: Date.UTC(2009, 0, 5, 21, 21, 37, 456), hour: Date.UTC(2009, 0, 5, 15, 21, 37, 456), minute: Date.UTC(2009, 0, 5, 11, 21, 37, 456),
  second: Date.UTC(2009, 0, 5, 11, 4, 37, 456), ms: Date.UTC(2009, 0, 5, 11, 4, 6, 456),
};
const eraStart = (() => { const d = new Date(probe); d.setUTCFullYear(-5); return d.getTime(); })();
const LEVELS = ['era', 'year', 'month', 'day', 'ampm', 'hour', 'minute', 'second', 'ms'];
// The letters of a range's fields, read from their values (ICU's range
// patterns have widths of their own: its hours are h and K in one digit, H
// and k in two, whatever the main pattern has); null where the value does
// not tell, for the field's other copy or the main pattern to say.
const NAMES = (type, w) => {
  const o = { era: { era: w, year: 'numeric' }, month: { month: w }, weekday: { weekday: w } }[type];
  return o;
};
const nameLetters = (type, value, date) => {
  const L = { era: 'G', month: 'M', weekday: 'E' }[type];
  for (const [w, n] of [['long', 4], ['short', type === 'era' ? 1 : 3], ['narrow', 5]]) {
    const v = new Intl.DateTimeFormat('en', { timeZone: TZ, ...NAMES(type, w) }).formatToParts(date).find((x) => x.type === type).value;
    if (v === value) return L.repeat(n);
  }
  return null;
};
const pad2 = (n) => String(n).padStart(2, '0');
function letters(x, date, hcLetter) {
  const d = new Date(date - 8 * 3600e3);   // PST, the probe's zone in winter
  const ey = d.getUTCFullYear() > 0 ? d.getUTCFullYear() : 1 - d.getUTCFullYear();
  const v = x.value;
  switch (x.type) {
    case 'era': case 'weekday': return nameLetters(x.type, v, date);
    case 'month':
      if (v === String(d.getUTCMonth() + 1)) return 'M';
      if (v === pad2(d.getUTCMonth() + 1)) return 'MM';
      return nameLetters('month', v, date);
    case 'year': return v === String(ey) ? 'y' : v === pad2(ey % 100) ? 'yy' : null;
    case 'day': return v === String(d.getUTCDate()) ? 'd' : v === pad2(d.getUTCDate()) ? 'dd' : null;
    case 'hour': return 'hK'.includes(hcLetter) ? hcLetter : hcLetter + hcLetter;
    case 'minute': return v.length === 1 ? 'm' : v[0] === '0' ? 'mm' : null;
    case 'second': return v.length === 1 ? 's' : v[0] === '0' ? 'ss' : null;
    case 'fractionalSecond': return 'S'.repeat(v.length);
    case 'dayPeriod': return v === 'AM' || v === 'PM' ? 'a' : null;
    case 'timeZoneName': return MAP.timeZoneName[v] || null;
  }
  throw new Error('range field ' + x.type);
}
const FIELD = { weekday: 'Ec', era: 'G', year: 'y', month: 'ML', day: 'd', dayPeriod: 'abB', hour: 'hHkK', minute: 'm', second: 's', fractionalSecond: 'S', timeZoneName: 'zOv' };
function runs(p) {
  const r = {};
  for (let i = 0; i < p.length;) {
    if (p[i] === "'") { const j = p.indexOf("'", i + 1); i = j < 0 ? p.length : j + 1; continue; }
    let j = i; while (j < p.length && p[j] === p[i]) j++;
    for (const [f, ls] of Object.entries(FIELD)) if (ls.includes(p[i]) && !r[f]) r[f] = p.slice(i, j);
    i = j;
  }
  return r;
}
// a pattern with its hours as ICU's range patterns have them
const normH = (p) => p.replace(/'[^']*'|h+|K+|H+|k+/g, (m) => (m[0] === "'" ? m : 'hK'.includes(m[0]) ? m[0] : m[0] + m[0]));
const SEP = ' – ';
function rangePattern(o, p, level) {
  const a = level === 'era' ? eraStart : probe, b = ivDates[level === 'era' ? 'year' : level];
  const f = dtf(o);
  const ps = f.formatRangeToParts(a, b);
  if (ps.every((x) => x.source === 'shared')) return 'S';
  const hcLetter = { h11: 'K', h12: 'h', h23: 'H', h24: 'k' }[f.resolvedOptions().hourCycle || 'h12'];
  const R = runs(p);
  const split = ps.findIndex((x) => x.source === 'endRange');
  const lt = ps.map((x, i) => (x.type === 'literal' ? null : letters(x, i < split ? a : b, hcLetter)));
  const out = ps.map((x, i) => {
    if (x.type === 'literal') return quote(x.value);
    let l = lt[i];
    if (!l) l = lt.find((y, j) => y && ps[j].type === x.type) || R[x.type];
    if (!l) throw new Error('range token ' + x.type + ' ' + x.value + ' ' + JSON.stringify(o));
    return l;
  });
  const str = out.join(''), at = out.slice(0, split).join('').length;
  const P = normH(p);
  if (str === P + SEP + P && at === P.length + SEP.length) return 'F';
  // the fallback of another pattern: that of these options with some of
  // era, year, month, day added (ICU adds them to the skeleton)
  const x = str.slice(at);
  if (str === x + SEP + x && at === x.length + SEP.length) {
    for (let mask = 1; mask < 16; mask++) {
      const o2 = { ...o };
      EXTRA.forEach(([k, v], i) => { if (mask & (1 << i) && o2[k] === undefined) o2[k] = v; });
      if (normH(pattern(o2)) === x) return '+' + mask.toString(16);
    }
  }
  return str.slice(0, at) + '\u0001' + str.slice(at);
}
// a range code as its pattern
function expand(code, o, p) {
  let x;
  if (code === 'F') x = normH(p);
  else if (code[0] === '+') {
    const o2 = { ...o };
    EXTRA.forEach(([k, v], i) => { if (parseInt(code.slice(1), 16) & (1 << i) && o2[k] === undefined) o2[k] = v; });
    x = normH(pattern(o2));
  } else return code;
  return x + SEP + '\u0001' + x;
}
const EXTRA = [['era', 'short'], ['year', 'numeric'], ['month', 'numeric'], ['day', 'numeric']];
const ivList = ['S', 'F'], ivIdx = new Map([['S', 0], ['F', 1]]);
const IV = (s) => { if (!ivIdx.has(s)) { ivIdx.set(s, ivList.length); ivList.push(s); } return code(ivIdx.get(s)); };
// date patterns: era, year, month, day (a time field differing gives one date)
const ivDate = {};
for (const [p, o] of dateOpts) {
  let s = '';
  for (const l of LEVELS) {
    const r = rangePattern(o, p, l);
    if (LEVELS.indexOf(l) > 3) { if (r !== 'S') throw new Error('date pattern, time level ' + p + ' ' + l); continue; }
    s += IV(r);
  }
  ivDate[pidx.get(p)] = s;
}
// time patterns: every level; and whether ICU has interval data for it
// ("found": a date with it is joined with its own range when the day is the
// same, and gets the missing day, month, year, era when one differs)
const ivTime = {};
const yearEra = rangePattern({ year: 'numeric' }, 'y', 'era');
for (const [p, o] of timeOpts) {
  let s = '';
  for (const l of LEVELS) s += IV(rangePattern(o, p, l));
  // with a year, at the era: ICU's fallback adds G, M and d when it has the time's data
  const withYear = { year: 'numeric', ...o };
  const py = pattern(withYear), pg = normH(pattern({ era: 'short', year: 'numeric', month: 'numeric', day: 'numeric', ...o }));
  const r = rangePattern(withYear, py, 'era');
  // 2: no time field ICU's ranges know (O alone): the date's own ranges
  // (a few odd ones, like a second without a minute, fall back on a pattern
  // of their own: taken as 0)
  const found = r === pg + SEP + '\u0001' + pg || expand(r, withYear, py) === pg + SEP + '\u0001' + pg ? 1
    : expand(r, withYear, py) === expand(yearEra, { year: 'numeric' }, 'y') ? 2 : 0;
  ivTime[pidx.get(p)] = s + found;
}

const out = {
  versions: { icu: process.versions.icu, cldr: process.versions.cldr },
  // h11 and h24 are h12 and h23 with the swaps
  B64, pats, date, time: { h12: time.h12, h23: time.h23 }, swaps, weekdayJoin, styles, names, ivList, ivDate, ivTime,
};
process.stdout.write(`// Generated by tools/intl_dtf.js from the ICU ${process.versions.icu} (CLDR ${process.versions.cldr}) of Node ${process.version}.
// English date and time patterns, names and range patterns for Intl.DateTimeFormat.
'use strict';
module.exports = ${JSON.stringify(out)};
`);
