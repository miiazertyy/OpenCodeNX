// node:internal/async_hooks — the symbols and ids Node's library marks its
// handles with, on bootstrap.js's state (internal.async). The emit functions
// of Node's own handles do nothing: hooks see timers, ticks and
// AsyncResources only.
'use strict';

const symbols = {
  async_id_symbol: internal.async.kAsyncId,
  trigger_async_id_symbol: internal.async.kTriggerId,
  owner_symbol: Symbol('owner_symbol'),
  init_symbol: Symbol('init'),
  before_symbol: Symbol('before'),
  after_symbol: Symbol('after'),
  destroy_symbol: Symbol('destroy'),
  promise_resolve_symbol: Symbol('promiseResolve'),
};

let defaultTriggerAsyncId = -1;

function newAsyncId() { return internal.async.newId(); }
function getOrSetAsyncId(object) {
  if (Object.hasOwn(object, symbols.async_id_symbol)) return object[symbols.async_id_symbol];
  return object[symbols.async_id_symbol] = newAsyncId();
}
function getDefaultTriggerAsyncId() { return defaultTriggerAsyncId < 0 ? 1 : defaultTriggerAsyncId; }
function defaultTriggerAsyncIdScope(triggerAsyncId, block, ...args) {
  if (triggerAsyncId === undefined) return block(...args);
  const old = defaultTriggerAsyncId;
  defaultTriggerAsyncId = triggerAsyncId;
  try {
    return block(...args);
  } finally {
    defaultTriggerAsyncId = old;
  }
}
function clearDefaultTriggerAsyncId() { defaultTriggerAsyncId = -1; }
const noop = () => {};
const no = () => false;

module.exports = {
  symbols,
  newAsyncId,
  getOrSetAsyncId,
  getDefaultTriggerAsyncId,
  defaultTriggerAsyncIdScope,
  clearDefaultTriggerAsyncId,
  executionAsyncId() { return internal.async.now.id; },
  triggerAsyncId() { return internal.async.now.trigger; },
  executionAsyncResource() { return internal.async.now.resource; },
  emitInit: noop,
  emitBefore: noop,
  emitAfter: noop,
  emitDestroy: noop,
  emitPromiseResolve: noop,
  registerDestroyHook: noop,
  clearAsyncIdStack: noop,
  hasAsyncIdStack: no,
  enabledHooksExist: no,
  initHooksExist: no,
  afterHooksExist: no,
  destroyHooksExist: no,
  promiseResolveHooksExist: no,
};
