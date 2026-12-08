// node:async_hooks — AsyncLocalStorage on the async context frame (as Node 24
// keeps it): the frame goes with each timer, tick, I/O callback and promise
// reaction (bootstrap.js and QuickJS's JS_SetAsyncContext). createHook's
// hooks are called for timers, immediates, ticks and AsyncResources; this
// node sees no promise as a resource (no PROMISE hooks).
'use strict';

const {
  codes: { ERR_ASYNC_CALLBACK, ERR_ASYNC_TYPE, ERR_INVALID_ASYNC_ID },
} = require('internal/errors');
const { validateFunction, validateString } = require('internal/validators');
const { deprecate } = require('internal/util');

const A = internal.async;
const { getFrame, setFrame } = internal;

// A frame: what each AsyncLocalStorage holds in this context.
class AsyncContextFrame extends Map {
  constructor(store, data) {
    super(getFrame());
    this.set(store, data);
  }
}

class AsyncResource {
  #frame;

  constructor(type, opts = {}) {
    validateString(type, 'type');
    let triggerAsyncId = opts;
    let requireManualDestroy = false;
    if (typeof opts !== 'number') {
      triggerAsyncId = opts.triggerAsyncId === undefined ? A.now.id : opts.triggerAsyncId;
      requireManualDestroy = Boolean(opts.requireManualDestroy);
    }
    if (!Number.isSafeInteger(triggerAsyncId) || triggerAsyncId < -1) {
      throw new ERR_INVALID_ASYNC_ID('triggerAsyncId', triggerAsyncId);
    }
    if (type.length === 0) throw new ERR_ASYNC_TYPE(type);
    this.#frame = getFrame();
    const id = A.newId();
    this[A.kAsyncId] = id;
    this[A.kTriggerId] = triggerAsyncId;
    if (A.hooks.length) {
      for (const h of A.hooks.slice()) if (typeof h.init === 'function') h.init(id, type, triggerAsyncId, this);
    }
    void requireManualDestroy;
  }

  runInAsyncScope(fn, thisArg, ...args) {
    const prior = getFrame();
    setFrame(this.#frame);
    const priorAsync = A.enter(this);
    try {
      return Reflect.apply(fn, thisArg, args);
    } finally {
      A.exit(priorAsync);
      setFrame(prior);
    }
  }

  emitDestroy() {
    A.destroy(this);
    return this;
  }

  asyncId() {
    return this[A.kAsyncId];
  }

  triggerAsyncId() {
    return this[A.kTriggerId];
  }

  bind(fn, thisArg) {
    validateFunction(fn, 'fn');
    let bound;
    if (thisArg === undefined) {
      const resource = this;
      bound = function(...args) {
        args.unshift(fn, this);
        return Reflect.apply(resource.runInAsyncScope, resource, args);
      };
    } else {
      bound = this.runInAsyncScope.bind(this, fn, thisArg);
    }
    let self = this;
    Object.defineProperties(bound, {
      length: { __proto__: null, configurable: true, enumerable: false, value: fn.length, writable: false },
      asyncResource: {
        __proto__: null,
        configurable: true,
        enumerable: true,
        get: deprecate(function() { return self; },
                       'The asyncResource property on bound functions is deprecated', 'DEP0172'),
        set: deprecate(function(val) { self = val; },
                       'The asyncResource property on bound functions is deprecated', 'DEP0172'),
      },
    });
    return bound;
  }

  static bind(fn, type, thisArg) {
    type = type || fn.name || 'bound-anonymous-fn';
    return (new AsyncResource(type)).bind(fn, thisArg);
  }
}

class AsyncLocalStorage {
  static bind(fn) {
    return AsyncResource.bind(fn);
  }

  static snapshot() {
    return AsyncLocalStorage.bind((cb, ...args) => cb(...args));
  }

  disable() {
    const frame = getFrame();
    if (frame && frame.has(this)) setFrame(new AsyncContextFrame(this, undefined));
  }

  // Node 22's: kept for the callers that reach for them.
  _enable() {}
  _propagate() {}

  getStore() {
    const frame = getFrame();
    return frame ? frame.get(this) : undefined;
  }

  enterWith(store) {
    setFrame(new AsyncContextFrame(this, store));
  }

  run(store, callback, ...args) {
    const prior = getFrame();
    if (prior && prior.has(this) && Object.is(prior.get(this), store)) return Reflect.apply(callback, null, args);
    setFrame(new AsyncContextFrame(this, store));
    try {
      return Reflect.apply(callback, null, args);
    } finally {
      setFrame(prior);
    }
  }

  exit(callback, ...args) {
    return this.run(undefined, callback, ...args);
  }
}

class AsyncHook {
  constructor({ init, before, after, destroy, promiseResolve }) {
    if (init !== undefined && typeof init !== 'function') throw new ERR_ASYNC_CALLBACK('hook.init');
    if (before !== undefined && typeof before !== 'function') throw new ERR_ASYNC_CALLBACK('hook.before');
    if (after !== undefined && typeof after !== 'function') throw new ERR_ASYNC_CALLBACK('hook.after');
    if (destroy !== undefined && typeof destroy !== 'function') throw new ERR_ASYNC_CALLBACK('hook.destroy');
    if (promiseResolve !== undefined && typeof promiseResolve !== 'function') {
      throw new ERR_ASYNC_CALLBACK('hook.promiseResolve');
    }
    this.init = init;
    this.before = before;
    this.after = after;
    this.destroy = destroy;
    this.promiseResolve = promiseResolve;
  }

  enable() {
    if (!A.hooks.includes(this)) A.hooks.push(this);
    return this;
  }

  disable() {
    const i = A.hooks.indexOf(this);
    if (i >= 0) A.hooks.splice(i, 1);
    return this;
  }
}

function createHook(fns) {
  return new AsyncHook(fns);
}

// The providers of Node's async wraps, by number (uv's handles and Node's requests).
const asyncWrapProviders = Object.freeze({
  __proto__: null,
  NONE: 0, DIRHANDLE: 1, DNSCHANNEL: 2, ELDHISTOGRAM: 3, FILEHANDLE: 4, FILEHANDLECLOSEREQ: 5, BLOBREADER: 6,
  FSEVENTWRAP: 7, FSREQCALLBACK: 8, FSREQPROMISE: 9, GETADDRINFOREQWRAP: 10, GETNAMEINFOREQWRAP: 11,
  HEAPSNAPSHOT: 12, HTTP2SESSION: 13, HTTP2STREAM: 14, HTTP2PING: 15, HTTP2SETTINGS: 16, HTTPINCOMINGMESSAGE: 17,
  HTTPCLIENTREQUEST: 18, JSSTREAM: 19, JSUDPWRAP: 20, MESSAGEPORT: 21, PIPECONNECTWRAP: 22, PIPESERVERWRAP: 23,
  PIPEWRAP: 24, PROCESSWRAP: 25, PROMISE: 26, QUERYWRAP: 27, QUIC_ENDPOINT: 28, QUIC_LOGSTREAM: 29,
  QUIC_PACKET: 30, QUIC_SESSION: 31, QUIC_STREAM: 32, QUIC_UDP: 33, SHUTDOWNWRAP: 34, SIGNALWRAP: 35,
  STATWATCHER: 36, STREAMPIPE: 37, TCPCONNECTWRAP: 38, TCPSERVERWRAP: 39, TCPWRAP: 40, TTYWRAP: 41,
  UDPSENDWRAP: 42, UDPWRAP: 43, SIGINTWATCHDOG: 44, WORKER: 45, WORKERHEAPSNAPSHOT: 46, WRITEWRAP: 47,
  ZLIB: 48, CHECKPRIMEREQUEST: 49, PBKDF2REQUEST: 50, KEYPAIRGENREQUEST: 51, KEYGENREQUEST: 52,
  KEYEXPORTREQUEST: 53, CIPHERREQUEST: 54, DERIVEBITSREQUEST: 55, HASHREQUEST: 56, RANDOMBYTESREQUEST: 57,
  RANDOMPRIMEREQUEST: 58, SCRYPTREQUEST: 59, SIGNREQUEST: 60, TLSWRAP: 61, VERIFYREQUEST: 62,
  HMACREQUEST: 63, TLSCONNECTWRAP: 64, INSPECTORJSBINDING: 65,
});

module.exports = {
  AsyncLocalStorage,
  createHook,
  executionAsyncId: () => A.now.id,
  triggerAsyncId: () => A.now.trigger,
  executionAsyncResource: () => A.now.resource,
  asyncWrapProviders,
  AsyncResource,
};
