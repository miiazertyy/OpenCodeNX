// EventTarget, Event, CustomEvent, AbortController, AbortSignal and
// DOMException, as the WHATWG specifications and Node's
// lib/internal/event_target.js and abort_controller.js describe them.
'use strict';

const kWeakHandler = Symbol('kWeak');
const kResistStopPropagation = Symbol('kResistStopPropagation');
const inspectSym = Symbol.for('nodejs.util.inspect.custom');

// ── DOMException ──

const domCodes = {
  IndexSizeError: 1, DOMStringSizeError: 2, HierarchyRequestError: 3, WrongDocumentError: 4, InvalidCharacterError: 5,
  NoDataAllowedError: 6, NoModificationAllowedError: 7, NotFoundError: 8, NotSupportedError: 9, InUseAttributeError: 10,
  InvalidStateError: 11, SyntaxError: 12, InvalidModificationError: 13, NamespaceError: 14, InvalidAccessError: 15,
  ValidationError: 16, TypeMismatchError: 17, SecurityError: 18, NetworkError: 19, AbortError: 20, URLMismatchError: 21,
  QuotaExceededError: 22, TimeoutError: 23, InvalidNodeTypeError: 24, DataCloneError: 25,
};

class DOMException extends Error {
  #name; #code;
  constructor(message = '', options = 'Error') {
    super(String(message));
    let name = options;
    if (options !== null && typeof options === 'object') {
      name = 'name' in options ? String(options.name) : 'Error';
      if ('cause' in options) Object.defineProperty(this, 'cause', { value: options.cause, writable: true, configurable: true, enumerable: false });
    }
    this.#name = String(name);
    this.#code = domCodes[this.#name] || 0;
  }
  get name() { return this.#name; }
  get code() { return this.#code; }
  get [Symbol.toStringTag]() { return 'DOMException'; }
}
for (const [k, v] of Object.entries(domCodes)) {
  const c = k.replace(/Error$/, '').replace(/([a-z])([A-Z])/g, '$1_$2').toUpperCase() + '_ERR';
  const name = c === 'DOMSTRING_SIZE_ERR' ? c : c.replace('D_O_M', 'DOM');
  Object.defineProperty(DOMException, name, { value: v, enumerable: true });
  Object.defineProperty(DOMException.prototype, name, { value: v, enumerable: true });
}

// ── Event ──

const kStopImmediate = Symbol('kStop');
const kSetTarget = Symbol('kSetTarget');
const kTrusted = Symbol('kTrusted');
function now() {
  return (internal.nx.monoNs() / 1e6) - internal.startMono;
}

class Event {
  #type; #bubbles; #cancelable; #composed; #defaultPrevented = false; #timestamp; #propagationStopped = false;
  #target = null; #currentTarget = null; #phase = 0; #dispatching = false;
  constructor(type, options = undefined) {
    if (arguments.length === 0) throw internal.codeError(TypeError, 'ERR_MISSING_ARGS', 'The "type" argument must be specified');
    if (options != null && typeof options !== 'object') throw internal.argTypeError('options', 'object', options);
    this.#type = `${type}`;
    this.#bubbles = Boolean(options && options.bubbles);
    this.#cancelable = Boolean(options && options.cancelable);
    this.#composed = Boolean(options && options.composed);
    this.#timestamp = now();
    if (options && options[kTrusted]) Object.defineProperty(this, 'isTrusted', { value: true, enumerable: true });
  }
  get type() { return this.#type; }
  get target() { return this.#target; }
  get currentTarget() { return this.#currentTarget; }
  get srcElement() { return this.#target; }
  get bubbles() { return this.#bubbles; }
  get cancelable() { return this.#cancelable; }
  get composed() { return this.#composed; }
  get defaultPrevented() { return this.#cancelable && this.#defaultPrevented; }
  get returnValue() { return !this.defaultPrevented; }
  set returnValue(v) { if (!v) this.preventDefault(); }
  get timeStamp() { return this.#timestamp; }
  get eventPhase() { return this.#phase; }
  get cancelBubble() { return this.#propagationStopped; }
  set cancelBubble(v) { if (v) this.#propagationStopped = true; }
  composedPath() { return this.#dispatching ? [this.#currentTarget] : []; }
  preventDefault() { this.#defaultPrevented = true; }
  stopPropagation() { this.#propagationStopped = true; }
  stopImmediatePropagation() { this.#propagationStopped = true; this[kStopImmediate] = true; }
  [kSetTarget](target, phase) {
    this.#target = target;
    this.#currentTarget = phase ? target : null;
    this.#phase = phase;
    this.#dispatching = phase !== 0;
  }
  [inspectSym](depth, options, inspect) {
    const name = this.constructor.name;
    if (depth < 0) return name;
    return `${name} ${inspect({
      type: this.#type, defaultPrevented: this.#defaultPrevented, cancelable: this.#cancelable, timeStamp: this.#timestamp,
    }, { ...options, depth: options.depth == null ? null : options.depth - 1 })}`;
  }
}
Event.NONE = 0;
Event.CAPTURING_PHASE = 1;
Event.AT_TARGET = 2;
Event.BUBBLING_PHASE = 3;
Object.defineProperty(Event.prototype, Symbol.toStringTag, { value: 'Event', configurable: true });

class CustomEvent extends Event {
  #detail;
  constructor(type, options = {}) {
    super(type, options);
    this.#detail = options && options.detail !== undefined ? options.detail : null;
  }
  get detail() { return this.#detail; }
}
Object.defineProperty(CustomEvent.prototype, Symbol.toStringTag, { value: 'CustomEvent', configurable: true });

// ── EventTarget ──

const kListeners = Symbol('kEvents');
class EventTarget {
  constructor() {
    Object.defineProperty(this, kListeners, { value: new Map(), writable: false, enumerable: false });
  }
  addEventListener(type, listener, options = {}) {
    if (arguments.length < 2) throw internal.codeError(TypeError, 'ERR_MISSING_ARGS', 'The "type" and "listener" arguments must be specified');
    if (listener == null) {
      internal.process.emitWarning(`addEventListener called with ${listener} which has no effect.`, 'AddEventListenerArgumentTypeWarning');
      return;
    }
    if (typeof options === 'boolean') options = { capture: options };
    const { once = false, capture = false, passive = false, signal } = options || {};
    if (signal && signal.aborted) return;
    type = `${type}`;
    if (!this[kListeners]) Object.defineProperty(this, kListeners, { value: new Map() });
    let list = this[kListeners].get(type);
    if (!list) {
      list = [];
      this[kListeners].set(type, list);
    }
    if (list.some((l) => l.listener === listener && l.capture === Boolean(capture))) return;
    const entry = { listener, once: Boolean(once), capture: Boolean(capture), passive: Boolean(passive), removed: false, resist: Boolean(options && options[kResistStopPropagation]) };
    list.push(entry);
    if (signal) signal.addEventListener('abort', () => this.removeEventListener(type, listener, options), { once: true });
  }
  removeEventListener(type, listener, options = {}) {
    if (!this[kListeners]) return;
    const capture = typeof options === 'boolean' ? options : Boolean(options && options.capture);
    const list = this[kListeners].get(`${type}`);
    if (!list) return;
    const i = list.findIndex((l) => l.listener === listener && l.capture === capture);
    if (i >= 0) {
      list[i].removed = true;
      list.splice(i, 1);
    }
  }
  dispatchEvent(event) {
    if (!(event instanceof Event)) throw internal.argTypeError('event', 'Event', event);
    const list = this[kListeners] && this[kListeners].get(event.type);
    event[kSetTarget](this, 2);
    if (list) {
      for (const l of list.slice()) {
        if (l.removed) continue;
        if (l.once) this.removeEventListener(event.type, l.listener, { capture: l.capture });
        try {
          const fn = typeof l.listener === 'function' ? l.listener : l.listener.handleEvent;
          const ret = typeof fn === 'function' ? fn.call(typeof l.listener === 'function' ? this : l.listener, event) : undefined;
          if (ret && typeof ret.then === 'function') ret.then(undefined, (e) => internal.process.nextTick(() => { throw e; }));
        } catch (err) {
          internal.process.nextTick(() => { throw err; });
        }
        if (event[kStopImmediate]) break;
      }
    }
    event[kSetTarget](this, 0);
    return !event.defaultPrevented;
  }
  [inspectSym](depth, options, inspect) {
    const name = this.constructor.name;
    if (depth < 0) return name;
    return `${name} ${inspect({}, options)}`;
  }
}
Object.defineProperty(EventTarget.prototype, Symbol.toStringTag, { value: 'EventTarget', configurable: true });

// ── AbortController / AbortSignal ──

const kAborted = Symbol('kAborted');
const kReason = Symbol('kReason');
function abortReason() {
  return new DOMException('This operation was aborted', 'AbortError');
}

class AbortSignal extends EventTarget {
  constructor(key) {
    if (key !== kAborted) throw internal.codeError(TypeError, 'ERR_ILLEGAL_CONSTRUCTOR', 'Illegal constructor');
    super();
    this[kAborted] = false;
    this[kReason] = undefined;
    this.onabort = null;
  }
  get aborted() { return this[kAborted]; }
  get reason() { return this[kReason]; }
  throwIfAborted() { if (this[kAborted]) throw this[kReason]; }
  static abort(reason = abortReason()) {
    const s = new AbortSignal(kAborted);
    s[kAborted] = true;
    s[kReason] = reason;
    return s;
  }
  static timeout(delay) {
    internal.validateNumber(delay, 'delay');
    const s = new AbortSignal(kAborted);
    const t = setTimeout(() => abortSignal(s, new DOMException('The operation was aborted due to timeout', 'TimeoutError')), delay);
    t.unref();
    return s;
  }
  static any(signals) {
    const s = new AbortSignal(kAborted);
    for (const x of signals) {
      if (x.aborted) {
        s[kAborted] = true;
        s[kReason] = x.reason;
        return s;
      }
    }
    for (const x of signals) x.addEventListener('abort', () => abortSignal(s, x.reason), { once: true });
    return s;
  }
  [inspectSym](depth, options, inspect) {
    return `AbortSignal ${inspect({ aborted: this.aborted }, options)}`;
  }
}
Object.defineProperty(AbortSignal.prototype, Symbol.toStringTag, { value: 'AbortSignal', configurable: true });

function abortSignal(signal, reason) {
  if (signal[kAborted]) return;
  signal[kAborted] = true;
  signal[kReason] = reason;
  const event = new Event('abort', { [kTrusted]: true });
  if (typeof signal.onabort === 'function') {
    try { signal.onabort.call(signal, event); } catch (e) { internal.process.nextTick(() => { throw e; }); }
  }
  signal.dispatchEvent(event);
}

class AbortController {
  #signal;
  constructor() { this.#signal = new AbortSignal(kAborted); }
  get signal() { return this.#signal; }
  abort(reason = abortReason()) { abortSignal(this.#signal, reason); }
  [inspectSym](depth, options, inspect) {
    return `AbortController ${inspect({ signal: this.#signal }, options)}`;
  }
}
Object.defineProperty(AbortController.prototype, Symbol.toStringTag, { value: 'AbortController', configurable: true });

class AbortError extends Error {
  constructor(message = 'The operation was aborted', options = undefined) {
    super(message, options);
    this.code = 'ABORT_ERR';
    this.name = 'AbortError';
  }
}

module.exports = {
  AbortController, AbortSignal, AbortError, CustomEvent, DOMException, Event, EventTarget,
  NodeEventTarget: EventTarget, kWeakHandler, kResistStopPropagation, kTrustEvent: kTrusted,
  aborted: (signal) => require('util').aborted(signal),
  transferableAbortSignal: (s) => s,
  transferableAbortController: () => new AbortController(),
  ClonedAbortSignal: AbortSignal,
};
