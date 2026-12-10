// Writes romfs/js/node/internal_intl_tz_data.js: every time zone ICU knows,
// with its UTC offsets over time and its English names, read from the ICU of
// the Node 22 it runs on (about a minute):
//   node tools/intl_tz.js > romfs/js/node/internal_intl_tz_data.js
// The host's /usr/share/zoneinfo must be the same tz release as that ICU
// (process.versions.tz): its files only say where to look for changes and
// give each zone's rule for the future; offsets and names come from ICU.
'use strict';
const fs = require('fs');
const ZI = '/usr/share/zoneinfo/';
const log = (...a) => process.stderr.write(a.join(' ') + '\n');

// ── Rules: the footer of a TZif file, "std offset [dst [offset] [,start[/time],end[/time]]]" ──
function parseRule(s) {
  const m = /^(<[^>]*>|[A-Za-z]+)([+-]?[\d:]+)(?:(<[^>]*>|[A-Za-z]+)([+-]?[\d:]+)?(?:,([^,/]+)(?:\/([+-]?[\d:]+))?,([^,/]+)(?:\/([+-]?[\d:]+))?)?)?$/.exec(s);
  if (!m) return null;
  const secs = (t) => { const neg = t[0] === '-'; const p = t.replace(/^[+-]/, '').split(':').map(Number); const v = p[0] * 3600 + (p[1] || 0) * 60 + (p[2] || 0); return neg ? -v : v; };
  const std = -secs(m[2]);
  if (!m[3]) return { std };
  const dst = m[4] ? -secs(m[4]) : std + 3600;
  const date = (d) => {
    if (d[0] === 'M') { const [mo, w, wd] = d.slice(1).split('.').map(Number); return { kind: 'M', mo, w, wd }; }
    if (d[0] === 'J') return { kind: 'J', n: +d.slice(1) };
    return { kind: 'n', n: +d };
  };
  return { std, dst, start: date(m[5]), startTime: m[6] ? secs(m[6]) : 7200, end: date(m[7]), endTime: m[8] ? secs(m[8]) : 7200 };
}
const DAY = 86400;
const day0 = (y, m) => Math.round(Date.UTC(y, m, 1) / 864e5);
function ruleDay(r, y) {
  const leap = (y % 4 === 0 && y % 100 !== 0) || y % 400 === 0;
  if (r.kind === 'J') return day0(y, 0) + r.n - 1 + (leap && r.n >= 60 ? 1 : 0);
  if (r.kind === 'n') return day0(y, 0) + r.n;
  const first = day0(y, r.mo - 1);
  const wd1 = (((first + 4) % 7) + 7) % 7;
  let d = first + ((r.wd - wd1 + 7) % 7) + (r.w - 1) * 7;
  if (r.w === 5) { const next = day0(y, r.mo); while (d >= next) d -= 7; }
  return d;
}
function yearTransitions(r, y) {
  if (r.dst === undefined) return [];
  const s = ruleDay(r.start, y) * DAY + r.startTime - r.std;
  const e = ruleDay(r.end, y) * DAY + r.endTime - r.dst;
  return [[s, r.dst], [e, r.std]].sort((p, q) => p[0] - q[0]);
}
function ruleOffset(r, t) {
  if (r.dst === undefined) return r.std;
  const y = new Date(t * 1000).getUTCFullYear();
  let off = null;
  for (const yy of [y - 1, y, y + 1]) for (const [tt, o] of yearTransitions(r, yy)) if (tt <= t) off = o;
  if (off === null) throw new Error('rule');
  return off;
}

// ── Ids: the tz names, Java's three letters, SystemV, the Etc/GMT ones ──
const zi = fs.readFileSync(ZI + 'tzdata.zi', 'utf8');
const ver = /# version (\S+)/.exec(zi)[1];
if (ver !== process.versions.tz) throw new Error(`zoneinfo is ${ver}, ICU's is ${process.versions.tz}`);
const cands = new Set();
for (const line of zi.split('\n')) {
  const w = line.split(/\s+/);
  if (w[0] === 'Z') cands.add(w[1]);
  if (w[0] === 'L') cands.add(w[2]);
}
const AZ = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ';
for (const a of AZ) for (const b of AZ) for (const c of AZ) cands.add(a + b + c);
for (const s of ['AST4', 'AST4ADT', 'CST6', 'CST6CDT', 'EST5', 'EST5EDT', 'HST10', 'MST7', 'MST7MDT', 'PST8', 'PST8PDT', 'YST9', 'YST9YDT'])
  cands.add('SystemV/' + s);
for (const s of ['UTC', 'GMT', 'UCT', 'Zulu', 'Universal', 'Greenwich', 'GMT0', 'GMT+0', 'GMT-0', 'Etc/Unknown', 'Factory'])
  cands.add(s);
for (let h = -14; h <= 14; h++) cands.add('Etc/GMT' + (h < 0 ? '' : '+') + h), cands.add('GMT' + (h < 0 ? '' : '+') + h);
const resolve = (id) => { try { return new Intl.DateTimeFormat('en', { timeZone: id }).resolvedOptions().timeZone; } catch { return null; } };
const canon = new Map();
for (const c of cands) { const r = resolve(c); if (r) canon.set(c, r); }
const canonical = [...new Set(canon.values())].sort();
const fileOf = new Map();
for (const [, r] of canon) if (!fileOf.has(r) && fs.existsSync(ZI + r)) fileOf.set(r, r);
for (const [id, r] of canon) if (!fileOf.has(r) && fs.existsSync(ZI + id) && fs.statSync(ZI + id).isFile()) fileOf.set(r, id);
function tzif(path) {
  const b = fs.readFileSync(path);
  if (b.toString('latin1', 0, 4) !== 'TZif') throw new Error(path);
  const hdr = (o) => [0, 1, 2, 3, 4, 5].map((i) => b.readInt32BE(o + 20 + 4 * i));
  let [isut, isstd, leap, timecnt, typecnt, charcnt] = hdr(0);
  const o = 44 + timecnt * 5 + typecnt * 6 + charcnt + leap * 8 + isstd + isut;
  [isut, isstd, leap, timecnt, typecnt, charcnt] = hdr(o);
  let p = o + 44;
  const times = []; for (let i = 0; i < timecnt; i++) times.push(Number(b.readBigInt64BE(p + 8 * i)));
  p += timecnt * 9 + typecnt * 6 + charcnt + leap * 12 + isstd + isut;
  return { times, footer: b.toString('latin1', p).replace(/^\n|\n$/g, '') };
}
log('zones', canonical.length);

// ── Offsets: ICU's, found weekly and at the TZif's transitions, to the second ──
const START = Date.UTC(1800, 0, 1) / 1000, END = Date.UTC(2200, 0, 1) / 1000, WEEK = 7 * DAY;
const parseOff = (s) => {
  const m = /^GMT(?:([+-])(\d\d):(\d\d)(?::(\d\d))?)?$/.exec(s);
  if (!m) throw new Error('offset ' + s);
  return m[1] ? (m[1] === '-' ? -1 : 1) * (+m[2] * 3600 + +m[3] * 60 + +(m[4] || 0)) : 0;
};
const offs = {};
for (const z of canonical) {
  const f = new Intl.DateTimeFormat('en', { timeZone: z, timeZoneName: 'longOffset' });
  const off = (s) => parseOff(f.formatToParts(s * 1000).find((p) => p.type === 'timeZoneName').value);
  const pts = new Set();
  for (let s = START; s <= END; s += WEEK) pts.add(s);
  const tz = fileOf.has(z) ? tzif(ZI + fileOf.get(z)) : null;
  if (tz) for (const t of tz.times) if (t > START - WEEK && t < END) { pts.add(t); pts.add(t - 1); }
  const S = [...pts].sort((a, b) => a - b);
  const trans = [];
  let prev = off(S[0] - 400 * DAY);
  const first = prev;
  for (let i = 1; i < S.length; i++) {
    const o = off(S[i]);
    if (o === prev) continue;
    let lo = S[i - 1], hi = S[i];
    while (hi - lo > 1) { const mid = Math.floor((lo + hi) / 2); if (off(mid) === prev) lo = mid; else hi = mid; }
    if (off(hi) !== o) throw new Error('two changes ' + z + ' ' + hi);
    trans.push([hi, o]);
    prev = o;
  }
  // the rule for the rest: the TZif's footer; SystemV zones have no file
  let footer = tz ? tz.footer : null;
  if (!footer) {
    const lo = Math.min(first, ...trans.slice(-2).map((x) => x[1]));
    for (const cand of [`X${-first / 3600}`, ...['M4.5.0,M10.5.0', 'M3.2.0,M11.1.0', 'M4.1.0,M10.5.0'].map((r) => `X${-lo / 3600}Y,${r}`)]) {
      const r = parseRule(cand);
      if (r && [30, 200, 300].every((d) => ruleOffset(r, END - d * DAY) === off(END - d * DAY))) { footer = cand; break; }
    }
    if (!footer) throw new Error('no rule for ' + z);
  }
  const rule = parseRule(footer);
  if (!rule) throw new Error("rule " + z + " " + JSON.stringify(footer));
  // keep the transitions before the first one from which the rule gives them all
  const effFrom = (k) => {
    const cut = k < trans.length ? trans[k][0] : (trans.length ? trans[trans.length - 1][0] + 1 : START);
    const eff = []; let p = k > 0 ? trans[k - 1][1] : first;
    if (rule.dst === undefined) return rule.std === p ? eff : null;
    for (let y = new Date(cut * 1000).getUTCFullYear() - 1; y < 2200; y++)
      for (const x of yearTransitions(rule, y)) if (x[0] >= cut && x[0] < END && x[1] !== p) { eff.push(x); p = x[1]; }
    return eff;
  };
  let k = trans.length;
  while (k > 0) {
    const [t, o] = trans[k - 1];
    if (ruleOffset(rule, t) !== o || ruleOffset(rule, t - 1) !== (k > 1 ? trans[k - 2][1] : first)) break;
    k--;
  }
  while (k <= trans.length && JSON.stringify(effFrom(k)) !== JSON.stringify(trans.slice(k))) k++;
  if (k > trans.length) throw new Error('rule never fits ' + z + ' ' + footer);
  for (let i = 0; i < 300; i++) {
    const t = Math.floor(END + Math.random() * (8.64e12 - END));
    if (ruleOffset(rule, t) !== off(t)) throw new Error('far future ' + z + ' ' + t);
  }
  offs[z] = { first, trans: trans.slice(0, k), footer, rule, cutRule: k < trans.length ? trans[k][0] : undefined };
}
log('offsets done');
const offAt = (z, t) => {
  const o = offs[z]; let v = o.first;
  for (const [tt, vv] of o.trans) if (tt <= t) v = vv; else break;
  if (o.rule.dst !== undefined && o.cutRule !== undefined && t >= o.cutRule) return ruleOffset(o.rule, t);
  return v;
};

// ── Names: short, long, shortGeneric, longGeneric, and when they change ──
const STYLES = ['short', 'long', 'shortGeneric', 'longGeneric'];
const SEP = '\u0001';
const MONTH = 30 * DAY, R184 = 184 * DAY;
const names = {};
for (const z of canonical) {
  const fs4 = STYLES.map((s) => new Intl.DateTimeFormat('en', { timeZone: z, timeZoneName: s }));
  const name = (t) => fs4.map((f) => { const p = f.formatToParts(t * 1000); return p[p.length - 1].value; }).join(SEP);
  const pts = new Set();
  for (let s = START; s <= END; s += MONTH) pts.add(s);
  const o = offs[z];
  const trans = o.trans.map((x) => x[0]);
  const cut = o.trans.length ? o.trans[o.trans.length - 1][0] : START;
  if (o.rule.dst !== undefined) for (let y = new Date(cut * 1000).getUTCFullYear() - 1; y < 2200; y++) for (const x of yearTransitions(o.rule, y)) trans.push(x[0]);
  for (const t of trans) for (const d of [0, -1, R184, -R184, R184 + 1, -R184 - 1, R184 - 1, 1 - R184]) if (t + d > START && t + d < END) pts.add(t + d);
  const S = [...pts].sort((a, b) => a - b);
  const ch = [[-Infinity, name(S[0])]];
  let prev = ch[0][1];
  for (let i = 1; i < S.length; i++) {
    const n = name(S[i]);
    if (n === prev) continue;
    let lo = S[i - 1], hi = S[i];
    while (hi - lo > 1) { const mid = Math.floor((lo + hi) / 2); if (name(mid) === prev) lo = mid; else hi = mid; }
    const nh = name(hi);
    ch.push([hi, nh]);
    if (nh !== n) { i--; S[i] = hi; }   // another change before S[i + 1]
    prev = nh;
  }
  names[z] = ch;
}
log('names done');

// ── The model for the far end (see internal_intl_dtf.js): names by the rule's
// standard or daylight time; a zone not its metazone's golden one shows the
// partial location name ("Central Time (Knox, Indiana)") while the golden
// zone's offset at the same wall time differs. Zones on permanent daylight
// time (perm) count as standard time plus an hour of daylight saving, as ICU
// does. Each zone's explicit names stop where the model takes over.
const Rz = {};
for (const z of canonical) {
  const o = offs[z], rule = o.rule;
  const cut = o.trans.length ? o.trans[o.trans.length - 1][0] : -Infinity;   // the last kept transition
  const rt = [];
  let p = o.trans.length ? o.trans[o.trans.length - 1][1] : o.first;
  if (rule.dst !== undefined) for (let y = new Date(Math.max(cut, -1e10) * 1000).getUTCFullYear() - 1; y <= 2200; y++)
    for (const [t, v] of yearTransitions(rule, y)) if (t > cut && v !== p) { rt.push([t, v]); p = v; }
  rt.unshift([Math.max(cut, -1e12), o.trans.length ? o.trans[o.trans.length - 1][1] : o.first]);
  Rz[z] = { rule, cut, rt };
}
const lastAt = (rt, t, wall) => {
  let lo = 0, hi = rt.length - 1, v = null;
  while (lo <= hi) { const m = (lo + hi) >> 1; if (rt[m][0] + (wall ? rt[m][1] : 0) <= t) { v = rt[m][1]; lo = m + 1; } else hi = m - 1; }
  if (v === null && rt[0][0] === -1e12) v = rt[0][1];   // no transitions before the rule's
  if (v === null) throw new Error('before the rule ' + t);
  return v;
};
const stateAt = (z, t) => { const { rule, rt } = Rz[z]; if (rule.dst === undefined) return [rule.std, false]; const v = lastAt(rt, t, false); return [v, v === rule.dst]; };
const wallAt = (z, W) => { const { rule, rt } = Rz[z]; if (rule.dst === undefined) return [rule.std, false]; const v = lastAt(rt, W, true); return [v, v === rule.dst]; };
const tail = {};
for (const z of canonical) {
  const { rule, cut, rt } = Rz[z];
  const ch = names[z];
  const tup = {};
  let partial = null, perm = 0;
  const model = (t, g) => {
    const [off, dst] = stateAt(z, t);
    const spec = tup[dst ? 'dst' : 'std'];
    if (!spec) return null;
    let gn = spec[2] + SEP + spec[3];
    if (g) {
      const [, gdst] = wallAt(g, t + off);
      const raw = rule.std - perm, sav = dst ? rule.dst - rule.std : perm;
      const gr = Rz[g].rule, graw = gr.std, gsav = gdst ? gr.dst - gr.std : 0;
      if (raw !== graw || sav !== gsav) gn = partial;
    }
    return spec[0] + SEP + spec[1] + SEP + gn;
  };
  // the names of the last years before 2200
  const recent = ch.filter((x) => x[0] > END - 3 * 365 * DAY);
  for (const [t, n] of recent) {
    const s = n.split(SEP), [, dst] = stateAt(z, t);
    if (/\(/.test(s[2] + s[3])) { partial = s[2] + SEP + s[3]; continue; }
    tup[dst ? 'dst' : 'std'] = s;
  }
  if (!recent.length) { const s = ch[ch.length - 1][1].split(SEP); tup.std = s; tup.dst = s; }
  // golden zone candidates: the same generic name, and no partial names of their own
  const gold = [];
  if (partial) for (const g of canonical) {
    if (g === z) continue;
    const gn = names[g][names[g].length - 1][1].split(SEP);
    if (!(tup.std && gn[3] === tup.std[3]) || names[g].slice(-8).some((x) => /\(/.test(x[1].split(SEP)[3]))) continue;
    gold.push(g);
  }
  let best = null;
  for (const pm of rule.dst === undefined && partial ? [0, 3600] : [0]) {
    perm = pm;
    for (const g of partial ? gold : [null]) {
      const ok = (from) => {
        const t0 = ch[from][0];
        if (t0 < cut || (g && t0 < Rz[g].cut)) return false;
        if (model(t0, g) !== ch[from][1]) return false;
        // the model's events after t0: the rule's transitions, the golden zone's at the same wall time
        const evs = new Set(rt.slice(1).filter((x) => x[0] > t0).map((x) => x[0]));
        if (g) for (const [T, b] of Rz[g].rt.slice(1)) for (const off of [rule.std, rule.dst ?? rule.std]) { const t = T + b - off; if (t > t0 && t < END) evs.add(t); }
        const mch = [];
        let cur = ch[from][1];
        for (const t of [...evs].filter((t) => t < END).sort((a, b) => a - b)) { const n = model(t, g); if (n !== cur) { mch.push([t, n]); cur = n; } }
        return JSON.stringify(mch) === JSON.stringify(ch.slice(from + 1));
      };
      let from = ch.findIndex((x) => x[0] >= Math.max(cut, g ? Rz[g].cut : -Infinity));
      if (from < 0) from = ch.length - 1;
      while (from < ch.length && !ok(from)) from++;
      if (from < ch.length && (!best || from < best.from)) best = { from, g, perm: pm };
    }
  }
  if (!best) throw new Error('no model for ' + z);
  tail[z] = best;
}
log('model done');

// After 9999-12-31 23:59 UTC ICU has no metazones: specific names fall back
// on the GMT format (zone-specific ones stay), generic ones on the location.
// The names there, for standard and daylight time.
const FAR = Date.UTC(9999, 11, 31, 23, 59) / 1000;
const far = {};
for (const z of canonical) {
  const fs4 = STYLES.map((st) => new Intl.DateTimeFormat('en', { timeZone: z, timeZoneName: st }));
  const name = (t) => fs4.map((f) => { const p = f.formatToParts(t * 1000); return p[p.length - 1].value; });
  const rule = offs[z].rule, out = {};
  for (let k = 0; k < 50; k++) {
    const t = FAR + k * 15 * DAY;
    out[rule.dst !== undefined && ruleOffset(rule, t) === rule.dst ? 'dst' : 'std'] = [t, name(t)];
  }
  if (!out.dst) out.dst = out.std;
  if (!out.std) out.std = out.dst;
  far[z] = out;
}
log('far names done');

// ── Encoding ──
// Numbers: base 32, the last digit from T, the others from C.
const T = '0123456789abcdefghijklmnopqrstuv', C = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ!#$%&*', T32 = T;
const vint = (n) => { if (n < 0 || !Number.isSafeInteger(n)) throw new Error('vint ' + n); let s = T[n % 32]; n = Math.floor(n / 32); while (n > 0) { s = C[n % 32] + s; n = Math.floor(n / 32); } return s; };
const zz = (n) => (n < 0 ? -2 * n - 1 : 2 * n);
const tcode = (dt) => (dt % 60 === 0 ? vint(zz(dt / 60) * 2) : vint(zz(dt) * 2 + 1));
const gmt = (off, long) => {
  const s = off < 0 ? '-' : '+', a = Math.abs(off), h = Math.floor(a / 3600), m = Math.floor(a / 60) % 60, sec = a % 60;
  if (long) return 'GMT' + s + String(h).padStart(2, '0') + ':' + String(m).padStart(2, '0') + (sec ? ':' + String(sec).padStart(2, '0') : '');
  return 'GMT' + s + h + (m || sec ? ':' + String(m).padStart(2, '0') : '') + (sec ? ':' + String(sec).padStart(2, '0') : '');
};
const strs = new Map([['', 0]]), tuples = new Map();
const Sx = (s) => { if (!strs.has(s)) strs.set(s, strs.size); return strs.get(s); };
const tup = (parts) => { const k = parts.map(Sx).join(','); if (!tuples.has(k)) tuples.set(k, tuples.size); return tuples.get(k); };
// '' stands for the GMT format of the offset
const tupleAt = (z, t, n) => { const off = offAt(z, t); return tup(n.split(SEP).map((s, i) => (s === gmt(off, i % 2 === 1) ? '' : s))); };
const zones = {};
for (const z of canonical) {
  const o = offs[z], ch = names[z], tl = tail[z];
  const offList = [...new Set([o.first, ...o.trans.map((x) => x[1])])];
  let s = o.footer + ';' + offList.map((v) => vint(zz(v))).join('') + ';' + vint(offList.indexOf(o.first)) + ';';
  const ex = ch.slice(0, tl.from + 1);
  const tl0 = ex.map(([t, n], i) => tupleAt(z, i ? t : -1e12, n));
  const local = [...new Set(tl0)];
  s += local.map(vint).join('') + ';' + vint(local.indexOf(tl0[0])) + ';';
  // one list of events: time, then (offset index + 1 or 0) * (tuples + 1) + (tuple index + 1 or 0)
  const ev = new Map();
  for (const [t, v] of o.trans) ev.set(t, [offList.indexOf(v) + 1, 0]);
  ex.forEach(([t], i) => { if (!i) return; const e = ev.get(t) || [0, 0]; e[1] = local.indexOf(tl0[i]) + 1; ev.set(t, e); });
  let prev = null;
  for (const t of [...ev.keys()].sort((x, y) => x - y)) {
    const [a1, b1] = ev.get(t);
    s += (prev === null ? tcode(t) : tcode(t - prev)) + vint(a1 * (local.length + 1) + b1);
    prev = t;
  }
  // where the rule takes over the offsets: after the last kept transition
  const lastKept = o.trans.length ? o.trans[o.trans.length - 1][0] : 0;
  s += ';' + (o.cutRule !== undefined ? tcode(o.cutRule - lastKept) : '');
  // the model's names: standard and daylight time, the partial generic names; the golden zone; permanent daylight time
  const after = ch.slice(tl.from), tt = { std: null, dst: null, partial: null };
  for (const [t, n] of after) {
    const off = offAt(z, t), dst = o.rule.dst !== undefined ? off === o.rule.dst : !!tl.perm;
    const p = n.split(SEP);
    if (tl.g && /\(/.test(p[3])) { tt.partial = [p[2], p[3]]; continue; }
    tt[dst ? 'dst' : 'std'] = tupleAt(z, t, n);
  }
  if (tt.std === null) tt.std = tt.dst;
  if (tt.dst === null) tt.dst = tt.std;
  s += ';' + vint(tt.std) + vint(tt.dst) + (tl.g ? vint(tup(['', '', ...tt.partial])) : '') + ';' + (tl.g || '');
  const fr = far[z];
  s += ';' + vint(tupleAt(z, fr.std[0], fr.std[1].join(SEP))) + vint(tupleAt(z, fr.dst[0], fr.dst[1].join(SEP)));
  s += tl.perm ? ';' + tl.perm / 60 : '';
  zones[z] = s;
}
const ids = {};
for (const [id, r] of canon) if (id !== r) ids[id] = r;
const strList = [...strs.keys()];
if (strList.some((x) => x.includes('|'))) throw new Error('| in a name');

// Check the names the runtime will give (its model, as in
// internal_intl_dtf.js) against ICU's, from 2200 to the end of time.
{
  // the golden zone's offset at wall time W, as wallOffset does
  const gwall = (g, W) => {
    const o = offs[g], n = o.trans.length;
    const lastKept = n ? o.trans[n - 1][0] : -Infinity, lastOff = n ? o.trans[n - 1][1] : o.first;
    let v = lastKept + lastOff <= W ? lastOff : null;
    if (o.rule.dst !== undefined) {
      const y = new Date(W * 1000).getUTCFullYear();
      for (let yy = y - 1; yy <= y + 1; yy++) for (const [T, oo] of yearTransitions(o.rule, yy)) if (T > lastKept && T + oo <= W) v = oo;
    }
    return v === null ? offAt(g, W - lastOff) : v;
  };
  const tupleStrs = [...tuples.keys()].map((k) => k.split(',').map((i) => [...strs.keys()][+i]));
  let bad = 0;
  for (const z of canonical) {
    const fs4 = STYLES.map((st) => new Intl.DateTimeFormat('en', { timeZone: z, timeZoneName: st }));
    const name = (t) => fs4.map((f) => { const p = f.formatToParts(t * 1000); return p[p.length - 1].value; }).join(SEP);
    const { rule } = Rz[z], tl = tail[z];
    const f = zones[z].split(';');
    const T = (str, i) => { let n = 0, k = 0; let c; for (;;) { c = str[k++]; const v = C.indexOf(c); if (v < 0) break; n = n * 32 + v; } n = n * 32 + T32.indexOf(c); return i ? [n, str.slice(k)] : n; };
    const ints = (str) => { const out = []; while (str) { const [n, r] = T(str, 1); out.push(n); str = r; } return out; };
    const [ts, td, tp] = ints(f[7]), [fs, fd] = ints(f[9]);
    for (let i = 0; i < 100; i++) {
      const t = i < 50 ? Math.floor(END + Math.random() * (FAR - END)) : Math.floor(FAR + Math.random() * (8.64e12 - FAR));
      const off = offAt(z, t);
      const dst = rule.dst !== undefined && off === rule.dst;
      let want;
      if (t >= FAR) want = tupleStrs[dst ? fd : fs];
      else {
        want = tupleStrs[dst ? td : ts].slice();
        if (tl.g) {
          const gr0 = Rz[tl.g].rule, gdst = gr0.dst !== undefined && gwall(tl.g, t + off) === gr0.dst;
          const raw = rule.std - tl.perm, sav = dst ? rule.dst - rule.std : tl.perm;
          const gr = Rz[tl.g].rule;
          if (raw !== gr.std || sav !== (gdst ? gr.dst - gr.std : 0)) want = [want[0], want[1], tupleStrs[tp][2], tupleStrs[tp][3]];
        }
      }
      want = want.map((x, j) => x || gmt(off, j % 2 === 1)).join(SEP);
      if (want !== name(t)) { bad++; if (bad < 10) log('names', z, t, JSON.stringify(want), JSON.stringify(name(t))); }
    }
  }
  if (bad) throw new Error(bad + ' names differ');
}

const data = {
  version: process.versions.tz,
  strings: strList.join('|'),
  tuples: [...tuples.keys()].map((k) => k.split(',').map(Number).map(vint).join('')).join(','),
  zones, ids,
};
process.stdout.write(`// Generated by tools/intl_tz.js from the ICU ${process.versions.icu} (tz ${process.versions.tz}) of Node ${process.version}.
// Time zones: offsets over time and English names (see internal_intl_dtf.js).
'use strict';
module.exports = ${JSON.stringify(data)};
`);
