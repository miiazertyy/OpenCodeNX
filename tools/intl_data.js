// Writes romfs/js/node/internal_intl_data.js: the English (en) data nxsh's
// Intl needs, read from the ICU (CLDR) data of the Node 22 it runs on.
//   node tools/intl_data.js > romfs/js/node/internal_intl_data.js
// Run it with the Node 22 the output is compared with; the file says which
// ICU and CLDR it came from.
'use strict';

const en = (o) => new Intl.NumberFormat('en', o);
const out = {};
out.versions = { icu: process.versions.icu, cldr: process.versions.cldr, unicode: process.versions.unicode };

// Currencies: code -> [fraction digits, symbol, narrow symbol, name (one), name (other)];
// a symbol equal to the code, and a narrow symbol equal to the symbol, are left empty.
// Every code ICU knows something of: the current ones (Intl.supportedValuesOf)
// and the others (old currencies, XXX and the like).
{
  const cur = {};
  const part = (c, o, n) => en({ style: 'currency', currency: c, ...o }).formatToParts(n).find((p) => p.type === 'currency').value;
  const current = new Set(Intl.supportedValuesOf('currency'));
  const A = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ';
  for (const a of A) for (const b of A) for (const z of A) {
    const c = a + b + z;
    const digits = en({ style: 'currency', currency: c }).resolvedOptions().maximumFractionDigits;
    const sym = part(c, {}, 1), narrow = part(c, { currencyDisplay: 'narrowSymbol' }, 1);
    const whole = { currencyDisplay: 'name', minimumFractionDigits: 0, maximumFractionDigits: 0 };
    const one = part(c, whole, 1), other = part(c, whole, 2);
    if (!current.has(c) && digits === 2 && sym === c && narrow === c && one === c && other === c) continue;
    cur[c] = [digits, sym === c ? '' : sym, narrow === sym ? '' : narrow, one, other === one ? '' : other];
  }
  out.currencies = cur;
}

// Units: unit -> [short one, short other, narrow one, narrow other, long one, long other]
// patterns ({0} is the number); per[unit] -> what "x-per-unit" puts after x's
// pattern, by display; perSpecial: the x-per-y that are units of their own.
{
  const units = Intl.supportedValuesOf('unit');
  const D = ['short', 'narrow', 'long'];
  const pat = (u, d, n) => en({ style: 'unit', unit: u, unitDisplay: d }).formatToParts(n)
    .map((p) => p.type === 'integer' ? '{0}' : p.value).join('');
  const simple = {}, per = {}, special = {};
  for (const u of units) simple[u] = D.flatMap((d) => [pat(u, d, 1), pat(u, d, 2)]);
  for (const b of units) {
    per[b] = D.map((d, i) => {
      const s1 = pat('acre-per-' + b, d, 1).slice(simple.acre[2 * i].length);
      const s2 = pat('acre-per-' + b, d, 2).slice(simple.acre[2 * i + 1].length);
      if (s1 !== s2) throw new Error('per suffix depends on the plural: ' + b);
      return s1;
    });
  }
  for (const a of units) for (const b of units) {
    const got = D.flatMap((d) => [pat(a + '-per-' + b, d, 1), pat(a + '-per-' + b, d, 2)]);
    const guess = D.flatMap((d, i) => [1, 2].map((k, j) =>
      a === 'percent' && d !== 'long' ? simple[a][2 * i + j] : simple[a][2 * i + j] + per[b][i]));
    if (got.join('\0') !== guess.join('\0')) special[a + '-per-' + b] = got;
  }
  out.units = simple;
  out.per = per;
  out.perSpecial = special;
}

// Numbering systems with ten digits of their own: name -> digits 0 to 9.
{
  const nu = {};
  for (const n of Intl.supportedValuesOf('numberingSystem')) {
    let digits;
    try { digits = [...new Intl.NumberFormat('en-u-nu-' + n, { useGrouping: false }).format(1234567890)]; } catch { continue; }
    if (new Intl.NumberFormat('en-u-nu-' + n).resolvedOptions().numberingSystem !== n || digits.length !== 10) continue;
    const d = [digits[9], ...digits.slice(0, 9)].join('');
    if (n !== 'latn') nu[n] = d;
  }
  out.digits = nu;
}

// Locale aliases (UTS 35), as ICU applies them in Intl.getCanonicalLocales,
// found by asking it: languages (two and three letters), sign languages by
// region, regions (one replacement, or one by language when the old region
// is now several), scripts, variants, and the values of -u- keywords.
{
  const gcl = (t) => { try { return Intl.getCanonicalLocales(t)[0]; } catch { return null; } };
  const A = 'abcdefghijklmnopqrstuvwxyz';
  const codes = [];
  for (const a of A) for (const b of A) {
    codes.push(a + b);
    for (const c of A) codes.push(a + b + c);
  }
  const al = { lang: {}, langRegion: {}, region: {}, regionByLang: {}, script: {}, variant: {}, langVariant: {}, u: {} };
  // "-x-q" keeps V8 from returning a bare two-letter code as it is
  for (const l of codes) {
    const c = gcl(l + '-x-q');
    if (c && c !== l + '-x-q') al.lang[l] = c.slice(0, -4);
  }
  const L = (l) => al.lang[l] || l;
  const regions = [];
  for (const a of A) for (const b of A) regions.push((a + b).toUpperCase());
  for (let n = 0; n < 1000; n++) regions.push(String(n).padStart(3, '0'));
  for (const r of regions) {
    const c = gcl('und-' + r);
    if (c !== 'und-' + r) al.region[r] = c.slice(4);
    for (const l of ['sgn']) {
      const d = gcl(l + '-' + r);
      if (d !== l + '-' + (al.region[r] || r)) al.langRegion[l + '-' + r] = d;
    }
  }
  const sample = ['ru', 'uk', 'hy', 'az', 'ka', 'sk', 'sr', 'hr', 'sl', 'nl', 'pap', 'ar', 'mh', 'ch', 'en', 'fr', 'uz', 'tg'];
  for (const [r, v] of Object.entries(al.region)) {
    if (sample.every((l) => gcl(l + '-' + r + '-x-q') === L(l) + '-' + v + '-x-q')) continue;
    const by = {};
    for (const l of codes) {
      if (L(l).includes('-') || al.langRegion[l + '-' + r]) continue;
      const c = gcl(l + '-' + r + '-x-q');
      if (c !== L(l) + '-' + v + '-x-q') by[l] = c.slice(0, -4).split('-').pop();
    }
    if (Object.keys(by).length) al.regionByLang[r] = by;
  }
  for (const a of A) for (const b of A) for (const c of A) for (const d of A) {
    const sc = a.toUpperCase() + b + c + d;
    const r = gcl('und-' + sc);
    if (r !== 'und-' + sc) al.script[sc] = r.slice(4);
  }
  // Variants: CLDR's variant aliases and the language aliases with a
  // variant; what ICU makes of each, alone and after every language.
  const variants = ['aaland', 'arevela', 'arevmda', 'heploc', 'polytoni', 'posix', 'bokmal', 'nynorsk', 'hakka',
    'xiang', 'guoyu', 'lojban', 'gaulish', 'saaho', 'colb1945', 'luna1918', 'petr1708', 'baku1926'];
  for (const v of variants) {
    const g = gcl('und-' + v).slice(3);
    al.variant[v] = g;
    for (const l of codes) {
      if (L(l).includes('-')) continue;
      const c = gcl(l + '-' + v + '-x-q');
      if (c !== L(l) + g + '-x-q') al.langVariant[l + '-' + v] = c.slice(0, -4);
    }
  }
  // -u- keyword values: candidates for each key, three- and four-letter
  // time zones, and five-letter ones after a region code.
  const cand = {
    ca: [...Intl.supportedValuesOf('calendar'), 'islamicc', 'ethiopic-amete-alem', 'gregorian', 'islamic-civil'],
    co: ['dictionary', 'gb2312han', 'phonebook', 'traditional', 'big5han', 'direct', 'pinyin', 'stroke'],
    ks: ['primary', 'secondary', 'tertiary', 'quaternary', 'quarternary', 'identical', 'level1'],
    ms: ['imperial', 'uksystem', 'metric', 'ussystem'],
    ka: ['noignore', 'shifted'], kf: ['upper', 'lower', 'false', 'yes', 'no'],
    kb: ['yes', 'no', 'true', 'false'], kc: ['yes', 'no'], kh: ['yes', 'no'], kk: ['yes', 'no'], kn: ['yes', 'no'],
    kv: ['space', 'punct', 'symbol', 'currency'], nu: ['traditional', 'finance', 'native', 'traditio'],
    tz: ['cuba', 'egypt', 'eire', 'est', 'gmt0', 'hongkong', 'hst', 'iceland', 'iran', 'israel', 'jamaica', 'japan',
      'libya', 'mst', 'navajo', 'poland', 'portugal', 'prc', 'roc', 'rok', 'turkey', 'uct', 'usnavajo', 'zulu', 'utc', 'gmt',
      'est5edt', 'cst6cdt', 'mst7mdt', 'pst8pdt', 'utcw05', 'utcw07', 'utcw10'],
  };
  for (const a of A) for (const b of A) for (const c of A) {
    cand.tz.push(a + b + c);
    for (const d of A) cand.tz.push(a + b + c + d);
  }
  const cc = regions.filter((r) => /^[A-Z]{2}$/.test(r) && !al.region[r]).map((r) => r.toLowerCase());
  for (const r of cc) for (const a of A) for (const b of A) for (const c of A) cand.tz.push(r + a + b + c);
  // subdivisions (sd, and rg the same): a region and one or two letters or
  // digits, or three digits
  cand.sd = [];
  const AN = A + '0123456789';
  for (const r of cc) {
    for (const a of AN) {
      cand.sd.push(r + a);
      for (const b of AN) cand.sd.push(r + a + b);
    }
    for (let n = 0; n < 1000; n++) cand.sd.push(r + String(n).padStart(3, '0'));
  }
  for (const [k, vals] of Object.entries(cand)) {
    for (const v of vals) {
      const c = gcl(`und-u-${k}-${v}`);
      if (c !== null && c !== `und-u-${k}-${v}`) (al.u[k] = al.u[k] || {})[v] = c === 'und-u-' + k ? 'true' : c.slice(7 + k.length);
    }
  }
  out.aliases = al;
}

// The values Intl.supportedValuesOf lists that the data above does not give.
{
  const nu = [...Object.keys(out.digits), 'latn'].sort();
  if (nu.join() !== Intl.supportedValuesOf('numberingSystem').join()) throw new Error('numbering systems');
  out.values = {};
  for (const k of ['calendar', 'collation', 'currency', 'timeZone']) out.values[k] = Intl.supportedValuesOf(k);
}

process.stdout.write(`// The English (en) data of nxsh's Intl (internal_intl.js), from ICU ${out.versions.icu}
// (CLDR ${out.versions.cldr}, Unicode ${out.versions.unicode}), as Node 22 has them. Made by
// tools/intl_data.js; do not edit. Unicode License v3: see romfs/js/node/LICENSE.
'use strict';

module.exports = ${JSON.stringify(out)};
`);
