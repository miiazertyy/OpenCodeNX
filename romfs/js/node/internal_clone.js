// structuredClone: the HTML structured clone algorithm, with V8's messages.
'use strict';

const { DOMException } = internal.load('internal_event_target');
const { codes: { ERR_MISSING_ARGS } } = require('internal/errors');

const errorNames = new Set(['Error', 'EvalError', 'RangeError', 'ReferenceError', 'SyntaxError', 'TypeError', 'URIError']);

function describe(v) {
  if (typeof v === 'function') return Function.prototype.toString.call(v);
  if (typeof v === 'symbol') return v.toString();
  const ctor = v && v.constructor && v.constructor.name;
  return `#<${ctor || 'Object'}>`;
}
function fail(v) {
  return new DOMException(`${describe(v)} could not be cloned.`, 'DataCloneError');
}
const cloneError = (message) => new DOMException(message, 'DataCloneError');

// A transferable platform object (MessagePort) has [kTransfer](), which gives
// [the object on the other side, the function that moves it there], and
// [kDetached] once moved.
const kTransfer = Symbol('kTransfer');
const kDetached = Symbol('kDetached');
const untransferable = new WeakSet();   // worker_threads.markAsUntransferable
const uncloneable = new WeakSet();      // worker_threads.markAsUncloneable

function copyBuffer(b) {
  if (!b.resizable) return b.slice(0);
  const out = new ArrayBuffer(b.byteLength, { maxByteLength: b.maxByteLength });
  new Uint8Array(out).set(new Uint8Array(b));
  return out;
}

function structuredClone(value, options = undefined) {
  if (arguments.length === 0) throw new ERR_MISSING_ARGS('The value argument must be specified');
  if (options != null && typeof options !== 'object') {
    throw internal.argTypeError('options', 'Object', options);
  }
  const transfer = options?.transfer;
  if (transfer !== undefined) {
    if (transfer === null || typeof transfer[Symbol.iterator] !== 'function') {
      throw internal.argTypeError('options.transfer', 'an iterable', transfer);
    }
  }
  return cloneValue(value, transfer, false);
}

// The clone of value, with what transfer lists moved, not copied: an
// ArrayBuffer is detached and a port moves to the clone, once the clone has
// succeeded. A message (postMessage) words a port left off the list as V8
// words it for one.
function cloneValue(value, transfer, forMessage, moved = undefined) {
  const memory = new Map();
  const classOf = internal.classOf;
  const moves = [];
  if (transfer !== undefined && transfer !== null) {
    const seen = new Set();
    for (const t of transfer) {
      if (t === null || typeof t !== 'object') throw cloneError('Found invalid value in transferList.');
      if (classOf(t) === 'ArrayBuffer') {
        if (seen.has(t)) throw cloneError('Transfer list contains duplicate ArrayBuffer');
        if (t.detached || untransferable.has(t)) throw cloneError('Cannot transfer object of unsupported type.');
        seen.add(t);
        memory.set(t, copyBuffer(t));
        moves.push(() => t.transfer());
      } else if (kTransfer in t) {
        if (seen.has(t)) throw cloneError('Transfer list contains duplicate MessagePort');
        if (t[kDetached]) throw cloneError('MessagePort in transfer list is already detached');
        seen.add(t);
        const [other, move] = t[kTransfer]();
        memory.set(t, other);
        if (moved) moved.set(t, other);
        moves.push(move);
      } else {
        throw cloneError(untransferable.has(t) ? 'Cannot transfer object of unsupported type.' : 'Found invalid value in transferList.');
      }
    }
  }

  function clone(v) {
    if (v === null || (typeof v !== 'object' && typeof v !== 'function')) {
      if (typeof v === 'symbol') throw fail(v);
      return v;
    }
    if (typeof v === 'function') throw fail(v);
    if (memory.has(v)) return memory.get(v);
    if (uncloneable.has(v)) throw cloneError('Cannot clone object of unsupported type.');
    if (kTransfer in v) {
      throw cloneError(forMessage ? 'Object that needs transfer was found in message but not listed in transferList'
        : 'Cannot clone object of unsupported type.');
    }
    const cls = classOf(v);
    let out;
    switch (cls) {
      case 'Boolean': out = Object(Boolean.prototype.valueOf.call(v)); break;
      case 'Number': out = Object(Number.prototype.valueOf.call(v)); break;
      case 'String': out = Object(String.prototype.valueOf.call(v)); break;
      case 'BigInt': out = Object(BigInt.prototype.valueOf.call(v)); break;
      case 'Date': out = new Date(Date.prototype.getTime.call(v)); break;
      case 'RegExp': out = new RegExp(v.source, v.flags); break;
      case 'ArrayBuffer': out = copyBuffer(v); break;
      case 'SharedArrayBuffer': out = internal.nx.sabShare(v) || v.slice(0); break;   // the same memory
      case 'DataView': {
        memory.set(v, null);
        out = new DataView(clone(v.buffer), v.byteOffset, v.byteLength);
        break;
      }
      case 'Map': {
        out = new Map();
        memory.set(v, out);
        for (const [k, x] of Map.prototype.entries.call(v)) out.set(clone(k), clone(x));
        return out;
      }
      case 'Set': {
        out = new Set();
        memory.set(v, out);
        for (const x of Set.prototype.values.call(v)) out.add(clone(x));
        return out;
      }
      case 'Error': {
        let name = v.name;
        if (!errorNames.has(name)) name = 'Error';
        const Ctor = globalThis[name];
        out = Object.create(Ctor.prototype);
        memory.set(v, out);
        const desc = Object.getOwnPropertyDescriptor(v, 'message');
        if (desc && 'value' in desc) Object.defineProperty(out, 'message', { value: `${desc.value}`, writable: true, configurable: true, enumerable: false });
        const stack = v.stack;
        if (typeof stack === 'string') Object.defineProperty(out, 'stack', { value: stack, writable: true, configurable: true, enumerable: false });
        if (Object.prototype.hasOwnProperty.call(v, 'cause')) {
          Object.defineProperty(out, 'cause', { value: clone(v.cause), writable: true, configurable: true, enumerable: false });
        }
        return out;
      }
      case 'Array': {
        out = new Array(v.length);
        memory.set(v, out);
        for (const k of Object.keys(v)) out[k] = clone(v[k]);
        return out;
      }
      case 'Object': break;
      default:
        if (ArrayBuffer.isView(v)) {
          const C = Object.getPrototypeOf(Object.getPrototypeOf(v)) === Uint8Array.prototype && classOf(v) === 'Uint8Array'
            ? Uint8Array : globalThis[cls] || v.constructor;
          memory.set(v, null);
          out = new C(clone(v.buffer), v.byteOffset, v.length);
          break;
        }
        if (v && typeof v === 'object' && v.constructor && (v.constructor.name === 'Blob' || v.constructor.name === 'File')) {
          const { Blob, File } = require('internal/blob');
          if (v instanceof File) out = new File([v], v.name, { type: v.type, lastModified: v.lastModified });
          else if (v instanceof Blob) out = v.slice(0, v.size, v.type);
          if (out) break;
        }
        throw fail(v);
    }
    if (out === undefined) {
      // A plain object (or a class instance: its own enumerable data, as V8 does).
      if (cls === 'Object' && (internal.proxyDetails(v) || isPlatformObject(v))) throw fail(v);
      out = {};
      memory.set(v, out);
      for (const k of Object.keys(v)) out[k] = clone(v[k]);
      return out;
    }
    memory.set(v, out);
    return out;
  }

  function isPlatformObject(v) {
    const tag = Object.prototype.toString.call(v);
    return tag === '[object Promise]' || tag === '[object WeakMap]' || tag === '[object WeakSet]' || tag === '[object WeakRef]';
  }

  const out = clone(value);
  for (const move of moves) move();
  return out;
}

module.exports = { structuredClone, cloneValue, kTransfer, kDetached, untransferable, uncloneable };
