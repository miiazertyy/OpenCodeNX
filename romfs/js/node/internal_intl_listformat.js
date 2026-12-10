// Intl.ListFormat for nxsh's node: English lists ("a, b, and c") as Node
// 22's ICU writes them, with CLDR's patterns for en.
'use strict';

const { canonicalizeLocaleList, resolveLocale, getOption, describe, defineSupportedLocalesOf } = require('internal/intl');

const C = 'Intl.ListFormat';
// [two, start and middle, end]: what goes between two elements
const PATTERNS = {
  conjunction: { long: [' and ', ', ', ', and '], short: [' & ', ', ', ', & '], narrow: [', ', ', ', ', '] },
  disjunction: { long: [' or ', ', ', ', or '], short: [' or ', ', ', ', or '], narrow: [' or ', ', ', ', or '] },
  unit: { long: [', ', ', ', ', '], short: [', ', ', ', ', '], narrow: [' ', ' ', ' '] },
};
const STATE = new WeakMap();

function ListFormat(locales, options) {
  if (!new.target) throw new TypeError("Constructor Intl.ListFormat requires 'new'");
  const requested = canonicalizeLocaleList(locales);
  if (options === undefined) options = { __proto__: null };
  else if (options === null || (typeof options !== 'object' && typeof options !== 'function')) throw new TypeError('invalid_argument');
  getOption(options, 'localeMatcher', 'string', ['lookup', 'best fit'], 'best fit', C);
  const r = resolveLocale(requested, [], {}, () => false);
  const type = getOption(options, 'type', 'string', ['conjunction', 'disjunction', 'unit'], 'conjunction', C);
  const style = getOption(options, 'style', 'string', ['long', 'short', 'narrow'], 'long', C);
  STATE.set(this, { locale: r.locale, type, style });
}

function state(v, method) {
  const s = v !== null && typeof v === 'object' ? STATE.get(v) : undefined;
  if (s) return s;
  throw new TypeError(`Method Intl.ListFormat.prototype.${method} called on incompatible receiver ${describe(v)}`);
}

// StringListFromIterable
function strings(list) {
  if (list === undefined) return [];
  if (list === null || (typeof list !== 'object' && typeof list !== 'function' && typeof list !== 'string') || typeof list[Symbol.iterator] !== 'function') {
    const what = list === null ? 'object null' : typeof list === 'number' || typeof list === 'boolean' ? `${typeof list} ${list}` : typeof list;
    throw new TypeError(`${what} is not iterable (cannot read property Symbol(Symbol.iterator))`);
  }
  const out = [];
  for (const v of list) {
    if (typeof v !== 'string') {
      const shown = typeof v === 'symbol' ? v.toString() : typeof v === 'object' && v !== null ? describe(v) : String(v);
      throw new TypeError(`Iterable yielded ${shown} which is not a string`);
    }
    out.push(v);
  }
  return out;
}

function parts(st, list) {
  const [two, mid, end] = PATTERNS[st.type][st.style];
  const out = [];
  list.forEach((v, i) => {
    if (i > 0) out.push({ type: 'literal', value: list.length === 2 ? two : i === list.length - 1 ? end : mid });
    out.push({ type: 'element', value: v });
  });
  return out;
}

Object.defineProperties(ListFormat.prototype, {
  resolvedOptions: {
    configurable: true, writable: true,
    value: function resolvedOptions() {
      const s = state(this, 'resolvedOptions');
      return { locale: s.locale, type: s.type, style: s.style };
    },
  },
  format: {
    configurable: true, writable: true,
    value: function format(list) {
      const s = state(this, 'format');
      return parts(s, strings(list)).map((p) => p.value).join('');
    },
  },
  formatToParts: {
    configurable: true, writable: true,
    value: function formatToParts(list) {
      const s = state(this, 'formatToParts');
      return parts(s, strings(list));
    },
  },
  [Symbol.toStringTag]: { configurable: true, value: C },
});
defineSupportedLocalesOf(ListFormat);
Object.defineProperty(ListFormat, 'length', { value: 0 });

module.exports = { ListFormat };
