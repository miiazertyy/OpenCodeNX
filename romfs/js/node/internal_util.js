// The parts of Node's lib/internal/util.js that the other modules use.
'use strict';

const kEmptyObject = Object.freeze({ __proto__: null });
const customInspectSymbol = Symbol.for('nodejs.util.inspect.custom');
const kEnumerableProperty = Object.freeze({ __proto__: null, enumerable: true });
const kIsEncodingSymbol = Symbol('kIsEncodingSymbol');

function once(callback, { preserveReturnValue = false } = kEmptyObject) {
  let called = false;
  let returnValue;
  return function(...args) {
    if (called) return returnValue;
    called = true;
    const result = Reflect.apply(callback, this, args);
    returnValue = preserveReturnValue ? result : undefined;
    return result;
  };
}

const encodings = {
  'utf8': 'utf8', 'utf-8': 'utf8', 'ucs2': 'utf16le', 'ucs-2': 'utf16le', 'utf16le': 'utf16le', 'utf-16le': 'utf16le',
  'latin1': 'latin1', 'binary': 'latin1', 'base64': 'base64', 'base64url': 'base64url', 'hex': 'hex', 'ascii': 'ascii',
};
function normalizeEncoding(enc) {
  if (enc == null || enc === 'utf8' || enc === 'utf-8') return 'utf8';
  if (enc === '') return 'utf8';
  return encodings[`${enc}`.toLowerCase()];
}

function getLazy(initializer) {
  let value, done = false;
  return () => {
    if (!done) {
      value = initializer();
      done = true;
    }
    return value;
  };
}

function defineLazyProperties(target, id, keys, enumerable = true) {
  for (const key of keys) {
    let value, set = false;
    Object.defineProperty(target, key, {
      enumerable, configurable: true,
      get() {
        if (!set) {
          value = require(id)[key];
          set = true;
        }
        return value;
      },
      set(v) { value = v; set = true; },
    });
  }
}

function setOwnProperty(obj, key, value) {
  return Object.defineProperty(obj, key, { value, writable: true, configurable: true, enumerable: true });
}

// Once for each feature, as Node's.
const experimentalWarnings = new Set();
function emitExperimentalWarning(feature, messagePrefix) {
  if (experimentalWarnings.has(feature)) return;
  experimentalWarnings.add(feature);
  let msg = `${feature} is an experimental feature and might change at any time`;
  if (messagePrefix) msg = messagePrefix + msg;
  internal.process.emitWarning(msg, 'ExperimentalWarning');
}

function lazyDOMException(message, name) {
  const { DOMException } = internal.load('internal_event_target');
  return new DOMException(message, name);
}

function spliceOne(list, index) {
  for (; index + 1 < list.length; index++) list[index] = list[index + 1];
  list.pop();
}

function deprecate(fn, msg, code) { return require('util').deprecate(fn, msg, code); }
// A function that warns, once, when `key` is in the options it is given.
function deprecateProperty(key, msg, code, isPendingDeprecation) {
  let warned = false;
  return (options) => {
    if (warned || !(key in options)) return;
    if (isPendingDeprecation) {
      const { getOptionValue } = require('internal/options');
      if (!getOptionValue('--pending-deprecation') || getOptionValue('--no-deprecation')) return;
    }
    warned = true;
    const codes = internal.deprecationsWarned ??= new Set();
    if (code !== undefined) {
      if (codes.has(code)) return;
      codes.add(code);
    }
    process.emitWarning(msg, 'DeprecationWarning', code);
  };
}
// Node's: a function that emits one deprecation (or experimental) warning,
// the first time it is called and shouldEmitWarning() agrees.
function getDeprecationWarningEmitter(code, msg, deprecated, useEmitSync, shouldEmitWarning = () => true) {
  let warned = false;
  return function() {
    if (warned || !shouldEmitWarning()) return;
    warned = true;
    if (code === 'ExperimentalWarning') {
      process.emitWarning(msg, code, deprecated);
    } else if (code !== undefined) {
      const codes = internal.deprecationsWarned ??= new Set();
      if (!codes.has(code)) {
        codes.add(code);
        process.emitWarning(msg, 'DeprecationWarning', code, deprecated);
      }
    } else {
      process.emitWarning(msg, 'DeprecationWarning', deprecated);
    }
  };
}
function isPendingDeprecation() {
  const { getOptionValue } = require('internal/options');
  return getOptionValue('--pending-deprecation') && !getOptionValue('--no-deprecation');
}
function promisify(fn) { return require('util').promisify(fn); }
promisify.custom = Symbol.for('nodejs.util.promisify.custom');

// The encodings in Node's C++ order (internalBinding('string_decoder').encodings).
const encodingNames = ['ascii', 'utf8', 'base64', 'utf16le', 'latin1', 'hex', 'buffer', 'base64url'];
const encodingsMap = { __proto__: null };
for (let i = 0; i < encodingNames.length; ++i) encodingsMap[encodingNames[i]] = i;

// A function's name, from a symbol as "[description]" (Node's).
function assignFunctionName(name, fn) {
  if (typeof name === 'symbol') {
    const description = name.description;
    name = description === undefined ? '' : `[${description}]`;
  }
  Object.defineProperty(fn, 'name', { __proto__: null, value: name, writable: false, enumerable: false, configurable: true });
  return fn;
}

function getConstructorOf(obj) {
  while (obj) {
    const descriptor = Object.getOwnPropertyDescriptor(obj, 'constructor');
    if (descriptor !== undefined && typeof descriptor.value === 'function' && descriptor.value.name !== '') {
      return descriptor.value;
    }
    obj = Object.getPrototypeOf(obj);
  }
  return null;
}
const colorRegExp = /\u001b\[\d\d?m/g;
function removeColors(str) {
  return String.prototype.replace.call(str, colorRegExp, '');
}

// A weak reference that can be held strongly while counted (diagnostics_channel).
class WeakReference {
  #weak;
  #strong = null;
  #refCount = 0;
  constructor(object) { this.#weak = new WeakRef(object); }
  incRef() {
    this.#refCount++;
    if (this.#refCount === 1) this.#strong = this.#weak.deref();
    return this.#refCount;
  }
  decRef() {
    this.#refCount--;
    if (this.#refCount === 0) this.#strong = null;
    return this.#refCount;
  }
  get() { return this.#weak.deref(); }
}

// This node always has crypto (and TLS on curl).
function assertCrypto() {}

// Whether the code calling (the first frame outside node's own) is a package's.
function isInsideNodeModules() {
  const stack = new Error().stack || '';
  for (const line of stack.split('\n').slice(1)) {
    if (/\(node:|^ {4}at node:/.test(line)) continue;
    return /[\\/]node_modules[\\/]/.test(line);
  }
  return false;
}

module.exports = {
  WeakReference,
  assertCrypto,
  isInsideNodeModules,
  assignFunctionName,
  getConstructorOf,
  removeColors,
  SideEffectFreeRegExpPrototypeSymbolReplace: (re, str, rep) => String.prototype.replace.call(str, re, rep),
  SideEffectFreeRegExpPrototypeSymbolSplit: (re, str, limit) => String.prototype.split.call(str, re, limit),
  encodings: encodingNames,
  encodingsMap,
  kEmptyObject,
  kVmBreakFirstLineSymbol: Symbol('kVmBreakFirstLineSymbol'),
  customInspectSymbol,
  kEnumerableProperty,
  kIsEncodingSymbol,
  once,
  normalizeEncoding,
  getLazy,
  defineLazyProperties,
  setOwnProperty,
  emitExperimentalWarning,
  lazyDOMException,
  spliceOne,
  deprecate,
  deprecateProperty,
  getDeprecationWarningEmitter,
  isPendingDeprecation,
  promisify,
  isError: (e) => require('util/types').isNativeError(e) || e instanceof Error,
  join: (a, s) => a.join(s),
  toUSVString: (s) => String(s).toWellFormed(),
  isWindows: false,
  customPromisifyArgs: Symbol.for('nx.promisify.customArgs'),
  guessHandleType(fd) {
    if (fd >= 0 && fd <= 2) return internal.nx.isatty(fd) ? 'TTY' : 'PIPE';
    return 'UNKNOWN';
  },
  isMacOS: false,
  SymbolDispose: Symbol.dispose,
  SymbolAsyncDispose: Symbol.asyncDispose,
  getCWDURL: () => require('url').pathToFileURL(internal.nx.cwd() + '/'),
  cachedResult: (fn) => getLazy(fn),
  filterDuplicateStrings(items, low) {
    const map = new Map();
    for (const item of items) {
      const key = item.toLowerCase();
      if (low) map.set(key, key);
      else map.set(key, item);
    }
    return [...map.values()].sort();
  },
};
