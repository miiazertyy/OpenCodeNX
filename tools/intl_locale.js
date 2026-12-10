// Writes romfs/js/node/internal_intl_locale_data.js: what nxsh's
// Intl.Locale needs, from CLDR's likelySubtags.xml and Node 22's ICU:
//   node tools/intl_locale.js likelySubtags.xml > romfs/js/node/internal_intl_locale_data.js
// likelySubtags.xml is the one of the CLDR that Node 22's ICU has (CLDR 48):
// https://raw.githubusercontent.com/unicode-org/cldr/release-48/common/supplemental/likelySubtags.xml
// (Unicode License v3). Read here as data only. The calendars, week, hour
// cycles, numbering systems, collations, time zones and text direction of
// each region, language and script come from this Node's Intl.Locale.
'use strict';
const fs = require('fs');

if (process.versions.cldr !== '48.0') throw new Error(`this Node's CLDR is ${process.versions.cldr}, not 48.0`);
const xml = fs.readFileSync(process.argv[2], 'utf8');
if (!/unicode-org\/cldr|likelySubtags/.test(xml)) throw new Error('not likelySubtags.xml');

// ── Likely subtags: "Script_REGION:lang,lang;..." for a language alone that
// keeps its code, and "from=lang_Script_REGION,..." for the others ──
const groups = new Map(), other = [];
const langs = new Set();
for (const m of xml.matchAll(/<likelySubtag from="([^"]+)" to="([^"]+)"/g)) {
  const [from, to] = [m[1], m[2]];
  const [l, s, r] = to.split('_');
  if (!s || !r) throw new Error(`likely ${from} ${to}`);
  if (!from.includes('_') && from === l) {
    const k = `${s}_${r}`;
    if (!groups.has(k)) groups.set(k, []);
    groups.get(k).push(from);
  } else other.push(`${from}=${to}`);
  if (from.split('_')[0] !== 'und') langs.add(from.split('_')[0]);
}
const likely = { groups: [...groups].map(([k, v]) => `${k}:${v.join(',')}`).join(';'), other: other.join(',') };

// ── Regions: what a language without data of its own ("xx") gets there ──
const A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ';
const regions = [];
for (const a of A) for (const b of A) regions.push(a + b);
for (const m of xml.matchAll(/_(\d{3})"/g)) if (!regions.includes(m[1])) regions.push(m[1]);
const info = (tag) => {
  const l = new Intl.Locale(tag);
  return { ca: l.calendars.join(' '), week: JSON.stringify(l.weekInfo), hc: l.hourCycles.join(' '), tz: (l.timeZones || []).join(' '), nu: l.numberingSystems.join(' '), co: l.collations.join(' ') };
};
const world = info('xx');
const palette = (list) => { const p = [...new Set(list)]; return [p, (v) => p.indexOf(v)]; };
const regionInfo = new Map(regions.map((r) => [r, info(`xx-${r}`)]));
const [calendars, calIdx] = palette([world.ca, ...[...regionInfo.values()].map((i) => i.ca)]);
const [weeks, weekIdx] = palette([world.week, ...[...regionInfo.values()].map((i) => i.week)]);
const HC = ['h11', 'h12', 'h23', 'h24'];
// region: calendars, week and hour cycle (indexes), and its time zones
const regionData = [], zones = [];
for (const [r, i] of regionInfo) {
  if (i.ca !== world.ca || i.week !== world.week || i.hc !== world.hc) regionData.push(`${r}:${calIdx(i.ca)}:${weekIdx(i.week)}:${HC.indexOf(i.hc)}`);
  if (i.tz) zones.push(`${r}:${i.tz}`);
}

// ── Languages with data of their own: collations, numbering system and
// hour cycles where they differ from the region's ──
const maxRegion = (tag) => new Intl.Locale(tag).maximize().region || '001';
const hcOf = (r) => (regionInfo.get(r) || world).hc;
const langData = [];
const RL = [...regions].sort();
// the scripts each language is written in, by the likely subtags
const scriptsOf = new Map();
for (const m of xml.matchAll(/<likelySubtag from="([^"]+)" to="([^"]+)"/g)) {
  const [l, s] = m[2].split('_');
  for (const x of [l, m[1].split('_')[0]]) {
    if (!scriptsOf.has(x)) scriptsOf.set(x, new Set());
    scriptsOf.get(x).add(s);
  }
  for (const p of m[1].split('_').slice(1)) if (/^[A-Z][a-z]{3}$/.test(p)) scriptsOf.get(m[1].split('_')[0]).add(p);
}
for (const l of [...langs].sort()) {
  if (!Intl.DateTimeFormat.supportedLocalesOf(l).length) continue;
  const i = info(l);
  // exceptions: "REGION.n.nu", "REGION.h.hc", "Script.n.nu", "Script.c.collations"
  const e = [];
  for (const r of RL) {
    const j = info(`${l}-${r}`);
    if (j.nu !== i.nu) e.push(`${r}.n.${j.nu}`);
    if (j.hc !== hcOf(r)) e.push(`${r}.h.${HC.indexOf(j.hc)}`);
    if (j.co !== i.co) throw new Error(`collations of ${l}-${r}`);
  }
  // with a script other than its own, ICU falls back to the root's data
  const own = new Intl.Locale(l).maximize().script;
  for (const sc of [...(scriptsOf.get(l) || [])].sort()) {
    const j = info(`${l}-${sc}`);
    if (j.nu !== (sc === own ? i.nu : 'latn')) e.push(`${sc}.n.${j.nu}`);
    if (j.co !== (sc === own ? i.co : world.co)) e.push(`${sc}.c.${j.co.replace(/ /g, '+')}`);
  }
  const hc = i.hc !== hcOf(maxRegion(l)) ? HC.indexOf(i.hc) : '';
  if (i.co === world.co && i.nu === 'latn' && hc === '' && !e.length) continue;
  langData.push(`${l}:${i.co === world.co ? '' : i.co}:${i.nu === 'latn' ? '' : i.nu}:${hc}:${e.join(',')}`);
}

// ── Scripts written right to left ──
const rtl = [];
for (const a of A) for (const b of A.toLowerCase()) for (const c of A.toLowerCase()) for (const d of A.toLowerCase()) {
  const s = a + b + c + d;
  if (new Intl.Locale(`xx-${s}`).textInfo.direction === 'rtl') rtl.push(s);
}

const data = {
  likely, calendars, weeks: weeks.map((w) => JSON.parse(w)), world: [calIdx(world.ca), weekIdx(world.week), HC.indexOf(world.hc)],
  collations: world.co, regions: regionData.join(';'), zones: zones.join(';'), languages: langData.join(';'), rtl: rtl.join(''),
};
process.stdout.write(`// Generated by tools/intl_locale.js from CLDR 48's likelySubtags.xml and Node 22's ICU
// (CLDR 48), Copyright © Unicode, Inc., under the Unicode License v3 (see LICENSE-unicode.txt).
// The likely subtags and locale facts of Intl.Locale (see internal_intl_locale.js).
'use strict';
module.exports = ${JSON.stringify(data)};
`);
