// node:internal/async_hooks — the symbols and ids Node's library marks its
// handles with. No hooks run here (async_hooks.createHook is a stub), so the
// emit functions do nothing.
'use strict';

const symbols = {
  async_id_symbol: Symbol('asyncId'),
  trigger_async_id_symbol: Symbol('triggerAsyncId'),
  owner_symbol: Symbol('owner_symbol'),
  init_symbol: Symbol('init'),
  before_symbol: Symbol('before'),
  after_symbol: Symbol('after'),
  destroy_symbol: Symbol('destroy'),
  promise_resolve_symbol: Symbol('promiseResolve'),
};

let asyncIdCounter = 1;
let defaultTriggerAsyncId = -1;

function newAsyncId() { return ++asyncIdCounter; }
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
  executionAsyncId() { return 1; },
  triggerAsyncId() { return 0; },
  executionAsyncResource() { return {}; },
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
