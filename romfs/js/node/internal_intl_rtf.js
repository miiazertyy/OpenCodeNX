// Intl.RelativeTimeFormat for nxsh's node: "in 3 days", "yesterday", as
// Node 22's ICU writes them in English, with CLDR's names for en.
'use strict';

const { NumberFormat, canonicalizeLocaleList, resolveLocale, getOption, describe, defineSupportedLocalesOf, checkNumberingSystem } =
  require('internal/intl');

const C = 'Intl.RelativeTimeFormat';
const UNITS = ['year', 'quarter', 'month', 'week', 'day', 'hour', 'minute', 'second'];
// the unit's name: [one, other]
const NAMES = {
  long: {
    year: ['year', 'years'], quarter: ['quarter', 'quarters'], month: ['month', 'months'], week: ['week', 'weeks'],
    day: ['day', 'days'], hour: ['hour', 'hours'], minute: ['minute', 'minutes'], second: ['second', 'seconds'],
  },
  short: {
    year: ['yr.', 'yr.'], quarter: ['qtr.', 'qtrs.'], month: ['mo.', 'mo.'], week: ['wk.', 'wk.'],
    day: ['day', 'days'], hour: ['hr.', 'hr.'], minute: ['min.', 'min.'], second: ['sec.', 'sec.'],
  },
  narrow: {
    year: ['y', 'y'], quarter: ['q', 'q'], month: ['mo', 'mo'], week: ['w', 'w'],
    day: ['d', 'd'], hour: ['h', 'h'], minute: ['m', 'm'], second: ['s', 's'],
  },
};
// numeric: 'auto': the words for -1, 0 and 1
const LONG_WORDS = {
  year: ['last year', 'this year', 'next year'], quarter: ['last quarter', 'this quarter', 'next quarter'],
  month: ['last month', 'this month', 'next month'], week: ['last week', 'this week', 'next week'],
  day: ['yesterday', 'today', 'tomorrow'], hour: [, 'this hour'], minute: [, 'this minute'], second: [, 'now'],
};
const SHORT_WORDS = {
  ...LONG_WORDS,
  year: ['last yr.', 'this yr.', 'next yr.'], quarter: ['last qtr.', 'this qtr.', 'next qtr.'],
  month: ['last mo.', 'this mo.', 'next mo.'], week: ['last wk.', 'this wk.', 'next wk.'],
};
const WORDS = { long: LONG_WORDS, short: SHORT_WORDS, narrow: SHORT_WORDS };
const STATE = new WeakMap();

function RelativeTimeFormat(locales, options) {
  if (!new.target) throw new TypeError("Constructor Intl.RelativeTimeFormat requires 'new'");
  const requested = canonicalizeLocaleList(locales);
  if (options === undefined) options = { __proto__: null };
  else if (options === null) throw new TypeError('Intl.RelativeTimeFormat called on null or undefined');
  else options = Object(options);
  getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', C);
  const nu = getOption(options, 'numberingSystem', 'string', undefined, undefined, C);
  if (nu !== undefined && !/^[a-z0-9]{3,8}(-[a-z0-9]{3,8})*$/i.test(nu)) throw new RangeError(`Invalid numberingSystem : ${nu}`);
  const r = resolveLocale(requested, ['nu'], { nu }, (k, v) => checkNumberingSystem(v));
  const style = getOption(options, 'style', 'string', ['long', 'short', 'narrow'], 'long', C);
  const numeric = getOption(options, 'numeric', 'string', ['always', 'auto'], 'always', C);
  const numberingSystem = r.nu || 'latn';
  STATE.set(this, {
    locale: r.locale, style, numeric, numberingSystem,
    nf: new NumberFormat('en', { numberingSystem }), latn: new NumberFormat('en'),
  });
}

function state(v, method) {
  const s = v !== null && typeof v === 'object' ? STATE.get(v) : undefined;
  if (s) return s;
  throw new TypeError(`Method Intl.RelativeTimeFormat.prototype.${method} called on incompatible receiver ${describe(v)}`);
}

function parts(st, value, unit, method) {
  if (typeof value === 'symbol') throw new TypeError('Cannot convert a Symbol value to a number');
  if (typeof value === 'bigint') throw new TypeError('Cannot convert a BigInt value to a number');
  value = Number(value);
  if (typeof unit === 'symbol') throw new TypeError('Cannot convert a Symbol value to a string');
  unit = `${unit}`;
  const u = UNITS.includes(unit) ? unit : unit.endsWith('s') && UNITS.includes(unit.slice(0, -1)) ? unit.slice(0, -1) : undefined;
  if (u === undefined) throw new RangeError(`Invalid unit argument for Intl.RelativeTimeFormat.prototype.${method}() '${unit}'`);
  if (!Number.isFinite(value)) throw new RangeError(`Value need to be finite number for Intl.RelativeTimeFormat.prototype.${method}()`);
  if (st.numeric === 'auto') {
    // ICU looks at the value to two decimals
    const x100 = value * 100, k = x100 < 0 ? Math.trunc(x100 - 0.5) : Math.trunc(x100 + 0.5);
    const word = k === -100 ? WORDS[st.style][u][0] : k === 0 ? WORDS[st.style][u][1] : k === 100 ? WORDS[st.style][u][2] : undefined;
    if (word !== undefined) return [{ type: 'literal', value: word }];
  }
  const past = value < 0 || Object.is(value, -0);
  const abs = Math.abs(value);
  const name = NAMES[st.style][u][st.latn.format(abs) === '1' ? 0 : 1];
  const sep = st.style === 'narrow' ? '' : ' ';
  const num = st.nf.formatToParts(abs).map((p) => ({ type: p.type, value: p.value, unit: u }));
  return past
    ? [...num, { type: 'literal', value: `${sep}${name} ago` }]
    : [{ type: 'literal', value: 'in ' }, ...num, { type: 'literal', value: `${sep}${name}` }];
}

Object.defineProperties(RelativeTimeFormat.prototype, {
  resolvedOptions: {
    configurable: true, writable: true,
    value: function resolvedOptions() {
      const s = state(this, 'resolvedOptions');
      return { locale: s.locale, style: s.style, numeric: s.numeric, numberingSystem: s.numberingSystem };
    },
  },
  format: {
    configurable: true, writable: true,
    value: function format(value, unit) {
      return parts(state(this, 'format'), value, unit, 'format').map((p) => p.value).join('');
    },
  },
  formatToParts: {
    configurable: true, writable: true,
    value: function formatToParts(value, unit) {
      return parts(state(this, 'formatToParts'), value, unit, 'formatToParts');
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: C },
});
defineSupportedLocalesOf(RelativeTimeFormat);
Object.defineProperty(RelativeTimeFormat, 'length', { value: 0 });

module.exports = { RelativeTimeFormat };
