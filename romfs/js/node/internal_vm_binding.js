// internalBinding('contextify') and the symbols under Node's lib/vm.js. A
// context is a QuickJS context of its own (nx.vmContext): its own globalThis,
// Object and Array, in this runtime, so values pass between them as they are.
// V8 puts the sandbox behind the context's global with interceptors; here
// the sandbox's properties are put on the global as accessors that read and
// write the sandbox, and what a run declares on the global is copied back.
'use strict';

const nx = internal.nx;

const symbols = {
  vm_dynamic_import_main_context_default: Symbol('vm_dynamic_import_main_context_default'),
  vm_dynamic_import_default_internal: Symbol('vm_dynamic_import_default_internal'),
  vm_dynamic_import_no_callback: Symbol('vm_dynamic_import_no_callback'),
  vm_dynamic_import_missing_flag: Symbol('vm_dynamic_import_missing_flag'),
  vm_context_no_contextify: Symbol('vm_context_no_contextify'),
};

// A contextified object (the sandbox, or a DONT_CONTEXTIFY global) → its context.
const contexts = new WeakMap();
// Errors whose stack already shows where they came from.
const decorated = new WeakSet();

const mainStack = Object.getOwnPropertyDescriptor(Error.prototype, 'stack');

// V8's console in a context of its own: there, with nothing behind it.
const consoleMethods = ['debug', 'error', 'info', 'log', 'warn', 'dir', 'dirxml', 'table', 'trace', 'group',
  'groupCollapsed', 'groupEnd', 'clear', 'count', 'countReset', 'assert', 'profile', 'profileEnd', 'time',
  'timeLog', 'timeEnd', 'timeStamp', 'context'];

function setUpRealm(global, strings) {
  const E = global.Error;
  // Errors made there get V8's `stack` too, and captureStackTrace.
  Object.defineProperty(E.prototype, 'stack', mainStack);
  Object.defineProperty(E, 'captureStackTrace', {
    value: Error.captureStackTrace, writable: true, enumerable: false, configurable: true,
  });
  Object.defineProperty(E, 'stackTraceLimit', { value: 10, writable: true, enumerable: true, configurable: true });
  const con = {};
  for (const name of consoleMethods) {
    Object.defineProperty(con, name, {
      value: { [name]() {} }[name], writable: true, enumerable: true, configurable: true,
    });
  }
  Object.defineProperty(con, Symbol.toStringTag, { value: 'console', configurable: true });
  Object.defineProperty(global, 'console', { value: con, writable: true, enumerable: false, configurable: true });
  if (!strings) {
    const refuse = () => {
      throw new global.EvalError('Code generation from strings disallowed for this context');
    };
    const F = global.Function;
    const guarded = new Proxy(F, { apply: refuse, construct: refuse });
    Object.defineProperty(global, 'eval', { value: { eval() { refuse(); } }.eval, writable: true, configurable: true });
    Object.defineProperty(global, 'Function', { value: guarded, writable: true, configurable: true });
    Object.defineProperty(F.prototype, 'constructor', { value: guarded, writable: true, configurable: true });
  }
}

function makeContext(sandbox, name, origin, strings, wasm, microtaskQueue, hostDefinedOptionId) {
  const [handle, global] = nx.vmContext();
  setUpRealm(global, strings !== false);
  const ctx = {
    __proto__: null,
    handle,
    global,
    sandbox: null,
    name,
    base: new Map(),        // the global's own properties when it was made
    getters: new Map(),     // key → the accessor that reads the sandbox
  };
  if (sandbox === symbols.vm_context_no_contextify) {
    contexts.set(global, ctx);
    return global;
  }
  ctx.sandbox = sandbox;
  for (const key of Reflect.ownKeys(global)) ctx.base.set(key, Object.getOwnPropertyDescriptor(global, key));
  contexts.set(sandbox, ctx);
  return sandbox;
}

function contextOf(object) {
  return (object !== null && (typeof object === 'object' || typeof object === 'function')) ?
    contexts.get(object) : undefined;
}

// The sandbox's names, its prototypes' included (V8 reads them through it).
function sandboxKeys(sandbox) {
  const keys = new Set();
  for (let o = sandbox; o !== null && o !== Object.prototype; o = Object.getPrototypeOf(o)) {
    for (const key of Reflect.ownKeys(o)) keys.add(key);
  }
  return keys;
}

// Before a run: each name of the sandbox reads and writes it from the global.
function syncIn(ctx) {
  const { global, sandbox, getters, base } = ctx;
  const keys = sandboxKeys(sandbox);
  for (const [key, get] of getters) {
    if (keys.has(key)) continue;
    const d = Object.getOwnPropertyDescriptor(global, key);
    if (d && d.get === get) {
      delete global[key];
      if (base.has(key)) Object.defineProperty(global, key, base.get(key));
    }
    getters.delete(key);
  }
  for (const key of keys) {
    const d = Object.getOwnPropertyDescriptor(global, key);
    if (d && getters.has(key) && d.get === getters.get(key)) continue;
    if (d && !d.configurable) {
      // Declared there (var, function): it keeps its own slot.
      if ('value' in d && d.writable) {
        try { global[key] = sandbox[key]; } catch { /* a getter that throws */ }
      }
      continue;
    }
    const get = () => sandbox[key];
    const set = (v) => { Reflect.set(sandbox, key, v); };
    let enumerable = true;
    const own = Object.getOwnPropertyDescriptor(sandbox, key);
    if (own) enumerable = own.enumerable;
    Object.defineProperty(global, key, { get, set, enumerable, configurable: true });
    getters.set(key, get);
  }
}

// After a run: what it declared or deleted on the global, on the sandbox too.
function syncOut(ctx) {
  const { global, sandbox, getters, base } = ctx;
  for (const [key, get] of getters) {
    const d = Object.getOwnPropertyDescriptor(global, key);
    if (d && d.get === get) continue;
    getters.delete(key);
    if (!d) {
      delete sandbox[key];
      continue;
    }
    copyOut(sandbox, key, d);
  }
  for (const key of Reflect.ownKeys(global)) {
    if (getters.has(key)) continue;
    const d = Object.getOwnPropertyDescriptor(global, key);
    const b = base.get(key);
    if (b && sameDescriptor(b, d)) continue;
    copyOut(sandbox, key, d);
  }
}

function sameDescriptor(a, b) {
  return Object.is(a.value, b.value) && a.get === b.get && a.set === b.set;
}

function copyOut(sandbox, key, d) {
  try {
    if ('value' in d) {
      if (!Object.is(sandbox[key], d.value)) Reflect.set(sandbox, key, d.value);
    } else {
      Object.defineProperty(sandbox, key, { get: d.get, set: d.set, enumerable: d.enumerable, configurable: true });
    }
  } catch { /* the sandbox would not take it */ }
}

// ── Errors: V8's "file:line", the line and a caret above the stack ──

function frameOf(err) {
  let stack;
  try { stack = err.stack; } catch { return null; }
  if (typeof stack !== 'string') return null;
  const m = /\n {4}at (?:.*? \()?(.*):(\d+):(\d+)\)?(?:\n|$)/.exec(stack);
  return m ? { stack, file: m[1], line: +m[2], col: +m[3] } : null;
}

function sourceLine(code, lineOffset, line) {
  const lines = code.split('\n');
  const i = line - 1 - lineOffset;
  return i >= 0 && i < lines.length ? lines[i].replace(/\r$/, '') : undefined;
}

function setStack(err, stack) {
  try {
    Object.defineProperty(err, 'stack', { value: stack, writable: true, enumerable: false, configurable: true });
  } catch { /* frozen */ }
}

function isErrorObject(e) {
  return e !== null && typeof e === 'object' && internal.classOf(e) === 'Error';
}

function arrowFor(text, col, err) {
  let start = Math.max(0, col - 1);
  let len = 1;
  // V8 points a throw at its statement.
  const before = text.slice(0, start);
  const t = /\bthrow\s+$/.exec(before);
  if (t) start = t.index;
  // and underlines the token a SyntaxError names.
  const m = /'([^']+)'$/.exec(String(err.message));
  if (m && text.startsWith(m[1], start)) len = m[1].length;
  return ' '.repeat(start) + '^'.repeat(len);
}

// A SyntaxError's first frame is its place in the source, which V8 shows
// above the stack instead; a thrown error's first frame stays.
function decorate(err, code, filename, lineOffset, columnOffset, syntax) {
  if (!isErrorObject(err) || decorated.has(err)) return;
  const f = frameOf(err);
  if (!f || f.file !== filename) return;
  const text = sourceLine(code, lineOffset, f.line);
  if (text === undefined) return;
  decorated.add(err);
  const col = f.line === lineOffset + 1 ? f.col - columnOffset : f.col;
  let stack = f.stack;
  if (syntax) stack = stack.replace(`\n    at ${f.file}:${f.line}:${f.col}`, '');
  setStack(err, `${filename}:${f.line}\n${text}\n${arrowFor(text, col, err)}\n\n${stack}`);
}

function timeoutError(timeout) {
  const err = new Error(`Script execution timed out after ${timeout}ms`);
  err.code = 'ERR_SCRIPT_EXECUTION_TIMEOUT';
  return err;
}

function isTimeout(e) {
  return e !== null && typeof e === 'object' && Object.getPrototypeOf(e) === Object.prototype &&
    e.timedOut === true && Object.keys(e).length === 1;
}

// The magic comments V8 reads off a script.
function magicComment(code, name) {
  const re = new RegExp(`(?:^|\\n)\\s*//[#@]\\s*${name}=\\s*(\\S+)\\s*$`, 'gm');
  let m, last;
  while ((m = re.exec(code)) !== null) last = m[1];
  return last;
}

function evaluate(ctx, code, filename, lineOffset, columnOffset, timeout, displayErrors, compileOnly) {
  const sync = ctx && ctx.sandbox !== null;
  if (sync) syncIn(ctx);
  try {
    return nx.vmEval(ctx ? ctx.handle : null, code, filename, lineOffset, columnOffset, timeout, compileOnly);
  } catch (e) {
    if (isTimeout(e)) throw timeoutError(timeout);
    if (displayErrors) decorate(e, code, filename, lineOffset, columnOffset, compileOnly);
    throw e;
  } finally {
    if (sync) syncOut(ctx);
  }
}

function cachedDataOf(code) {
  return require('buffer').Buffer.from(`nxvm1:${code.length}`);
}

class ContextifyScript {
  #code;
  #filename;
  #lineOffset;
  #columnOffset;

  constructor(code, filename, lineOffset, columnOffset, cachedData, produceCachedData, parsingContext) {
    code = `${code}`;
    const ctx = parsingContext === undefined ? null : contextOf(parsingContext) || null;
    // Compiled here to report a SyntaxError now, as V8 does; each run compiles again.
    evaluate(ctx && ctx.sandbox === null ? ctx : (ctx ? { ...ctx, sandbox: null } : null),
             code, filename, lineOffset, columnOffset, -1, true, true);
    this.#code = code;
    this.#filename = filename;
    this.#lineOffset = lineOffset;
    this.#columnOffset = columnOffset;
    // V8 cannot use another engine's cache: it says it rejected it.
    if (cachedData !== undefined) this.cachedDataRejected = true;
    if (produceCachedData) {
      this.cachedData = cachedDataOf(code);
      this.cachedDataProduced = true;
    }
    this.sourceURL = magicComment(code, 'sourceURL');
    this.sourceMapURL = magicComment(code, 'sourceMappingURL');
  }

  runInContext(contextifiedObject, timeout, displayErrors, breakOnSigint, breakOnFirstLine) {
    let ctx = null;
    if (contextifiedObject !== null && contextifiedObject !== undefined) {
      ctx = contextOf(contextifiedObject);
      if (!ctx) throw new TypeError('contextifiedObject must be a vm.Context');
    }
    return evaluate(ctx, this.#code, this.#filename, this.#lineOffset, this.#columnOffset,
                    timeout, displayErrors, false);
  }

  createCachedData() {
    return cachedDataOf(this.#code);
  }
}

// vm.compileFunction: the body in V8's own wrapper, "function (params) {\n...\n}",
// compiled in the parsing context, under `with` for each context extension.
// The sandbox's names are put on that global now, for the calls to come.
function compileFunction(code, filename, lineOffset, columnOffset, cachedData, produceCachedData,
                         parsingContext, contextExtensions, params) {
  const ctx = parsingContext === undefined ? null : contextOf(parsingContext) || null;
  const list = params || [];
  const fnSrc = `function (${list.join(', ')}) {\n${code}\n}`;
  let fn;
  if (contextExtensions && contextExtensions.length) {
    const n = contextExtensions.length;
    let head = '(function () {';
    for (let i = 0; i < n; i++) head += ` with (arguments[${i}])`;
    // All on the wrapper's line, so the body keeps its lines.
    const maker = evaluate(ctx, `${head} return (${fnSrc}); })`,
                           filename, lineOffset - 1, columnOffset, -1, true, false);
    fn = Reflect.apply(maker, undefined, contextExtensions);
  } else {
    fn = evaluate(ctx, `(${fnSrc})`, filename, lineOffset - 1, columnOffset,
                  -1, true, false);
  }
  const result = { function: fn, sourceMapURL: magicComment(code, 'sourceMappingURL') };
  if (cachedData !== undefined) result.cachedDataRejected = true;
  if (produceCachedData) {
    result.cachedData = cachedDataOf(code);
    result.cachedDataProduced = true;
  }
  return result;
}

const constants = {
  measureMemory: {
    mode: { SUMMARY: 0, DETAILED: 1 },
    execution: { DEFAULT: 0, EAGER: 1 },
  },
};

// V8's estimate, from this runtime's own count.
function measureMemory(mode) {
  const used = nx.sysinfo().rss || 0;
  const total = { jsMemoryEstimate: used, jsMemoryRange: [used, used] };
  return Promise.resolve(mode === constants.measureMemory.mode.DETAILED ?
    { total, current: total, other: [] } : { total });
}

module.exports = {
  contextify: {
    ContextifyScript,
    compileFunction,
    constants,
    makeContext,
    measureMemory,
    containsModuleSyntax: () => false,
    shouldRetryAsESM: () => false,
  },
  symbols,
  isContext: (object) => contextOf(object) !== undefined,
  contextOf,
};
