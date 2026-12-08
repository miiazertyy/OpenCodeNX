// node:async_hooks — AsyncLocalStorage keeps its store across awaits and
// callbacks only within one synchronous run here; AsyncResource runs its
// callbacks in place.
'use strict';

class AsyncResource {
  constructor(type, opts) { this.type = type; }
  runInAsyncScope(fn, thisArg, ...args) { return Reflect.apply(fn, thisArg, args); }
  emitDestroy() { return this; }
  asyncId() { return 1; }
  triggerAsyncId() { return 0; }
  bind(fn, thisArg) {
    const bound = (...a) => this.runInAsyncScope(fn, thisArg, ...a);
    Object.defineProperty(bound, 'length', { value: fn.length });
    bound.asyncResource = this;
    return bound;
  }
  static bind(fn, type, thisArg) { return new AsyncResource(type || fn.name || 'bound-anonymous-fn').bind(fn, thisArg); }
}

class AsyncLocalStorage {
  #store;
  #enabled = false;
  static bind(fn) { return fn; }
  static snapshot() { return (fn, ...args) => fn(...args); }
  disable() { this.#enabled = false; this.#store = undefined; }
  getStore() { return this.#enabled ? this.#store : undefined; }
  enterWith(store) { this.#enabled = true; this.#store = store; }
  run(store, callback, ...args) {
    const prev = this.#store, prevEnabled = this.#enabled;
    this.#enabled = true;
    this.#store = store;
    try {
      return callback(...args);
    } finally {
      this.#store = prev;
      this.#enabled = prevEnabled;
    }
  }
  exit(callback, ...args) {
    const prev = this.#store, prevEnabled = this.#enabled;
    this.#enabled = false;
    try {
      return callback(...args);
    } finally {
      this.#store = prev;
      this.#enabled = prevEnabled;
    }
  }
}

function createHook() { return { enable() { return this; }, disable() { return this; } }; }

module.exports = {
  AsyncLocalStorage,
  AsyncResource,
  createHook,
  executionAsyncId: () => 1,
  triggerAsyncId: () => 0,
  executionAsyncResource: () => ({}),
  asyncWrapProviders: {},
};
