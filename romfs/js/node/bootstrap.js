// bootstrap.js: `node` on QuickJS. This file evaluates to a function that
// nxsh_js.cpp calls with the native functions (nx) and the command's
// arguments; it sets up the globals and returns the hooks the C++ event loop
// calls (main, next, run, beforeExit, exit, uncaught, rejection, and the ES
// module loader's resolveModule, moduleSource and metaResolve).
//
// The modules (fs, path, util...) are the other files of this folder, loaded
// on first use. Their behaviour and messages follow Node.js 22.
(function (nx, argv) {
'use strict';

const VERSION = 'v22.23.5';
const EXEC_PATH = '/usr/bin/node';

const internal = { nx, VERSION, EXEC_PATH };

// What QuickJS lacks of recent JavaScript.
if (typeof Symbol.dispose !== 'symbol') Object.defineProperty(Symbol, 'dispose', { value: Symbol('Symbol.dispose') });
if (typeof Symbol.asyncDispose !== 'symbol') Object.defineProperty(Symbol, 'asyncDispose', { value: Symbol('Symbol.asyncDispose') });

// ── Errors: V8's `stack` ("Name: message" then the frames) ──────────────────

// Where each CommonJS wrapper starts, to fix the columns of its first line.
const wrapperOffsets = new Map();
// ES modules' files: their frames name them by URL, as V8 does (file:///...).
const esmFiles = new Set();
// -e/stdin modules: Node shows their URL as it builds it, unencoded (…/[eval1]).
const rawUrlFiles = new Set();
// ES modules imported with a query or a fragment (./m.mjs?v=2): id → [file, "?v=2"].
const idSuffixes = new Map();
const fileOfId = (id) => (idSuffixes.has(id) ? idSuffixes.get(id)[0] : id);
function fileURLOf(p) {
  const q = idSuffixes.get(p);
  if (q) return fileURLOf(q[0]) + q[1];
  return 'file://' + (rawUrlFiles.has(p) ? p : encodeURI(p).replace(/[?#]/g, encodeURIComponent));
}
const WRAPPER_NAME = '__nx_cjs';
let stackTraceLimit = 10;
// NODE_NX_INTERNALS=1 shows the frames of these modules too (to debug them).
const showInternals = Boolean(nx.env().NODE_NX_INTERNALS);

const hiddenNatives = /^(?:Function\.(?:call|apply)|call|apply|Reflect\.(?:apply|construct)|String\.concat|RegExp\.\[Symbol\.(?:replace|split|match|matchAll|search)\]|\[Symbol\.(?:replace|split|match|matchAll|search)\])(?: \[as \w+\])?$/;
// Each frame of a QuickJS backtrace as V8 prints it, with whether it is
// one of node's own (hidden unless NODE_NX_INTERNALS is set).
function parseFrames(raw) {
  const out = [];
  for (const line of raw.split('\n')) {
    if (!line) continue;
    let m = /^ {4}at (.*?) \((.*)\)$/.exec(line);
    let name, loc, parseLoc = false;
    if (m) { name = m[1]; loc = m[2]; } else {
      // A line with no name is a syntax error's place, which QuickJS puts
      // first: V8 shows it under the arrow, not as a frame (shownFrames).
      m = /^ {4}at (.*)$/.exec(line);
      if (!m) continue;
      name = ''; loc = m[1]; parseLoc = true;
    }
    const internal = loc.startsWith('node:internal');
    const lm = /^(.*):(\d+):(\d+)$/.exec(loc);
    if (lm && lm[2] === '1' && wrapperOffsets.has(lm[1])) {
      loc = `${lm[1]}:1:${Math.max(1, +lm[3] - wrapperOffsets.get(lm[1]))}`;
    } else if (lm && esmFiles.has(lm[1])) {
      loc = `${fileURLOf(lm[1])}:${lm[2]}:${lm[3]}`;
    }
    let text;
    if (name === WRAPPER_NAME || name.endsWith(`.${WRAPPER_NAME}`)) text = `    at Object.<anonymous> (${loc})`;
    else if (name === '' || name === '<anonymous>' || name === '<eval>') text = `    at ${loc}`;
    else if (loc === 'native') {
      // V8 shows no frame for these: call and apply, Reflect's, the concat
      // QuickJS makes of a template, and RegExp's methods behind String's.
      if (hiddenNatives.test(name)) continue;
      text = `    at ${name} (<anonymous>)`;
    }
    else text = `    at ${name} (${loc})`;
    out.push({ text, internal, native: loc === 'native', parseLoc });
  }
  // A native that node's own code called (nx's) is part of node's insides.
  for (let i = 0; i + 1 < out.length; i++) if (out[i].native && out[i + 1].internal) out[i].internal = true;
  return out;
}

function frameLimit() {
  return typeof Error.stackTraceLimit === 'number' ? Math.max(0, Error.stackTraceLimit) : stackTraceLimit;
}

function shownFrames(frames) {
  const shown = frames.filter((f) => showInternals || !f.internal);
  // A syntax error's place only when there is nothing else to show
  const calls = shown.filter((f) => !f.parseLoc);
  return (calls.length ? calls : shown).map((f) => f.text).slice(0, frameLimit());
}

function frameLines(raw) {
  return shownFrames(parseFrames(raw));
}

const kIsNodeError = Symbol.for('nx.isNodeError');
internal.kIsNodeError = kIsNodeError;
// Node's own errors show their code: "TypeError [ERR_X]: message".
function errorHeader(err) {
  try {
    if (err[kIsNodeError] && err.code !== undefined) {
      const name = `${err.name} [${err.code}]`;
      const msg = err.message === undefined ? '' : `${err.message}`;
      return msg ? `${name}: ${msg}` : name;
    }
    return Error.prototype.toString.call(err);
  } catch {
    return 'Error';
  }
}

function setOwnStack(obj, value) {
  try {
    Object.defineProperty(obj, 'stack', { value, writable: true, configurable: true, enumerable: false });
  } catch { /* frozen */ }
}

Object.defineProperty(Error.prototype, 'stack', {
  configurable: true,
  enumerable: false,
  get() {
    const raw = nx.errorFrames(this);
    if (raw === undefined) return undefined;
    const frames = frameLines(raw);
    const s = errorHeader(this) + (frames.length ? '\n' + frames.join('\n') : '');
    setOwnStack(this, s);
    return s;
  },
  set(v) { setOwnStack(this, v); },
});

Error.stackTraceLimit = stackTraceLimit;
Error.captureStackTrace = function captureStackTrace(obj, fn) {
  if (obj === null || (typeof obj !== 'object' && typeof obj !== 'function')) {
    throw codeError(TypeError, 'ERR_INVALID_ARG_TYPE', invalidArgType('object', 'object', obj));
  }
  const raw = nx.errorFrames(new Error()) || '';
  let all = parseFrames(raw).slice(1);   // this function
  if (typeof fn === 'function' && fn.name) {
    // Frames are named as V8 does: "f", "Type.f", "new f", "X.g [as f]".
    const name = fn.name;
    const i = all.findIndex(({ text }) => {
      const m = /^ {4}at (?:new )?(.*?)(?: \[as ([^\]]*)\])?(?: \(.*\))?$/.exec(text);
      if (!m) return false;
      return m[1] === name || m[1].endsWith(`.${name}`) || m[2] === name;
    });
    if (i >= 0) all = all.slice(i + 1);
  }
  const frames = shownFrames(all);
  let header;
  const own = Object.getOwnPropertyDescriptor(obj, 'stack');
  try { header = errorHeader(obj); } catch { header = 'Error'; }
  if (own && !own.configurable) return;
  setOwnStack(obj, header + (frames.length ? '\n' + frames.join('\n') : ''));
};

// The location (file, line, column) an error comes from: its first frame.
const kSyntaxPlace = Symbol('nx.syntaxPlace');
function errorLocation(err) {
  if (err && Object.prototype.hasOwnProperty.call(err, kSyntaxPlace)) return err[kSyntaxPlace];
  let raw;
  try { raw = nx.errorFrames(err); } catch { return null; }
  if (!raw) return null;
  // A syntax error: the place QuickJS's parser gives, first.
  const pm = /^ {4}at ([^()\n]*):(\d+):(\d+)\n(?: {4}span (\d+)\n)?/.exec(raw);
  if (pm) {
    let col = +pm[3];
    if (pm[2] === '1' && wrapperOffsets.has(pm[1])) col = Math.max(1, col - wrapperOffsets.get(pm[1]));
    const span = pm[4] === undefined ? 1 : +pm[4];
    return { file: esmFiles.has(pm[1]) ? fileURLOf(pm[1]) : pm[1], line: +pm[2], col, parse: true, span };
  }
  for (const line of frameLines(raw)) {
    const m = /\((.*):(\d+):(\d+)\)$/.exec(line) || /^ {4}at (.*):(\d+):(\d+)$/.exec(line);
    if (m) return { file: m[1], line: +m[2], col: +m[3] };
  }
  return null;
}

internal.errorLocation = errorLocation;

// Node 22.23.5's own frames over a syntax error, by where it compiled the code.
const cjsLoadFrames = ['wrapSafe (node:internal/modules/cjs/loader:1713:18)',
  'Module._compile (node:internal/modules/cjs/loader:1755:20)', 'Object..js (node:internal/modules/cjs/loader:1913:10)',
  'Module.load (node:internal/modules/cjs/loader:1505:32)', 'Function._load (node:internal/modules/cjs/loader:1309:12)',
  'wrapModuleLoad (node:internal/modules/cjs/loader:254:19)'];
const evalScriptFrames = ['makeContextifyScript (node:internal/vm:185:14)', 'compileScript (node:internal/process/execution:383:10)'];
const esmEvalFrames = ['compileSourceTextModule (node:internal/modules/esm/utils:346:16)',
  'ModuleLoader.createModuleWrap (node:internal/modules/esm/loader:266:12)'];
const runEsmFrames = ['asyncRunEntryPointWithESMLoader (node:internal/modules/run_main:117:11)',
  'Object.runEntryPointWithESMLoader (node:internal/modules/run_main:139:19)'];
const cjsMainTail = ['Function.executeUserEntryPoint [as runMain] (node:internal/modules/run_main:171:5)',
  'node:internal/main/run_main_module:36:49'];
const cjsRequireTail = ['Module.require (node:internal/modules/cjs/loader:1527:12)',
  'require (node:internal/modules/helpers:147:16)'];
const nodeSyntaxFrames = {
  cjsMain: [...cjsLoadFrames, ...cjsMainTail],
  cjsRequire: [...cjsLoadFrames, ...cjsRequireTail],
  checkCjs: ['wrapSafe (node:internal/modules/cjs/loader:1713:18)', 'checkSyntax (node:internal/main/check_syntax:78:3)'],
  checkEsm: ['checkSyntax (node:internal/main/check_syntax:74:5)'],
  eval: [...evalScriptFrames, 'evalTypeScript (node:internal/process/execution:256:22)', 'node:internal/main/eval_string:74:3'],
  evalCjs: [...evalScriptFrames, 'node:internal/process/execution:447:25', '[eval]-wrapper:6:24',
    'runScriptInContext (node:internal/process/execution:444:60)', 'evalFunction (node:internal/process/execution:88:30)',
    'evalScript (node:internal/process/execution:100:3)', 'node:internal/main/eval_string:74:3'],
  stdin: [...evalScriptFrames, 'evalTypeScript (node:internal/process/execution:256:22)', 'node:internal/main/eval_stdin:53:5',
    'Socket.<anonymous> (node:internal/process/execution:201:5)', 'Socket.emit (node:events:531:35)',
    'endReadableNT (node:internal/streams/readable:1698:12)',
    'process.processTicksAndRejections (node:internal/process/task_queues:89:21)'],
  evalEsm: [...esmEvalFrames, 'ModuleLoader.eval (node:internal/modules/esm/loader:306:23)', 'node:internal/process/execution:73:24',
    ...runEsmFrames, 'evalModuleEntryPoint (node:internal/process/execution:72:47)', 'node:internal/main/eval_string:38:3'],
  evalTsEsm: [...esmEvalFrames, 'node:internal/process/execution:317:29', ...runEsmFrames,
    'evalTypeScriptModuleEntryPoint (node:internal/process/execution:311:47)',
    'evalTypeScript (node:internal/process/execution:249:12)', 'node:internal/main/eval_string:74:3'],
};
function esmImportFrames(ts, main) {
  return ['compileSourceTextModule (node:internal/modules/esm/utils:346:16)',
    'ModuleLoader.moduleStrategy (node:internal/modules/esm/translators:110:18)',
    ...(ts ? ['ModuleLoader.<anonymous> (node:internal/modules/esm/translators:661:10)'] : []),
    '#translate (node:internal/modules/esm/loader:559:20)', 'afterLoad (node:internal/modules/esm/loader:612:29)',
    'ModuleLoader.loadAndTranslate (node:internal/modules/esm/loader:617:12)',
    '#createModuleJob (node:internal/modules/esm/loader:640:36)',
    '#getJobFromResolveResult (node:internal/modules/esm/loader:353:34)',
    'ModuleLoader.getModuleJobForImport (node:internal/modules/esm/loader:321:41)',
    ...(main ? ['async onImport.tracePromise.__proto__ (node:internal/modules/esm/loader:680:25)'] : [])];
}

// A TypeScript error's frames go on with the loader's that stripped it.
const tsCjsFrames = ['Module._compile (node:internal/modules/cjs/loader:1733:15)', ...cjsLoadFrames.slice(2)];
const tsEsmFrames = ['ModuleLoader.<anonymous> (node:internal/modules/esm/translators:660:29)',
  '#translate (node:internal/modules/esm/loader:559:20)', 'afterLoad (node:internal/modules/esm/loader:612:29)',
  'ModuleLoader.loadAndTranslate (node:internal/modules/esm/loader:617:12)',
  '#createModuleJob (node:internal/modules/esm/loader:640:36)',
  '#getJobFromResolveResult (node:internal/modules/esm/loader:353:34)',
  'ModuleLoader.getModuleJobForImport (node:internal/modules/esm/loader:321:41)'];
const kLoaderFramed = Symbol('nx.loaderFramed');
function addTsLoaderFrames(err, frames) {
  if (!err || typeof err !== 'object' || err[kLoaderFramed] ||
      (err.code !== 'ERR_INVALID_TYPESCRIPT_SYNTAX' && err.code !== 'ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX')) return err;
  const lines = String(err.stack).split('\n');
  const i = lines.findIndex((l) => l.startsWith('    at stripTypeScriptModuleTypes (node:internal/modules/typescript:'));
  if (i < 0) return err;
  const out = [];
  let n = 0;
  for (const l of [...lines.slice(0, i + 1), ...frames.map((f) => `    at ${f}`), ...lines.slice(i + 1)]) {
    if (l.startsWith('    at ') && ++n > frameLimit()) continue;
    out.push(l);
  }
  setOwnStack(err, out.join('\n'));
  Object.defineProperty(err, kLoaderFramed, { value: true, configurable: true });
  return err;
}

// The place of a SyntaxError that compiling `file` gave, or null for any
// other error (one the code threw, a JSON.parse's, another file's).
function compileErrorPlace(err, file) {
  if (!(err instanceof SyntaxError)) return null;
  const loc = errorLocation(err);
  if (!loc || !loc.parse) return null;
  const f = loc.file.startsWith('file://') ? decodeURIComponent(loc.file.slice(7)) : loc.file;
  return f === file ? loc : null;
}

// A compile error's stack as Node's: its own frames, then the code's.
function withNodeFrames(err, frames) {
  let raw = '';
  try { raw = nx.errorFrames(err) || ''; } catch {}
  const user = parseFrames(raw).filter((f) => !f.parseLoc && (showInternals || !f.internal)).map((f) => f.text);
  const all = [...frames.map((f) => `    at ${f}`), ...user].slice(0, frameLimit());
  setOwnStack(err, errorHeader(err) + (all.length ? '\n' + all.join('\n') : ''));
  return err;
}

// The wrapper's own `})` is past the end of a CommonJS module's code; an
// error there is V8's "Unexpected end of input", or a `}` too many.
function fixWrapperSyntaxError(err, loc, content) {
  const lines = content.split('\n');
  if (loc.line <= lines.length) return;
  let at = content.length;
  try {
    const r = internal.load('internal_ts_strip').strip(content);
    if (r.error && r.error.start < content.length && content[r.error.start] === '}') at = r.error.start;
  } catch {}
  const before = content.slice(0, at).split('\n');
  const place = { file: loc.file, line: before.length, col: before[before.length - 1].length + 1, parse: true,
    span: at < content.length ? 1 : 0 };
  const message = at < content.length ? "Unexpected token '}'" : 'Unexpected end of input';
  Object.defineProperty(err, kSyntaxPlace, { value: place, configurable: true });
  Object.defineProperty(err, 'message', { value: message, writable: true, configurable: true, enumerable: false });
  setOwnStack(err, errorHeader(err));
}

// Node's errors with a code: "TypeError [ERR_X]: message", code 'ERR_X'.
function codeError(Base, code, message) {
  const err = new Base(message);
  Object.defineProperties(err, {
    [kIsNodeError]: { value: true, enumerable: false, writable: false, configurable: true },
    toString: { value() { return `${this.name} [${code}]: ${this.message}`; }, writable: true, configurable: true, enumerable: false },
  });
  err.code = code;
  return err;
}
internal.codeError = codeError;

function describeReceived(v) {
  if (v == null) return ` Received ${v}`;
  if (typeof v === 'function') return ` Received function ${v.name}`;
  if (typeof v === 'object') {
    if (v.constructor && v.constructor.name) return ` Received an instance of ${v.constructor.name}`;
    return ` Received ${internal.inspect(v, { depth: -1 })}`;
  }
  let shown = internal.inspect(v, { colors: false });
  if (shown.length > 28) shown = `${shown.slice(0, 25)}...`;
  return ` Received type ${typeof v} (${shown})`;
}

const classTypes = new Set(['Array', 'ArrayBuffer', 'Buffer', 'DataView', 'Date', 'Error', 'Function', 'Map', 'Object', 'Promise', 'RegExp', 'Set', 'TypedArray', 'Uint8Array', 'URL', 'AbortSignal', 'EventEmitter']);
function invalidArgType(name, expected, actual) {
  const list = Array.isArray(expected) ? expected : [expected];
  const types = [], instances = [], other = [];
  for (const t of list) {
    if (['string', 'function', 'number', 'object', 'boolean', 'bigint', 'symbol'].includes(t)) types.push(t);
    else if (classTypes.has(t)) instances.push(t);
    else other.push(t);
  }
  if (instances.length && types.includes('object')) {
    types.splice(types.indexOf('object'), 1);
    instances.push('Object');
  }
  let msg = name.endsWith(' argument') ? `The ${name} ` : `The ${name.includes('.') ? 'property' : 'argument'} '${name}' `;
  if (!name.endsWith(' argument')) msg = `The "${name}" ${name.includes('.') ? 'property' : 'argument'} `;
  msg += 'must be ';
  const join = (a, w) => a.length === 1 ? a[0] : a.length === 2 ? `${a[0]} ${w} ${a[1]}` : `${a.slice(0, -1).join(', ')}, ${w} ${a[a.length - 1]}`;
  const parts = [];
  if (types.length) parts.push(`${types.length > 1 ? 'one of type' : 'of type'} ${join(types, 'or')}`);
  if (instances.length) parts.push(`an instance of ${join(instances, 'or')}`);
  if (other.length) parts.push(other.length > 1 ? `one of ${join(other, 'or')}` : other[0].toLowerCase() === other[0] ? `a ${other[0]}` : other[0]);
  msg += join(parts, 'or') + '.';
  return msg + describeReceived(actual);
}
internal.invalidArgType = invalidArgType;
internal.argTypeError = (name, expected, actual) => codeError(TypeError, 'ERR_INVALID_ARG_TYPE', invalidArgType(name, expected, actual));
internal.validateString = (v, name) => { if (typeof v !== 'string') throw internal.argTypeError(name, 'string', v); };
internal.validateFunction = (v, name) => { if (typeof v !== 'function') throw internal.argTypeError(name, 'Function', v); };
internal.validateNumber = (v, name) => { if (typeof v !== 'number') throw internal.argTypeError(name, 'number', v); };
internal.validateObject = (v, name) => { if (v === null || typeof v !== 'object' || Array.isArray(v)) throw internal.argTypeError(name, 'Object', v); };
internal.outOfRange = (name, range, v) => codeError(RangeError, 'ERR_OUT_OF_RANGE',
  `The value of "${name}" is out of range. It must be ${range}. Received ${typeof v === 'number' && Number.isInteger(v) && Math.abs(v) >= 1000 ? String(v).replace(/(\d)(?=(\d{3})+$)/g, '$1_') : internal.inspect(v)}`);
internal.invalidArgValue = (name, v, reason = 'is invalid') => codeError(TypeError, 'ERR_INVALID_ARG_VALUE',
  `The ${name.includes('.') ? 'property' : 'argument'} '${name}' ${reason}. Received ${internal.inspect(v)}`);

// A system error from the natives ({__nxSysError, code, errno, ...}) as Node's.
function sysError(e) {
  if (!e || typeof e !== 'object' || !e.__nxSysError) return e;
  const err = new Error(e.message);
  if (e.name === 'SystemError') {
    Object.defineProperty(err, 'name', { value: 'SystemError', writable: true, configurable: true, enumerable: false });
    void err.stack;
    delete err.name;
    err.code = e.code;
    return err;
  }
  err.errno = e.errno;
  err.code = e.code;
  err.syscall = e.syscall;
  if (e.path !== undefined) err.path = e.path;
  if (e.dest !== undefined) err.dest = e.dest;
  return err;
}
internal.sysError = sysError;
// Calls a native and turns its system errors into Node's.
internal.sys = function sys(fn, ...args) {
  try {
    return fn(...args);
  } catch (e) {
    throw sysError(e);
  }
};

// ── Types: QuickJS's class of an object, learnt from samples ────────────────

const classNames = new Map();
function probe(name, v) {
  const id = nx.classId(v);
  if (id && !classNames.has(id)) classNames.set(id, name);
}
probe('Array', []);
probe('Error', new Error());
probe('Number', new Number(0));
probe('String', new String(''));
probe('Boolean', new Boolean(false));
probe('Symbol', Object(Symbol()));
probe('BigInt', Object(0n));
probe('Arguments', (function () { return arguments; })());
probe('Arguments', new Function('return arguments')());
probe('Date', new Date(0));
probe('RegExp', /x/);
probe('ArrayBuffer', new ArrayBuffer(0));
if (typeof SharedArrayBuffer === 'function') probe('SharedArrayBuffer', new SharedArrayBuffer(0));
probe('DataView', new DataView(new ArrayBuffer(0)));
probe('Map', new Map());
probe('Set', new Set());
probe('WeakMap', new WeakMap());
probe('WeakSet', new WeakSet());
if (typeof WeakRef === 'function') probe('WeakRef', new WeakRef({}));
probe('Map Iterator', new Map().entries());
probe('Set Iterator', new Set().values());
probe('Array Iterator', [].values());
probe('String Iterator', ''[Symbol.iterator]());
probe('RegExp String Iterator', 'a'.matchAll(/a/g));
probe('Generator', (function* () {})());
probe('AsyncGenerator', (async function* () {})());
probe('GeneratorFunction', function* () {});
probe('AsyncFunction', async function () {});
probe('AsyncGeneratorFunction', async function* () {});
probe('Promise', Promise.resolve());
probe('Proxy', new Proxy({}, {}));
probe('Object', {});
for (const T of [Int8Array, Uint8Array, Uint8ClampedArray, Int16Array, Uint16Array, Int32Array, Uint32Array,
  Float32Array, Float64Array, BigInt64Array, BigUint64Array, ...(typeof Float16Array === 'function' ? [Float16Array] : [])]) {
  probe(T.name, new T(0));
}
// The class name ('Map', 'Uint8Array', 'Generator'...) or undefined.
internal.classOf = (v) => classNames.get(nx.classId(v));
internal.proxyDetails = nx.proxyDetails;
internal.promiseState = nx.promiseState;

// ── Built-in modules ────────────────────────────────────────────────────────

const builtinNames = ['_http_agent', '_http_client', '_http_common', '_http_incoming', '_http_outgoing',
  '_http_server', '_stream_duplex', '_stream_passthrough', '_stream_readable', '_stream_transform', '_stream_wrap',
  '_stream_writable', '_tls_common', '_tls_wrap', 'assert', 'assert/strict', 'async_hooks', 'buffer', 'child_process',
  'cluster', 'console', 'constants', 'crypto', 'dgram', 'diagnostics_channel', 'dns', 'dns/promises', 'domain',
  'events', 'fs', 'fs/promises', 'http', 'http2', 'https', 'inspector', 'inspector/promises', 'module', 'net', 'os',
  'path', 'path/posix', 'path/win32', 'perf_hooks', 'process', 'punycode', 'querystring', 'readline',
  'readline/promises', 'repl', 'stream', 'stream/consumers', 'stream/promises', 'stream/web', 'string_decoder', 'sys',
  'timers', 'timers/promises', 'tls', 'trace_events', 'tty', 'url', 'util', 'util/types', 'v8', 'vm', 'wasi',
  'worker_threads', 'zlib'];
const builtinSet = new Set(builtinNames);
// Modules whose file is another's.
const builtinFiles = {
  sys: 'util', 'path/posix': 'path', 'internal/util/types': 'util_types', 'internal/abort_controller': 'internal_event_target',
  'internal/util/inspect': 'internal_inspect', 'internal/util/comparisons': 'internal_comparisons',
  _stream_duplex: 'internal_streams_duplex', _stream_passthrough: 'internal_streams_passthrough',
  _stream_readable: 'internal_streams_readable', _stream_transform: 'internal_streams_transform',
  _stream_writable: 'internal_streams_writable',
};
const builtinCache = new Map();
const moduleLoadList = [];   // process.moduleLoadList: the builtins loaded, in order
let exposeInternals = false;   // node --expose-internals: require('internal/...')
internal.builtinNames = builtinNames;

function isBuiltin(name) {
  if (typeof name !== 'string') return false;
  if (name.startsWith('node:')) name = name.slice(5);
  return builtinSet.has(name) || name === 'test' || name === 'test/reporters' || name === 'sqlite' || name === 'sea';
}
internal.isBuiltin = isBuiltin;
// Node's BuiltinModule questions, for the module hooks.
const schemeOnly = new Set(['test', 'test/reporters', 'sqlite', 'sea']);
internal.BuiltinModule = {
  canBeRequiredByUsers: (id) => builtinSet.has(id) || schemeOnly.has(id),
  canBeRequiredWithoutScheme: (id) => builtinSet.has(id),
  normalizeRequirableId(id) {
    if (id.startsWith('node:')) {
      const bare = id.slice(5);
      return builtinSet.has(bare) || schemeOnly.has(bare) ? bare : undefined;
    }
    return builtinSet.has(id) ? id : undefined;
  },
};

// A module's file: "internal/streams/end-of-stream" is internal_streams_end_of_stream.js.
function builtinFile(name) {
  return builtinFiles[name] || name.replace(/[/-]/g, '_');
}
let sysWarned = false;
function loadBuiltin(name) {
  if (name.startsWith('node:')) name = name.slice(5);
  if (name === 'process') return process;
  if (name === 'sys' && !sysWarned) {
    sysWarned = true;   // as Node's lib/sys.js, once loaded
    emitWarning('sys is deprecated. Use util instead.', 'DeprecationWarning', 'DEP0025');
  }
  const file = builtinFile(name);
  if (builtinCache.has(file)) return builtinCache.get(file).exports;
  const src = nx.loadBuiltin(file);
  if (src === undefined) {
    if (name.startsWith('internal')) throw new Error(`OpenCodeNX's node lacks its module ${name}`);
    // Modules this console has no use for: present, with a clear error.
    const mod = { exports: unsupportedModule(name) };
    builtinCache.set(file, mod);
    return mod.exports;
  }
  const mod = { exports: {}, id: name };
  builtinCache.set(file, mod);
  moduleLoadList.push(`NativeModule ${name}`);
  const fn = nx.evalScript(`(function (exports, require, module, internal) {${src}\n})`, `node:${name}`);
  try {
    fn.call(mod.exports, mod.exports, requireBuiltin, mod, internal);
  } catch (e) {
    builtinCache.delete(file);
    throw e;
  }
  return mod.exports;
}
// The require of the modules of this folder: the public ones and internal/...
function requireBuiltin(name) {
  if (typeof name === 'string' && name.startsWith('internal/')) return loadBuiltin(name);
  if (!isBuiltin(name)) throw new Error(`no built-in module ${name}`);
  return loadBuiltin(name);
}
internal.require = requireBuiltin;

function unsupportedModule(name) {
  const fail = () => {
    throw codeError(Error, 'ERR_NOT_SUPPORTED', `node:${name} is not available in OpenCodeNX's node`);
  };
  return new Proxy({}, {
    get(t, k) {
      if (k === Symbol.toPrimitive || k === 'then' || typeof k === 'symbol' || k === '__esModule') return undefined;
      return fail;
    },
  });
}

// ── The event loop: timers, immediates, I/O callbacks, nextTick ─────────────

let timerSeq = 1;
const timers = new Map();      // id → Timeout
const immediates = [];         // Immediate
const ops = [];                // callbacks of finished I/O (child_process, fetch, stdin)
let ready = [];                // what this turn of the loop runs, one per run()
let pendingRefs = 0;           // things in flight that keep the process alive (stdin reads...)
const ticks = [];
let tickScheduled = false;

function nowMs() { return nx.monoNs() / 1e6; }
const startMono = nowMs();
internal.startMono = startMono;

// ── Async context ───────────────────────────────────────────────────────────
// node's async context frame (AsyncLocalStorage's stores, the active domain):
// a callback keeps the frame it was scheduled in and runs in it. QuickJS
// keeps it itself from each then() or await to its job (JS_SetAsyncContext).
const getFrame = nx.asyncContext;
const setFrame = nx.setAsyncContext;
internal.getFrame = getFrame;
internal.setFrame = setFrame;

// async_hooks: the resource each callback belongs to (a Timeout, an
// Immediate, a tick, an AsyncResource), the one that made it, and the hooks
// createHook enabled, called for those resources.
const kAsyncId = Symbol('async_id_symbol');
const kTriggerId = Symbol('trigger_async_id_symbol');
const topResource = {};
const asyncNow = { id: 1, trigger: 0, resource: topResource };   // 1: the main script
const asyncHooks = [];
let asyncIdSeq = 1;
function callHooks(name, ...args) {
  for (const h of asyncHooks.slice()) if (typeof h[name] === 'function') h[name](...args);
}
function asyncInit(resource, type) {
  const id = ++asyncIdSeq;
  resource[kAsyncId] = id;
  resource[kTriggerId] = asyncNow.id;
  if (asyncHooks.length) callHooks('init', id, type, asyncNow.id, resource);
  return id;
}
function asyncEnter(resource) {
  const prior = [asyncNow.id, asyncNow.trigger, asyncNow.resource];
  asyncNow.id = resource[kAsyncId];
  asyncNow.trigger = resource[kTriggerId];
  asyncNow.resource = resource;
  if (asyncHooks.length) callHooks('before', asyncNow.id);
  return prior;
}
function asyncExit(prior) {
  if (asyncHooks.length) callHooks('after', asyncNow.id);
  [asyncNow.id, asyncNow.trigger, asyncNow.resource] = prior;
}
// Destroy hooks run later, together, as Node runs them (from a native immediate).
let pendingDestroys = [];
function asyncDestroy(resource) {
  if (asyncHooks.length) pendingDestroys.push(resource[kAsyncId]);
}
function flushDestroys() {
  if (!pendingDestroys.length) return;
  const ids = pendingDestroys;
  pendingDestroys = [];
  for (const id of ids) callHooks('destroy', id);
}
internal.async = {
  kAsyncId, kTriggerId, now: asyncNow, hooks: asyncHooks, init: asyncInit, enter: asyncEnter, exit: asyncExit,
  destroy: asyncDestroy, newId: () => ++asyncIdSeq, topResource,
};

class Timeout {
  constructor(callback, after, args, repeat) {
    after = Number(after);
    if (!(after >= 1 && after <= 2147483647)) {
      if (after > 2147483647) emitWarning(`${after} does not fit into a 32-bit signed integer.\nTimeout duration was set to 1.`, 'TimeoutOverflowWarning');
      after = 1;
    }
    this._idleTimeout = after;
    this._onTimeout = callback;
    this._timerArgs = args;
    this._repeat = repeat ? after : null;
    this._destroyed = false;
    this._ref = true;
    this._id = timerSeq++;
    this._due = nowMs() + after;
    this._seq = this._id;
    this._frame = getFrame();
    asyncInit(this, 'Timeout');
    timers.set(this._id, this);
  }
  ref() { this._ref = true; return this; }
  unref() { this._ref = false; return this; }
  hasRef() { return this._ref; }
  refresh() {
    if (!this._destroyed) {
      this._due = nowMs() + this._idleTimeout;
      this._seq = timerSeq++;
      timers.set(this._id, this);
    }
    return this;
  }
  close() { clearTimeout(this); return this; }
  [Symbol.toPrimitive]() { return this._id; }
  [Symbol.dispose]() { clearTimeout(this); }
}
class Immediate {
  constructor(callback, args) {
    this._onImmediate = callback;
    this._argv = args;
    this._destroyed = false;
    this._ref = true;
    this._frame = getFrame();
    asyncInit(this, 'Immediate');
    immediates.push(this);
  }
  ref() { this._ref = true; return this; }
  unref() { this._ref = false; return this; }
  hasRef() { return this._ref; }
  [Symbol.dispose]() { clearImmediate(this); }
}
internal.Timeout = Timeout;
internal.Immediate = Immediate;

function setTimeout(callback, after, ...args) {
  internal.validateFunction(callback, 'callback');
  return new Timeout(callback, after, args, false);
}
function setInterval(callback, after, ...args) {
  internal.validateFunction(callback, 'callback');
  return new Timeout(callback, after, args, true);
}
function clearTimeout(t) {
  if (t == null) return;
  if (typeof t === 'number' || typeof t === 'string') t = timers.get(+t);
  if (t instanceof Timeout) {
    if (!t._destroyed) asyncDestroy(t);
    t._destroyed = true;
    timers.delete(t._id);
  }
}
function setImmediate(callback, ...args) {
  internal.validateFunction(callback, 'callback');
  return new Immediate(callback, args);
}
function clearImmediate(im) {
  if (im instanceof Immediate) {
    if (!im._destroyed) asyncDestroy(im);
    im._destroyed = true;
    const i = immediates.indexOf(im);
    if (i >= 0) immediates.splice(i, 1);
  }
}

internal.timers = { setTimeout, setInterval, clearTimeout, setImmediate, clearImmediate };

// I/O that finished: its callback runs from the loop, as Node's would.
internal.enqueue = (fn) => { ops.push([fn, getFrame()]); };
// Something in flight that keeps the process alive until unref'd.
internal.ref = () => { pendingRefs++; };
internal.unref = () => { if (pendingRefs > 0) pendingRefs--; };

function nextTick(callback, ...args) {
  internal.validateFunction(callback, 'callback');
  if (process._exiting) return;
  const tick = { callback, args, frame: getFrame() };
  asyncInit(tick, 'TickObject');
  ticks.push(tick);
  if (!tickScheduled) {
    tickScheduled = true;
    Promise.resolve().then(drainTicksJob);
  }
}
function drainTicks() {
  tickScheduled = false;
  while (ticks.length) {
    const tick = ticks.shift();
    const prior = getFrame();
    setFrame(tick.frame);
    const priorAsync = asyncEnter(tick);
    tick.callback(...tick.args);   // a throw keeps the tick's frame for the uncaught handler
    asyncExit(priorAsync);
    asyncDestroy(tick);
    setFrame(prior);
  }
}
internal.drainTicks = drainTicks;
internal.hasTicks = () => ticks.length > 0;
// From a promise job: a tick that throws is an uncaught exception, handled
// in its own frame (a domain's), and the queue goes on if it was handled.
function drainTicksJob() {
  for (;;) {
    try {
      drainTicks();
      return;
    } catch (err) {
      fatal(err, 'uncaughtException');
    }
  }
}

function queueMicrotask(callback) {
  internal.validateFunction(callback, 'callback');
  Promise.resolve().then(() => callback());
}

function hasRefedWork() {
  if (ops.length || ready.length || pendingRefs > 0) return true;
  for (const im of immediates) if (im._ref) return true;
  for (const t of timers.values()) if (t._ref) return true;
  return false;
}

// Milliseconds until something can run; -1 when nothing keeps the loop alive.
function next() {
  if (ready.length || ops.length) return 0;
  if (!hasRefedWork()) return -1;   // an unref'd immediate does not keep it
  if (immediates.length) return 0;
  let due = Infinity;
  for (const t of timers.values()) if (t._due < due) due = t._due;
  if (due === Infinity) return pendingRefs > 0 ? 20 : -1;
  return Math.max(0, due - nowMs());
}

// A turn of the loop: expired timers, then I/O callbacks, then immediates;
// one callback per call, so that promise jobs run between them.
function fillReady() {
  flushDestroys();
  if (internal.onPoll) internal.onPoll();   // sockets (internal/net_binding)
  const now = nowMs();
  const due = [...timers.values()].filter((t) => t._due <= now).sort((a, b) => a._due - b._due || a._seq - b._seq);
  for (const t of due) ready.push(['timer', t]);
  for (const op of ops.splice(0)) ready.push(['op', op]);
  for (const im of immediates.splice(0)) ready.push(['immediate', im]);
}

function run() {
  asyncNow.id = 0;   // the loop's own turn: no resource
  asyncNow.trigger = 0;
  asyncNow.resource = topResource;
  if (!ready.length) fillReady();
  if (!ready.length) return;
  const [kind, item] = ready.shift();
  if (kind === 'timer') {
    if (item._destroyed || item._due > nowMs() + 1) return;
    if (item._repeat !== null) {
      item._due = Math.max(item._due + item._repeat, nowMs());
      item._seq = timerSeq++;
    } else {
      item._destroyed = true;
      timers.delete(item._id);
    }
    // A callback that throws leaves its frame for the uncaught handler
    // (a domain's), which goes back to none after (fatal).
    let done = false;
    setFrame(item._frame);
    const priorAsync = asyncEnter(item);
    try {
      item._onTimeout(...item._timerArgs);
      done = true;
    } finally {
      if (done) {
        asyncExit(priorAsync);
        if (item._destroyed) asyncDestroy(item);
        setFrame(undefined);
      }
      drainTicks();
    }
  } else if (kind === 'op') {
    let done = false;
    setFrame(item[1]);
    try {
      item[0]();
      done = true;
    } finally {
      if (done) setFrame(undefined);
      drainTicks();
    }
  } else if (!item._destroyed) {
    item._destroyed = true;
    let done = false;
    setFrame(item._frame);
    const priorAsync = asyncEnter(item);
    try {
      item._onImmediate(...item._argv);
      done = true;
    } finally {
      if (done) {
        asyncExit(priorAsync);
        asyncDestroy(item);
        setFrame(undefined);
      }
      drainTicks();
    }
  }
}

// ── process ─────────────────────────────────────────────────────────────────

const env = nx.env();
const envOriginal = { ...env };
internal.envOriginal = envOriginal;

const proc = {
  version: VERSION,
  versions: { node: VERSION.slice(1), brotli: '1.1.0', quickjs: nx.sysinfo().quickjs, v8: '12.4.254.21-node.21', uv: '1.49.2', modules: '127', icu: '78.3', cldr: '48.0', tz: '2026e' },
  arch: nx.sysinfo().arch,
  platform: 'linux',
  release: { name: 'node', lts: 'Jod' },
  execPath: EXEC_PATH,
  argv0: 'node',
  title: 'node',
  pid: nx.sysinfo().pid,
  ppid: 1,
  env,
  domain: null,
  exitCode: undefined,
  config: { variables: {} },
  features: { inspector: false, debug: false, uv: true, ipv6: true, tls_alpn: true, tls_sni: true, tls_ocsp: true, tls: true, cached_builtins: true, require_module: true, typescript: 'strip' },
  _exiting: false,
};

// process.emitWarning: Node's (internal/process/warning), loaded when first
// used; its warnings are printed by the 'warning' listener main() adds.
let warningModule;
function lazyWarning() {
  warningModule ??= loadBuiltin('internal/process/warning');
  return warningModule;
}
function emitWarning(warning, type, code, ctor) {
  return lazyWarning().emitWarning(warning, type, code, ctor);
}
internal.emitWarning = emitWarning;


internal.load = loadBuiltin;   // modules of this folder that users cannot require
let utilModule = null;
internal.inspect = (v, o) => {
  if (!utilModule) utilModule = loadBuiltin('util');
  return utilModule.inspect(v, o);
};
internal.format = (...a) => {
  if (!utilModule) utilModule = loadBuiltin('util');
  return utilModule.format(...a);
};

// ── process ─────────────────────────────────────────────────────────────────

const EventEmitter = loadBuiltin('events');
const processCtor = { process: function () {} }.process;
const processProto = Object.create(EventEmitter.prototype, {
  constructor: { value: processCtor, writable: true, configurable: true, enumerable: false },
});
const process = Object.setPrototypeOf(proc, processProto);
EventEmitter.call(process);
internal.process = process;

function toExitCode(code, name) {
  if (code === undefined || code === null) return undefined;
  if (typeof code === 'string' && /^\s*-?\d+\s*$/.test(code)) code = +code;
  if (typeof code !== 'number' || !Number.isInteger(code)) {
    throw typeof code === 'number'
      ? internal.outOfRange(name, 'an integer', code)
      : internal.argTypeError(name, 'number', code);
  }
  return code;
}

let exitCodeValue;
Object.defineProperty(process, 'exitCode', {
  configurable: true, enumerable: true,
  get() { return exitCodeValue; },
  set(v) { exitCodeValue = toExitCode(v, 'code'); },
});

function emitExit() {
  if (process._exiting) return;
  process._exiting = true;
  process.emit('exit', exitCodeValue ?? 0);
}

const hrBase = nx.monoNs();
function hrtime(prev) {
  const ns = nx.monoNs() - hrBase + 1e9;
  let s = Math.floor(ns / 1e9), n = Math.floor(ns % 1e9);
  if (prev !== undefined) {
    if (!Array.isArray(prev)) throw internal.argTypeError('time', 'Array', prev);
    if (prev.length !== 2) throw codeError(RangeError, 'ERR_OUT_OF_RANGE', `The value of "time" is out of range. It must be 2. Received ${prev.length}`);
    s -= prev[0];
    n -= prev[1];
    if (n < 0) { s--; n += 1e9; }
  }
  return [s, n];
}
hrtime.bigint = () => BigInt(Math.floor(nx.monoNs() - hrBase + 1e9));

Object.assign(process, {
  cwd() { return nx.cwd(); },
  chdir(dir) {
    if (internal.worker) throw codeError(TypeError, 'ERR_WORKER_UNSUPPORTED_OPERATION', 'process.chdir() is not supported in workers');
    internal.validateString(dir, 'directory');
    try {
      nx.chdir(dir);
    } catch (e) {
      const err = sysError(e);
      err.message = `${err.code}: ${err.message.replace(/^\w+: /, '').replace(/, chdir.*$/, '')}, chdir ${nx.cwd()} -> '${dir}'`;
      err.dest = dir;
      err.path = nx.cwd();
      throw err;
    }
  },
  exit(code) {
    if (code !== undefined) process.exitCode = code;
    emitExit();
    nx.exit(exitCodeValue ?? 0);
  },
  reallyExit(code) { nx.exit(toExitCode(code, 'code') ?? 0); },
  abort() { nx.write(2, 'node: aborted\n'); nx.exit(134); },
  kill(pid, sig) {
    if (pid === process.pid) {
      process.exitCode = 128 + 15;
      emitExit();
      nx.exit(143);
    }
    const e = new Error('kill ESRCH');
    Object.assign(e, { errno: -3, code: 'ESRCH', syscall: 'kill' });
    throw e;
  },
  nextTick,
  emitWarning,
  hrtime,
  uptime() { return (nowMs() - startMono) / 1000; },
  memoryUsage: Object.assign(function memoryUsage() {
    const rss = nx.sysinfo().rss;
    return { rss: rss + 30e6, heapTotal: rss, heapUsed: rss, external: 0, arrayBuffers: 0 };
  }, { rss() { return nx.sysinfo().rss + 30e6; } }),
  cpuUsage(prev) {
    const us = Math.floor((nowMs() - startMono) * 1000);
    return prev ? { user: us - prev.user, system: 0 - prev.system } : { user: us, system: 0 };
  },
  resourceUsage() {
    return { userCPUTime: Math.floor((nowMs() - startMono) * 1000), systemCPUTime: 0, maxRSS: Math.floor(nx.sysinfo().rss / 1024) };
  },
  constrainedMemory() { return 256 * 1024 * 1024; },
  availableMemory() { return 256 * 1024 * 1024 - nx.sysinfo().rss; },
  umask() { return 0o22; },
  getuid() { return 1000; },
  geteuid() { return 1000; },
  getgid() { return 1000; },
  getegid() { return 1000; },
  getgroups() { return [1000]; },
  binding(name) { throw codeError(Error, 'ERR_INVALID_MODULE', `No such module: ${name}`); },
  getBuiltinModule(id) { return isBuiltin(id) ? loadBuiltin(id) : undefined; },
  loadEnvFile(path = '.env') { loadEnvFile(path, true); },
  setUncaughtExceptionCaptureCallback(fn) { process._captureFn = fn; },
  hasUncaughtExceptionCaptureCallback() { return !!process._captureFn; },
  setSourceMapsEnabled() {},
  allowedNodeEnvironmentFlags: new Set(),
});

for (const [name, fd] of [['stdout', 1], ['stderr', 2], ['stdin', 0]]) {
  let stream;
  Object.defineProperty(process, name, {
    configurable: true, enumerable: true,
    get() {
      if (!stream) stream = loadBuiltin('tty')._stdio(fd);
      return stream;
    },
    set(v) { stream = v; },
  });
}

// The rest of Node's process: debugging and profiling hooks with nothing to
// hook here, the ids of the one user, reports, finalization.
{
  const permissionDenied = (syscall) => {
    const err = new Error(`${syscall} EPERM`);
    Object.assign(err, { errno: -1, code: 'EPERM', syscall });
    return err;
  };
  const idSetter = (name, current) => function (id) {
    if (typeof id !== 'number' && typeof id !== 'string') throw internal.argTypeError('id', ['number', 'string'], id);
    if (id !== current() && id !== 'switch') throw permissionDenied(name);
  };
  const finalizers = { exit: [], beforeExit: [] };
  const runFinalizers = (event) => {
    for (const { ref, fn } of finalizers[event].splice(0)) {
      const obj = ref.deref();
      if (obj !== undefined) fn(obj, event);
    }
  };
  let debugPort = 9229;
  Object.assign(process, {
    _rawDebug(...args) { nx.write(2, `${internal.format(...args)}\n`); },
    moduleLoadList,
    _linkedBinding(name) { throw codeError(Error, 'ERR_INVALID_MODULE', `No such binding was linked: ${name}`); },
    dlopen(module, filename) {
      throw codeError(Error, 'ERR_DLOPEN_FAILED', `${filename}: native addons (.node) cannot run on this console`);
    },
    _getActiveRequests() { return []; },
    _getActiveHandles() { return [...timers.values()].filter((t) => t._ref); },
    getActiveResourcesInfo() {
      const out = [];
      for (const t of timers.values()) if (t._ref) out.push('Timeout');
      for (const im of immediates) if (im._ref) out.push('Immediate');
      return out;
    },
    _kill(pid, sig) {
      try { process.kill(pid, sig); return 0; } catch (e) { return e.errno ?? -1; }
    },
    threadCpuUsage(prev) { return process.cpuUsage(prev); },
    execve(file) {
      internal.validateString(file, 'execPath');
      throw codeError(Error, 'ERR_FEATURE_UNAVAILABLE_ON_PLATFORM',
        'The feature process.execve is unavailable on the current platform, which is being used to run Node.js');
    },
    ref(maybeRefable) {
      const fn = maybeRefable?.[Symbol.for('nodejs.ref')] || maybeRefable?.ref;
      if (typeof fn === 'function') fn.call(maybeRefable);
    },
    unref(maybeRefable) {
      const fn = maybeRefable?.[Symbol.for('nodejs.unref')] || maybeRefable?.unref;
      if (typeof fn === 'function') fn.call(maybeRefable);
    },
    finalization: {
      register(obj, callback) { finalizers.exit.push({ ref: new WeakRef(obj), fn: callback }); },
      registerBeforeExit(obj, callback) { finalizers.beforeExit.push({ ref: new WeakRef(obj), fn: callback }); },
      unregister(obj) {
        for (const list of Object.values(finalizers)) {
          for (let i = list.length - 1; i >= 0; i--) if (list[i].ref.deref() === obj) list.splice(i, 1);
        }
      },
    },
    openStdin() {
      process.stdin.resume();
      return process.stdin;
    },
    assert: loadBuiltin('util').deprecate((value, message) => {
      if (!value) loadBuiltin('assert').ok(value, message);
    }, 'process.assert() is deprecated. Please use the `assert` module instead.', 'DEP0100'),
    _fatalException(er) { return fatal(er, 'uncaughtException'); },
    _tickCallback() { drainTicks(); },
    _debugProcess() {},
    _debugEnd() {},
    _startProfilerIdleNotifier() {},
    _stopProfilerIdleNotifier() {},
    initgroups(user, extraGroup) {
      if (typeof user !== 'number' && typeof user !== 'string') throw internal.argTypeError('user', ['number', 'string'], user);
      void extraGroup;
      throw permissionDenied('initgroups');
    },
    setgroups(groups) {
      if (!Array.isArray(groups)) throw internal.argTypeError('groups', 'Array', groups);
      if (groups.length !== 1 || groups[0] !== process.getgid()) throw permissionDenied('setgroups');
    },
    setegid: idSetter('setegid', () => process.getegid()),
    seteuid: idSetter('seteuid', () => process.geteuid()),
    setgid: idSetter('setgid', () => process.getgid()),
    setuid: idSetter('setuid', () => process.getuid()),
    _preload_modules: [],
  });
  Object.defineProperty(process, 'sourceMapsEnabled', {
    configurable: true, enumerable: true,
    get() { return Module.getSourceMapsSupport().enabled; },
  });
  Object.defineProperty(process, 'debugPort', {
    configurable: true, enumerable: true,
    get() { return debugPort; },
    set(v) { debugPort = v; },
  });
  let report;
  Object.defineProperty(process, 'report', {
    configurable: true, enumerable: true,
    get() { return report ||= makeReport(); },
  });
  process.on('exit', () => runFinalizers('exit'));
  process.on('beforeExit', () => runFinalizers('beforeExit'));
  process.setSourceMapsEnabled = function setSourceMapsEnabled(val) {
    Module.setSourceMapsSupport(Boolean(val));
  };
}

// process.report: Node's diagnostic report, with what this console can say.
function makeReport() {
  const settings = {
    directory: '', filename: '', compact: false, excludeNetwork: false, signal: 'SIGUSR2',
    reportOnFatalError: false, reportOnSignal: false, reportOnUncaughtException: false, excludeEnv: false,
  };
  let seq = 0;
  const getReport = (err, trigger = 'GetReport') => {
    const os = loadBuiltin('os');
    const now = new Date();
    const stack = (err instanceof Error ? err.stack : new Error().stack) || '';
    const lines = stack.split('\n');
    return {
      header: {
        reportVersion: 5, event: 'JavaScript API', trigger, filename: null,
        dumpEventTime: now.toISOString().replace(/\.\d+Z$/, 'Z'), dumpEventTimeStamp: String(now.getTime()),
        processId: process.pid, threadId: 0, cwd: process.cwd(), commandLine: process.argv.slice(),
        nodejsVersion: process.version, wordSize: 64, arch: process.arch, platform: process.platform,
        componentVersions: { ...process.versions }, release: { ...process.release },
        osName: os.type(), osRelease: os.release(), osVersion: os.version(), osMachine: os.machine(),
        cpus: os.cpus(), networkInterfaces: settings.excludeNetwork ? [] : [], host: os.hostname(),
      },
      javascriptStack: {
        message: lines[0] || 'No stack.',
        stack: lines.slice(1).map((l) => l.trim()).filter(Boolean),
        errorProperties: err && typeof err === 'object' ? Object.fromEntries(Object.entries(err)) : {},
      },
      javascriptHeap: { totalMemory: process.memoryUsage().heapTotal, usedMemory: process.memoryUsage().heapUsed, heapSpaces: {} },
      nativeStack: [],
      resourceUsage: process.resourceUsage(),
      uvthreadResourceUsage: process.resourceUsage(),
      libuv: [],
      workers: [],
      environmentVariables: settings.excludeEnv ? {} : { ...process.env },
      userLimits: {},
      sharedObjects: [],
    };
  };
  return Object.assign(Object.create(null), {
    writeReport(file, err) {
      if (typeof file === 'object' && file !== null) {
        err = file;
        file = undefined;
      }
      if (!file) {
        const d = new Date();
        const p2 = (n) => String(n).padStart(2, '0');
        file = settings.filename || `report.${d.getFullYear()}${p2(d.getMonth() + 1)}${p2(d.getDate())}.`
          + `${p2(d.getHours())}${p2(d.getMinutes())}${p2(d.getSeconds())}.${process.pid}.0.${String(++seq).padStart(3, '0')}.json`;
      }
      const target = path.resolve(settings.directory || process.cwd(), file);
      const rep = getReport(err, 'API');
      rep.header.filename = file;
      loadBuiltin('fs').writeFileSync(target, JSON.stringify(rep, null, settings.compact ? 0 : 2) + '\n');
      nx.write(2, `\nWriting Node.js report to file: ${file}\nNode.js report completed\n`);
      return file;
    },
    getReport(err) { return getReport(err); },
  }, settings);
}

function loadEnvFile(path, strict) {
  let text;
  try {
    text = nx.utf8Decode(nx.readFile(path));
  } catch (e) {
    if (strict) throw sysError(e);
    nx.write(2, `node: ${path}: not found\n`);
    nx.exit(9);
  }
  for (const line of text.split(/\r?\n/)) {
    const m = /^\s*(?:export\s+)?([\w.-]+)\s*=\s*(.*)?\s*$/.exec(line);
    if (!m) continue;
    let v = (m[2] || '').trim();
    if (/^(['"`])[\s\S]*\1$/.test(v)) {
      const q = v[0];
      v = v.slice(1, -1);
      if (q === '"') v = v.replace(/\\n/g, '\n');
    } else {
      v = v.replace(/\s+#.*$/, '');
    }
    if (!(m[1] in env)) env[m[1]] = v;
  }
}

// ── Globals ─────────────────────────────────────────────────────────────────

// A global made on first use, then an ordinary writable property.
function lazyGlobal(name, make, enumerable = false) {
  Object.defineProperty(globalThis, name, {
    configurable: true, enumerable,
    get() {
      const v = make();
      Object.defineProperty(globalThis, name, { value: v, writable: true, configurable: true, enumerable });
      return v;
    },
    set(v) { Object.defineProperty(globalThis, name, { value: v, writable: true, configurable: true, enumerable }); },
  });
}
function defineGlobal(name, value, enumerable = false) {
  Object.defineProperty(globalThis, name, { value, writable: true, configurable: true, enumerable });
}

// QuickJS's own globals that V8 (Node 22) has not: its InternalError (the
// errors it throws keep their class) and Float16Array.
delete globalThis.InternalError;
delete globalThis.Float16Array;

defineGlobal('global', globalThis, true);
defineGlobal('process', process);
defineGlobal('setTimeout', setTimeout, true);
defineGlobal('clearTimeout', clearTimeout, true);
defineGlobal('setInterval', setInterval, true);
defineGlobal('clearInterval', clearTimeout, true);
defineGlobal('setImmediate', setImmediate, true);
defineGlobal('clearImmediate', clearImmediate, true);
defineGlobal('queueMicrotask', queueMicrotask, true);
lazyGlobal('console', () => loadBuiltin('console'));
lazyGlobal('Buffer', () => loadBuiltin('buffer').Buffer);
lazyGlobal('atob', () => loadBuiltin('buffer').atob, true);
lazyGlobal('btoa', () => loadBuiltin('buffer').btoa, true);
lazyGlobal('Blob', () => loadBuiltin('buffer').Blob);
lazyGlobal('File', () => loadBuiltin('buffer').File);
lazyGlobal('TextEncoder', () => loadBuiltin('util').TextEncoder);
lazyGlobal('TextDecoder', () => loadBuiltin('util').TextDecoder);
lazyGlobal('structuredClone', () => loadBuiltin('internal_clone').structuredClone, true);
lazyGlobal('URL', () => loadBuiltin('url').URL);
lazyGlobal('URLSearchParams', () => loadBuiltin('url').URLSearchParams);
for (const n of ['EventTarget', 'Event', 'CustomEvent', 'AbortController', 'AbortSignal', 'DOMException']) {
  lazyGlobal(n, () => loadBuiltin('internal_event_target')[n]);
}
for (const n of ['fetch', 'Headers', 'Request', 'Response', 'FormData']) {
  lazyGlobal(n, () => loadBuiltin('internal_fetch')[n], n === 'fetch');
}
lazyGlobal('performance', () => loadBuiltin('perf_hooks').performance, true);
lazyGlobal('crypto', () => loadBuiltin('internal_crypto_webcrypto').crypto, true);
lazyGlobal('Crypto', () => loadBuiltin('internal_crypto_webcrypto').Crypto);
lazyGlobal('CryptoKey', () => loadBuiltin('internal_crypto_keys').CryptoKey);
lazyGlobal('SubtleCrypto', () => loadBuiltin('internal_crypto_webcrypto').SubtleCrypto);
// Intl, written for English (internal_intl.js), and the toLocaleString
// methods that use it.
lazyGlobal('Intl', () => loadBuiltin('internal_intl').Intl);
lazyGlobal('WebAssembly', () => loadBuiltin('internal_wasm').WebAssembly);
{
  const method = (proto, name, fn) => {
    Object.defineProperty(fn, 'length', { value: 0 });
    Object.defineProperty(proto, name, { value: fn, writable: true, configurable: true });
  };
  const thisValue = (v, type, Ctor, what) => {
    if (typeof v === type) return v;
    if (v instanceof Ctor) return v.valueOf();
    throw new TypeError(`${what}.prototype.toLocaleString requires that 'this' be a ${what}`);
  };
  method(Number.prototype, 'toLocaleString', function toLocaleString(locales, options) {
    const n = thisValue(this, 'number', Number, 'Number');
    return new (loadBuiltin('internal_intl').NumberFormat)(locales, options).format(n);
  });
  method(BigInt.prototype, 'toLocaleString', function toLocaleString(locales, options) {
    const n = thisValue(this, 'bigint', BigInt, 'BigInt');
    return new (loadBuiltin('internal_intl').NumberFormat)(locales, options).format(n);
  });
  let localeCompareImpl;
  method(String.prototype, 'localeCompare', function localeCompare(that) {
    return (localeCompareImpl || (localeCompareImpl = loadBuiltin('internal_intl').localeCompare)).apply(this, arguments);
  });
  Object.defineProperty(String.prototype.localeCompare, 'length', { value: 1 });
  for (const name of ['toLocaleString', 'toLocaleDateString', 'toLocaleTimeString']) {
    method(Date.prototype, name, { [name](locales, options) {
      return loadBuiltin('internal_intl').dateToLocale(name, this, locales, options);
    } }[name]);
  }
  // Local time follows TZ, as in Node (the platform's own zone without it)
  nx.setLocalTime((t, isLocal) => (process.env.TZ === undefined ? NaN : loadBuiltin('internal_intl').localOffset(t, isLocal)));
  // V8 ends these with the zone's long name: "GMT+0100 (Central European Standard Time)"
  for (const name of ['toString', 'toTimeString']) {
    const own = Date.prototype[name];
    method(Date.prototype, name, { [name]() {
      let x;
      try {
        x = Date.prototype.getTime.call(this);
      } catch {
        throw new TypeError(`Method Date.prototype.${name} called on incompatible receiver ${loadBuiltin('internal_intl').describe(this)}`);
      }
      const s = own.call(this);
      return Number.isNaN(x) ? s : `${s} (${loadBuiltin('internal_intl').defaultZoneName(x)})`;
    } }[name]);
  }
}
lazyGlobal('navigator', () => loadBuiltin('internal_navigator').navigator, true);
lazyGlobal('Navigator', () => loadBuiltin('internal_navigator').Navigator);
for (const n of ['Performance', 'PerformanceEntry', 'PerformanceMark', 'PerformanceMeasure', 'PerformanceObserver',
  'PerformanceObserverEntryList', 'PerformanceResourceTiming']) {
  lazyGlobal(n, () => loadBuiltin('perf_hooks')[n]);
}
for (const n of ['ReadableStream', 'WritableStream', 'TransformStream', 'TextEncoderStream', 'TextDecoderStream',
  'ReadableStreamDefaultReader', 'WritableStreamDefaultWriter', 'ByteLengthQueuingStrategy', 'CountQueuingStrategy',
  'ReadableStreamBYOBReader', 'ReadableStreamBYOBRequest', 'ReadableByteStreamController',
  'ReadableStreamDefaultController', 'TransformStreamDefaultController', 'WritableStreamDefaultController',
  'CompressionStream', 'DecompressionStream']) {
  lazyGlobal(n, () => loadBuiltin('stream_web')[n]);
}
for (const n of ['MessageChannel', 'MessagePort', 'BroadcastChannel', 'MessageEvent']) {
  lazyGlobal(n, () => loadBuiltin('internal_worker_messaging')[n]);
}
lazyGlobal('WebSocket', () => loadBuiltin('internal_websocket').WebSocket);

// ── CommonJS ────────────────────────────────────────────────────────────────

const path = loadBuiltin('path');

function statKind(p) {
  let st;
  try { st = nx.stat(p, true); } catch { return 0; }
  return st === undefined ? 0 : st.isDir ? 2 : 1;
}
function readText(p) { return nx.utf8Decode(nx.readFile(p)); }

const sources = new Map();   // filename → source, for the location of errors
internal.sources = sources;
function sourceLine(file, n) {
  if (file.startsWith('file://')) file = decodeURIComponent(file.slice(7));
  let src = sources.get(file);
  if (src === undefined) {
    try { src = readText(file); } catch { return undefined; }
  }
  return src.split('\n')[n - 1];
}

const pkgCache = new Map();
function readPackage(dir) {
  const p = path.join(dir, 'package.json');
  if (pkgCache.has(p)) return pkgCache.get(p);
  let pkg = null;
  if (statKind(p) === 1) {
    try {
      pkg = JSON.parse(readText(p));
    } catch (e) {
      const err = new Error(`Invalid package config ${p}.`);
      err.code = 'ERR_INVALID_PACKAGE_CONFIG';
      throw err;
    }
  }
  pkgCache.set(p, pkg);
  return pkg;
}
// The nearest package.json above a file: {dir, pkg} or null.
function packageScope(file) {
  let dir = path.dirname(file);
  for (;;) {
    if (path.basename(dir) === 'node_modules') return null;
    const pkg = readPackage(dir);
    if (pkg) return { dir, pkg };
    const up = path.dirname(dir);
    if (up === dir) return null;
    dir = up;
  }
}
internal.packageScope = packageScope;

// package.json "exports" (and "imports"): the target for a subpath.
function resolveExportsTarget(target, conditions, subst) {
  if (typeof target === 'string') return subst === undefined ? target : target.replace(/\*/g, subst);
  if (Array.isArray(target)) {
    for (const t of target) {
      const r = resolveExportsTarget(t, conditions, subst);
      if (r !== undefined && r !== null) return r;
    }
    return undefined;
  }
  if (target && typeof target === 'object') {
    for (const k of Object.keys(target)) {
      if (k === 'default' || conditions.includes(k)) {
        const r = resolveExportsTarget(target[k], conditions, subst);
        if (r !== undefined) return r;
      }
    }
    return undefined;
  }
  return target === null ? null : undefined;
}
function resolveExports(pkgDir, exportsField, subpath, conditions) {
  let map = exportsField;
  if (typeof map === 'string' || Array.isArray(map) || (map && typeof map === 'object' && !Object.keys(map).some((k) => k.startsWith('.')))) {
    map = { '.': map };
  }
  let target;
  if (Object.prototype.hasOwnProperty.call(map, subpath) && !subpath.includes('*')) {
    target = resolveExportsTarget(map[subpath], conditions);
  } else {
    let best = null, bestSubst;
    for (const key of Object.keys(map)) {
      const star = key.indexOf('*');
      if (star < 0) {
        if (key.endsWith('/') && subpath.startsWith(key) && (!best || key.length > best.length)) { best = key; bestSubst = subpath.slice(key.length); }
        continue;
      }
      const pre = key.slice(0, star), post = key.slice(star + 1);
      if (subpath.startsWith(pre) && subpath.length >= key.length && subpath.endsWith(post) && (!best || pre.length > best.indexOf('*'))) {
        best = key;
        bestSubst = subpath.slice(pre.length, subpath.length - post.length);
      }
    }
    if (best) {
      target = best.endsWith('/') && !best.includes('*')
        ? resolveExportsTarget(map[best], conditions) + bestSubst
        : resolveExportsTarget(map[best], conditions, bestSubst);
    }
  }
  if (typeof target !== 'string') {
    const err = new Error(subpath === '.'
      ? `No "exports" main defined in ${path.join(pkgDir, 'package.json')}`
      : `Package subpath '${subpath}' is not defined by "exports" in ${path.join(pkgDir, 'package.json')}`);
    err.code = 'ERR_PACKAGE_PATH_NOT_EXPORTED';
    throw err;
  }
  return path.resolve(pkgDir, target);
}
internal.resolveExports = resolveExports;

function tryFile(p) { return statKind(p) === 1 ? p : null; }
function tryExtensions(p, exts) {
  for (const e of exts) {
    const f = tryFile(p + e);
    if (f) return f;
  }
  return null;
}
function tryPackage(dir, exts) {
  const pkg = readPackage(dir);
  if (pkg && typeof pkg.main === 'string' && pkg.main) {
    const m = path.resolve(dir, pkg.main);
    const f = tryFile(m) || tryExtensions(m, exts) || tryExtensions(path.join(m, 'index'), exts);
    if (f) return f;
  }
  return tryExtensions(path.join(dir, 'index'), exts);
}
function loadAsFileOrDir(p, exts) {
  return tryFile(p) || tryExtensions(p, exts) || (statKind(p) === 2 ? tryPackage(p, exts) : null);
}

function nodeModulePaths(from) {
  from = path.resolve(from);
  if (from === '/') return ['/node_modules'];
  const parts = from.split('/');
  const out = [];
  for (let i = parts.length; i > 1; i--) {   // the root's comes last, once
    if (parts[i - 1] === 'node_modules') continue;
    out.push(parts.slice(0, i).join('/') + '/node_modules');
  }
  out.push('/node_modules');
  return out.map((p) => p.replace(/^\/\//, '/'));
}

// A bare specifier: 'pkg' or '@scope/pkg/sub/path'.
function splitPackage(spec) {
  const parts = spec.split('/');
  const n = spec.startsWith('@') ? 2 : 1;
  return { name: parts.slice(0, n).join('/'), sub: parts.length > n ? './' + parts.slice(n).join('/') : '.' };
}

function resolvePackageImports(spec, from, conditions) {
  const scope = packageScope(from);
  if (scope && scope.pkg.imports) {
    const r = resolveExports(scope.dir, scope.pkg.imports, spec, conditions);
    return r;
  }
  const err = new TypeError(`Package import specifier "${spec}" is not defined${scope ? ` in package ${path.join(scope.dir, 'package.json')}` : ''} imported from ${from}`);
  err.code = 'ERR_PACKAGE_IMPORT_NOT_DEFINED';
  throw err;
}

const kModuleParent = Symbol('kModuleParent');
let preloading = false;   // module.isPreloading: while node -r modules load
class Module {
  constructor(id = '', parent) {
    this.id = id;
    this.path = path.dirname(id);
    this.exports = {};
    this.filename = null;
    this.loaded = false;
    this.children = [];
    this.paths = [];
    this[kModuleParent] = parent;
    if (parent && parent.children) parent.children.push(this);
  }

  require(id) {
    internal.validateString(id, 'id');
    if (id === '') throw codeError(TypeError, 'ERR_INVALID_ARG_VALUE', "The argument 'id' must be a non-empty string. Received ''");
    return Module._load(id, this, false);
  }

  _compile(content, filename) {
    sources.set(filename, content);
    if (content.startsWith('#!')) content = '//' + content.slice(2);
    if (wrapperPatched) {
      // A program that changed Module.wrap or Module.wrapper gets its wrapper.
      const fn = nx.evalScript(Module.wrap(content).replace(/;\s*$/, ''), filename);
      const req = makeRequire(this);
      return fn.call(this.exports, this.exports, req, this, filename, path.dirname(filename));
    }
    const prefix = `(function ${WRAPPER_NAME}(exports, require, module, __filename, __dirname) {`;
    wrapperOffsets.set(filename, prefix.length);
    let fn;
    try {
      fn = nx.evalScript(prefix + content + '\n})', filename);
    } catch (e) {
      const loc = compileErrorPlace(e, filename);
      if (loc) {
        fixWrapperSyntaxError(e, loc, content);
        withNodeFrames(e, this.id === '.' ? nodeSyntaxFrames.cjsMain : nodeSyntaxFrames.cjsRequire);
        // ES module syntax where it can't be retried as a module: Node warns
        // before the error, at once (node_contextify.cc).
        if (!detectsModule(this, filename) && shouldRetryAsESM(e, content, filename)) {
          lazyWarning().emitWarningSync(`Failed to load the ES module: ${filename}. Make sure to set "type": "module" ` +
            'in the nearest package.json file or use the .mjs extension.');
        }
      }
      throw e;
    }
    const require = makeRequire(this);
    return fn.call(this.exports, this.exports, require, this, filename, path.dirname(filename));
  }

  load(filename) {
    this.filename = filename;
    this.paths = nodeModulePaths(path.dirname(filename));
    let ext = path.extname(filename);
    if (!Module._extensions[ext]) ext = '.js';
    Module._extensions[ext](this, filename);
    this.loaded = true;
  }

  static _nodeModulePaths(from) { return nodeModulePaths(from); }

  static _resolveFilename(request, parent, isMain, options) {
    if (isBuiltin(request) && (request.startsWith('node:') || builtinSet.has(request))) return request;
    if (exposeInternals && typeof request === 'string' && request.startsWith('internal/')) return request;
    const exts = Object.keys(Module._extensions);
    let found = null;
    const fromDir = parent && parent.filename ? path.dirname(parent.filename) : nx.cwd();
    if (request.startsWith('#')) {
      found = loadAsFileOrDir(resolvePackageImports(request, parent && parent.filename ? parent.filename : path.join(nx.cwd(), 'x'), ['require', 'node', 'default']), exts);
    } else if (request.startsWith('/') || request.startsWith('./') || request.startsWith('../') || request === '.' || request === '..') {
      const bases = options && options.paths ? options.paths.map((p) => path.resolve(p)) : [fromDir];
      for (const b of bases) {
        found = loadAsFileOrDir(path.resolve(b, request), exts);
        if (found) break;
      }
    } else {
      const { name, sub } = splitPackage(request);
      const dirs = options && options.paths ? options.paths.flatMap((p) => nodeModulePaths(p)) : [...(parent && parent.paths && parent.paths.length ? parent.paths : nodeModulePaths(fromDir)), ...globalPaths];
      for (const nm of dirs) {
        const pkgDir = path.join(nm, name);
        if (statKind(pkgDir) !== 2) continue;
        const pkg = readPackage(pkgDir);
        if (pkg && pkg.exports !== undefined && pkg.exports !== null) {
          found = resolveExports(pkgDir, pkg.exports, sub, ['require', 'node', 'module-sync', 'default']);
          if (!tryFile(found)) found = null;
        } else {
          found = loadAsFileOrDir(path.join(nm, request), exts);
        }
        if (found) break;
      }
    }
    if (found) return found;
    const stack = [];
    for (let m = parent; m && m.filename; m = m.parent) stack.push(m.filename);
    let msg = `Cannot find module '${request}'`;
    if (stack.length) msg += '\nRequire stack:\n- ' + stack.join('\n- ');
    const err = new Error(msg);
    err.code = 'MODULE_NOT_FOUND';
    err.requireStack = stack;
    throw err;
  }

  static _load(request, parent, isMain) {
    // Node's cache of what a request from a folder resolved to: asked first,
    // before any resolving (or resolve hook)
    let relKey;
    if (parent) {
      relKey = `${parent.path}\x00${request}`;
      const known = relativeResolveCache[relKey];
      if (known !== undefined) {
        const hit = Module._cache[known];
        if (hit !== undefined) {
          if (parent.children && !parent.children.includes(hit)) parent.children.push(hit);
          return hit.exports;
        }
        delete relativeResolveCache[relKey];
      }
    }
    let filename, url, format, fromHook;
    if (resolveHooked()) ({ filename, url, format } = resolveForCJSWithHooks(request, parent, isMain));
    else filename = Module._resolveFilename(request, parent, isMain);
    if (isBuiltin(filename) && !filename.startsWith('/')) {
      if (!loadHooked()) return loadBuiltin(filename);
      // the load hooks may give a built-in's name a module of their own
      fromHook = loadBuiltinWithHooks(filename.startsWith('node:') ? filename.slice(5) : filename, url, format);
      if (!fromHook) return loadBuiltin(filename);
      format = fromHook.format;
    }
    if (exposeInternals && filename.startsWith('internal/')) return loadBuiltin(filename);
    const cached = fromHook ? undefined : Module._cache[filename];
    if (cached) {
      if (parent && parent.children && !parent.children.includes(cached)) parent.children.push(cached);
      return cached.exports;
    }
    const mod = new Module(filename, parent);
    if (isMain) {
      process.mainModule = mod;
      mod.id = '.';
      mainModule = mod;
    }
    mod[kURL] = url;
    mod[kFormat] = format;
    if (fromHook) mod[kModuleSource] = fromHook.source;
    Module._cache[filename] = mod;
    if (parent) relativeResolveCache[relKey] = filename;
    let threw = true;
    try {
      mod.load(filename);
      threw = false;
    } finally {
      if (threw) {
        delete Module._cache[filename];
        if (parent) delete relativeResolveCache[relKey];
        if (parent && parent.children) {
          const i = parent.children.indexOf(mod);
          if (i >= 0) parent.children.splice(i, 1);
        }
      }
    }
    return mod.exports;
  }

  static createRequire(filename) {
    if (typeof filename === 'object' && filename !== null && filename.href) filename = filename.href;
    if (typeof filename !== 'string') throw internal.argTypeError('filename', ['string', 'URL'], filename);
    if (filename.startsWith('file:')) filename = loadBuiltin('url').fileURLToPath(filename);
    const p = filename.endsWith('/') ? path.join(filename, 'noop.js') : filename;
    const m = new Module(p, null);
    m.filename = p;
    m.paths = nodeModulePaths(path.dirname(p));
    return makeRequire(m);
  }

  static isBuiltin(name) { return isBuiltin(name); }
  static syncBuiltinESMExports() {}
  static register() {}
  static findSourceMap() { return undefined; }
  static runMain(file = process.argv[1]) { runMainFile(file); }
}
Module._cache = Object.create(null);
Module._pathCache = Object.create(null);
const relativeResolveCache = Object.create(null);
let wrapperPatched = false;
let moduleWrapper = ['(function (exports, require, module, __filename, __dirname) { ', '\n});'];
let moduleWrap = function wrap(script) { return moduleWrapper[0] + script + moduleWrapper[1]; };
Object.defineProperty(Module, 'wrap', {
  configurable: true,
  get() { return moduleWrap; },
  set(value) { wrapperPatched = true; moduleWrap = value; },
});
Object.defineProperty(Module, 'wrapper', {
  configurable: true,
  get() { return moduleWrapper; },
  set(value) { wrapperPatched = true; moduleWrapper = value; },
});
Module.builtinModules = builtinNames.slice();
Module.Module = Module;
builtinCache.set('module', { exports: Module, id: 'module' });
const globalPaths = [];   // Node's modulePaths: $NODE_PATH, ~/.node_modules...
Module.globalPaths = globalPaths;
Module._extensions = Object.create(null);
// Node registers .js, .json and .node only (require('./x') looks for no
// other); .cjs, .mjs and TypeScript's .ts, .mts and .cts load through
// '.js', which tells them apart by their names.

// ── module.registerHooks(): Node's hooks in this thread ──
// When there are any, require() and import ask them to resolve and load
// modules: Node's resolveForCJSWithHooks() and loadSource() for require(),
// and its ES module loader's resolveSync() and loadSync() for import.
const kURL = Symbol('kURL');
const kFormat = Symbol('kFormat');
const kModuleSource = Symbol('kModuleSource');
const cjsConditions = Object.freeze(['require', 'node', 'node-addons', 'module-sync']);
const esmConditions = Object.freeze(['node', 'import', 'module-sync', 'node-addons']);
let moduleHooks;
const hooksModule = () => (moduleHooks ??= loadBuiltin('internal/modules/customization_hooks'));
const resolveHooked = () => moduleHooks !== undefined && moduleHooks.resolveHooks.length > 0;
const loadHooked = () => moduleHooks !== undefined && moduleHooks.loadHooks.length > 0;
const errorCodes = () => loadBuiltin('internal_errors').codes;

function resolveForCJSWithHooks(request, parent, isMain) {
  const h = hooksModule();
  let defaultURL;
  let defaultFilename;
  let parentURL;
  if (parent) {
    if (!parent[kURL] && parent.filename) parent[kURL] = h.convertCJSFilenameToURL(parent.filename);
    parentURL = parent[kURL];
  }
  const result = h.resolveWithHooks(request, parentURL, undefined, cjsConditions, (specifier, context) => {
    const conditions = context.conditions;
    if (conditions !== undefined && conditions !== cjsConditions && !Array.isArray(conditions)) {
      throw new (errorCodes().ERR_INVALID_ARG_VALUE)('context.conditions', conditions, 'expected an array');
    }
    if (specifier.startsWith('node:')) {
      defaultFilename = internal.BuiltinModule.normalizeRequirableId(specifier);
      if (!defaultFilename) throw new (errorCodes().ERR_UNKNOWN_BUILTIN_MODULE)(specifier);
    } else {
      defaultFilename = String(Module._resolveFilename(specifier, parent, isMain));
    }
    defaultURL = h.convertCJSFilenameToURL(defaultFilename);
    return { __proto__: null, url: defaultURL };
  });
  const filename = result.url === defaultURL ? defaultFilename : h.convertURLToCJSFilename(result.url);
  return { url: result.url, format: result.format, filename, parentURL };
}

// The source the hooks' last nextLoad() reads for require().
function defaultLoadImpl(filename, format) {
  switch (format) {
    case undefined:
    case null:
    case 'module':
    case 'commonjs':
    case 'json':
    case 'module-typescript':
    case 'commonjs-typescript':
    case 'typescript':
      return loadBuiltin('fs').readFileSync(filename, 'utf8');
    case 'builtin':
      return null;
    default:
      throw new (errorCodes().ERR_UNKNOWN_MODULE_FORMAT)(format, hooksModule().convertCJSFilenameToURL(filename));
  }
}
function cjsDefaultLoad(url, filename) {
  return function defaultLoad(urlFromHook, context) {
    const file = urlFromHook === url ? filename : hooksModule().convertURLToCJSFilename(urlFromHook);
    return { source: defaultLoadImpl(file, context.format), format: context.format };
  };
}

// A built-in through the load hooks: their result when they made it
// something else, else null.
function loadBuiltinWithHooks(id, url, format) {
  url ??= `node:${id}`;
  const h = hooksModule();
  const result = h.loadWithHooks(url, format || 'builtin', undefined, cjsConditions, cjsDefaultLoad(url, id), h.validateLoadStrict);
  return result.format && result.format !== 'builtin' ? result : null;
}

function loadSource(mod, filename, formatFromNode) {
  if (mod[kFormat] === undefined) mod[kFormat] = formatFromNode;
  if (mod[kModuleSource] !== undefined) return { source: mod[kModuleSource], format: mod[kFormat] };
  if (!loadHooked()) return { source: defaultLoadImpl(filename, formatFromNode), format: formatFromNode };
  const h = hooksModule();
  if (mod[kURL] === undefined) mod[kURL] = h.convertCJSFilenameToURL(filename);
  const result = h.loadWithHooks(mod[kURL], mod[kFormat], undefined, cjsConditions, cjsDefaultLoad(mod[kURL], filename), h.validateLoadStrict);
  if (result.format !== undefined) mod[kFormat] = result.format;
  mod[kModuleSource] = result.source;
  return { source: mod[kModuleSource], format: mod[kFormat] };
}

// Node's format for a file required by its name and package type.
function formatFromName(filename) {
  if (filename.endsWith('.cjs')) return 'commonjs';
  if (filename.endsWith('.mjs')) return 'module';
  if (filename.endsWith('.mts')) return 'module-typescript';
  if (filename.endsWith('.cts')) return 'commonjs-typescript';
  if (!filename.endsWith('.js') && !filename.endsWith('.ts')) return undefined;
  const scope = packageScope(filename);
  const type = scope ? scope.pkg.type : undefined;
  if (filename.endsWith('.js')) return type === 'module' || type === 'commonjs' ? type : undefined;
  return type === 'module' ? 'module-typescript' : type === 'commonjs' ? 'commonjs-typescript' : 'typescript';
}

// require() of a module the hooks had a say in: its source and format
// from loadSource(), compiled as that format says.
const esmSourceOverride = new Map();   // file → source for require(esm)
function loadWithFormat(mod, filename) {
  let { source, format } = loadSource(mod, filename, formatFromName(filename));
  const strip = () => {
    try {
      return stripTs(filename, source);
    } catch (e) {
      throw addTsLoaderFrames(e, [...tsCjsFrames, ...(mod.id === '.' ? cjsMainTail : cjsRequireTail)]);
    }
  };
  if (format === 'typescript') {
    source = strip();
    format = looksLikeEsm(source) ? 'module' : 'commonjs';
  } else if (format === 'module-typescript' || format === 'commonjs-typescript') {
    source = strip();
    format = format === 'module-typescript' ? 'module' : 'commonjs';
  } else if (format === undefined || format === null) {
    format = looksLikeEsm(source) ? 'module' : 'commonjs';
  }
  if (format === 'module') {
    const parent = mod[kModuleParent];
    esmSourceOverride.set(filename, source);
    try {
      mod.exports = requireEsm(filename, parent ? parent.filename : undefined);
    } finally {
      esmSourceOverride.delete(filename);
    }
  } else if (format === 'commonjs') {
    mod._compile(source, filename);
  } else if (format === 'json') {
    mod.exports = JSON.parse(source.charCodeAt(0) === 0xFEFF ? source.slice(1) : source);
  } else {
    throw new (errorCodes().ERR_UNKNOWN_MODULE_FORMAT)(format, mod[kURL] || hooksModule().convertCJSFilenameToURL(filename));
  }
}

Module._extensions['.js'] = (mod, filename) => {
  if (loadHooked() || mod[kModuleSource] !== undefined) {
    loadWithFormat(mod, filename);
    return;
  }
  let src = readText(filename);
  let esm = false;
  const strip = () => {
    try {
      return stripTs(filename, src);
    } catch (e) {
      throw addTsLoaderFrames(e, [...tsCjsFrames, ...(mod.id === '.' ? cjsMainTail : cjsRequireTail)]);
    }
  };
  if (filename.endsWith('.mjs') || filename.endsWith('.mts')) {
    esm = true;
  } else if (filename.endsWith('.js')) {
    const scope = packageScope(filename);
    esm = (scope && scope.pkg.type === 'module') || (!(scope && scope.pkg.type === 'commonjs') && looksLikeEsm(src));
  } else if (filename.endsWith('.cts')) {
    src = strip();
  } else if (filename.endsWith('.ts')) {
    const scope = packageScope(filename);
    if (scope && scope.pkg.type === 'module') esm = true;
    else {
      src = strip();
      esm = !(scope && scope.pkg.type === 'commonjs') && looksLikeEsm(src);
    }
  }
  if (esm) {
    const parent = mod[kModuleParent];
    mod.exports = requireEsm(filename, parent ? parent.filename : undefined);
    return;
  }
  mod._compile(src, filename);
};
Module._extensions['.json'] = (mod, filename) => {
  const src = loadHooked() || mod[kModuleSource] !== undefined ? loadSource(mod, filename, 'json').source : readText(filename);
  try {
    mod.exports = JSON.parse(src.charCodeAt(0) === 0xFEFF ? src.slice(1) : src);
  } catch (e) {
    e.message = `${filename}: ${e.message}`;
    throw e;
  }
};
Module._extensions['.node'] = (mod, filename) => {
  const err = new Error(`${filename}: native addons (.node) cannot run on this console`);
  err.code = 'ERR_DLOPEN_FAILED';
  throw err;
};
internal.Module = Module;

// The rest of Node's Module statics, and all of them made enumerable and put
// in its order (class statics are not enumerable).
{
  const compileCacheStatus = { __proto__: null, FAILED: 0, ENABLED: 1, ALREADY_ENABLED: 2, DISABLED: 3 };
  let sourceMapsSupport = { enabled: false, nodeModules: false, generatedCode: false };
  let SourceMapClass;
  const url = () => loadBuiltin('url');
  const statics = {
    _cache: Module._cache,
    _pathCache: Module._pathCache,
    _extensions: Module._extensions,
    globalPaths: Module.globalPaths,
    _debug: function _debug() {},
    isBuiltin: Module.isBuiltin,
    _findPath(request, paths, isMain) {
      const exts = Object.keys(Module._extensions);
      if (path.isAbsolute(request)) paths = [''];
      else if (!paths || paths.length === 0) return false;
      for (const p of paths) {
        const found = loadAsFileOrDir(path.resolve(p, request), exts);
        if (found) return found;
      }
      return false;
    },
    _nodeModulePaths: Module._nodeModulePaths,
    _resolveLookupPaths(request, parent) {
      if (isBuiltin(request) && (request.startsWith('node:') || builtinSet.has(request))) return null;
      if (request[0] !== '.' || (request.length > 1 && request[1] !== '.' && request[1] !== '/')) {
        const paths = parent && parent.paths && parent.paths.length ? [...parent.paths, ...globalPaths] : globalPaths;
        return paths.length > 0 ? paths : null;
      }
      if (!parent || !parent.id || !parent.filename) return ['.'];
      return [path.dirname(parent.filename)];
    },
    _load: Module._load,
    _resolveFilename: Module._resolveFilename,
    createRequire: Module.createRequire,
    _initPaths() {
      const homeDir = process.env.HOME;
      const nodePath = process.env.NODE_PATH;
      const paths = [path.resolve(process.execPath, '..', '..', 'lib', 'node')];
      if (homeDir) paths.unshift(path.resolve(homeDir, '.node_modules'), path.resolve(homeDir, '.node_libraries'));
      if (nodePath) paths.unshift(...nodePath.split(path.delimiter).filter(Boolean));
      globalPaths.splice(0, globalPaths.length, ...paths);
      Module.globalPaths = globalPaths.slice();
    },
    _preloadModules(requests) {
      if (!Array.isArray(requests)) return;
      const parent = new Module('internal/preload', null);
      parent.paths = nodeModulePaths(nx.cwd());
      for (const r of requests) parent.require(r);
    },
    syncBuiltinESMExports: Module.syncBuiltinESMExports,
    Module,
    registerHooks(hooks) { return hooksModule().registerHooks(hooks); },
    builtinModules: Module.builtinModules,
    runMain: Module.runMain,
    register: Module.register,
    constants: { __proto__: null, compileCacheStatus },
    enableCompileCache() {
      return { status: compileCacheStatus.DISABLED, message: "OpenCodeNX's node has no compile cache" };
    },
    findPackageJSON(specifier, base = 'data:') {
      if (arguments.length === 0) throw codeError(TypeError, 'ERR_MISSING_ARGS', 'The "specifier" argument must be specified');
      specifier = `${specifier}`;
      let parent = base;
      if (!(base instanceof URL)) {
        internal.validateString(base, 'base');
        parent = path.isAbsolute(base) ? url().pathToFileURL(base) : new URL(base);
      }
      if (specifier && specifier[0] !== '.' && specifier[0] !== '/' && !URL.canParse(specifier)) {
        const from = parent.protocol === 'file:' ? path.dirname(url().fileURLToPath(parent)) : nx.cwd();
        const { name } = splitPackage(specifier);
        for (const nm of nodeModulePaths(from)) {
          const pj = path.join(nm, name, 'package.json');
          if (statKind(pj) === 1) return pj;
        }
        throw codeError(Error, 'ERR_MODULE_NOT_FOUND', `Cannot find package '${name}' imported from ${from}/`);
      }
      const target = new URL(specifier, parent);
      if (target.protocol !== 'file:') return undefined;
      for (let dir = path.dirname(url().fileURLToPath(target)); ; dir = path.dirname(dir)) {
        const pj = path.join(dir, 'package.json');
        if (statKind(pj) === 1) return pj;
        if (dir === '/') return undefined;
      }
    },
    flushCompileCache() {},
    stripTypeScriptTypes(code, options) {
      return loadBuiltin('internal_modules_typescript').stripTypeScriptTypes(code, options);
    },
    getCompileCacheDir() { return undefined; },
    findSourceMap: Module.findSourceMap,
    SourceMap: undefined,
    getSourceMapsSupport() {
      return { __proto__: null, ...sourceMapsSupport };
    },
    setSourceMapsSupport(enabled, options = {}) {
      if (typeof enabled !== 'boolean') throw internal.argTypeError('enabled', 'boolean', enabled);
      internal.validateObject(options, 'options');
      const { nodeModules = false, generatedCode = false } = options;
      sourceMapsSupport = { enabled, nodeModules: Boolean(nodeModules), generatedCode: Boolean(generatedCode) };
    },
  };
  for (const k of Object.keys(statics)) delete Module[k];
  for (const [k, v] of Object.entries(statics)) {
    if (k === 'SourceMap') {
      Object.defineProperty(Module, k, {
        configurable: true, enumerable: true,
        get() { return SourceMapClass ||= loadBuiltin('internal_source_map_source_map').SourceMap; },
        set(value) { SourceMapClass = value; },
      });
    } else {
      Module[k] = v;
    }
  }
  Object.defineProperty(Module, '_stat', {
    configurable: true, writable: true, enumerable: false,
    value: function _stat(filename) {
      const k = statKind(path.resolve(`${filename}`));
      return k === 1 ? 0 : k === 2 ? 1 : -2;
    },
  });
  Object.defineProperty(Module, '_readPackage', {
    configurable: true, writable: true, enumerable: false,
    value: function _readPackage(requestPath) { return readPackage(requestPath); },
  });
  Module._initPaths();
  // Node's own non-enumerable statics come in this order.
  for (const k of ['wrap', 'wrapper']) {
    const d = Object.getOwnPropertyDescriptor(Module, k);
    delete Module[k];
    Object.defineProperty(Module, k, d);
  }
  const d = Object.getOwnPropertyDescriptor(Module, '_readPackage');
  delete Module._readPackage;
  Object.defineProperty(Module, '_readPackage', d);
  // The prototype: isPreloading and parent as accessors, Node's order.
  const proto = Module.prototype;
  const methods = { load: proto.load, require: proto.require, _compile: proto._compile };
  for (const k of Object.keys(methods)) delete proto[k];
  Object.defineProperty(proto, 'isPreloading', { configurable: true, enumerable: false, get() { return preloading; } });
  Object.defineProperty(proto, 'parent', {
    configurable: true, enumerable: false,
    get() { return this[kModuleParent]; },
    set(value) { this[kModuleParent] = value; },
  });
  for (const [k, fn] of Object.entries(methods)) Object.defineProperty(proto, k, { value: fn, writable: true, configurable: true, enumerable: false });
}

let mainModule;
function makeRequire(mod) {
  const require = function require(id) { return mod.require(id); };
  require.resolve = function resolve(request, options) {
    internal.validateString(request, 'request');
    return Module._resolveFilename(request, mod, false, options);
  };
  require.resolve.paths = (request) => isBuiltin(request) ? null : (request.startsWith('.') ? [mod.path] : nodeModulePaths(mod.path));
  Object.defineProperty(require, 'main', { get: () => mainModule, configurable: true, enumerable: true });
  require.extensions = Module._extensions;
  require.cache = Module._cache;
  return require;
}

// require() of an ES module (Node 22.12): it runs at once when it has no
// top-level await. import() would run it in a job; a module that imports it
// runs it now, and hands over its namespace.
let requireEsmCount = 0;
function requireEsm(filename, parentFilename) {
  const slot = Symbol.for('nx.requiredEsm');
  const stub = `import * as ns from ${JSON.stringify(filename)};\nglobalThis[Symbol.for('nx.requiredEsm')] = ns;\n`;
  directImports.add(filename);   // resolved already: no hooks again
  let p;
  try {
    p = nx.evalScript(stub, `${filename}#require${++requireEsmCount}`, 3);
  } finally {
    directImports.delete(filename);
  }
  const st = nx.promiseState(p);
  if (st && st[0] === 1) {
    const ns = globalThis[slot];
    delete globalThis[slot];
    return ns;
  }
  if (st && st[0] === 1) return st[1];
  if (st && st[0] === 2) {
    p.catch(() => {});
    throw st[1];
  }
  p.catch(() => {});
  const err = new (loadBuiltin('internal_errors').codes.ERR_REQUIRE_ASYNC_MODULE)(filename, parentFilename);
  // Node's arrow is at its own throw, in its loader
  Object.defineProperty(err, Symbol.for('nx.noArrow'), { value: true, configurable: true });
  throw err;
}

// Whether a CommonJS file that fails to compile could be retried as an ES
// module (Node's wrapSafe): not when it has to be CommonJS (.cjs, .cts, a
// "type": "commonjs" package, the hooks' format) or detection is off.
function detectsModule(mod, filename) {
  if (filename.endsWith('.cjs') || filename.endsWith('.cts') || mod[kFormat] === 'commonjs' ||
      mod[kFormat] === 'commonjs-typescript') return false;
  const scope = packageScope(filename);
  if (scope && scope.pkg.type === 'commonjs') return false;
  const { getOptionValue } = loadBuiltin('internal/options');
  return getOptionValue(mod.id === '.' ? '--experimental-detect-module' : '--experimental-require-module');
}

// Node's ShouldRetryAsESM: a syntax error only ES modules' syntax gives, or
// one CommonJS alone throws (its variables declared again, top-level await)
// in a file that compiles as a module.
const esmSyntaxErrors = ['Cannot use import statement outside a module', "Unexpected token 'export'",
  "Cannot use 'import.meta' outside a module"];
const cjsOnlyErrors = ["Identifier 'module' has already been declared", "Identifier 'exports' has already been declared",
  "Identifier 'require' has already been declared", "Identifier '__filename' has already been declared",
  "Identifier '__dirname' has already been declared", 'await is only valid in async functions and the top level bodies of modules',
  'missing ) after argument list', 'SyntaxError: Unexpected'];
function shouldRetryAsESM(err, code, filename) {
  const message = `${err.name}: ${err.message}`;
  if (esmSyntaxErrors.some((m) => message.includes(m))) return true;
  if (!cjsOnlyErrors.some((m) => message.includes(m))) return false;
  try {
    nx.evalScript(code, loadBuiltin('url').pathToFileURL(filename).href, 2);
    return true;
  } catch {
    return false;
  }
}

// ES module syntax in a file that could be either (Node's detection).
// Node's detection (--experimental-detect-module, on in Node 22): code with
// import, export, import.meta or a top-level await that does not compile as
// CommonJS for that reason is a module. The patterns only say when to try:
// such a word in a string or a comment leaves the code CommonJS.
const esmOnlyErrors = /^(?:Cannot use import statement outside a module|Unexpected token 'export'|Cannot use 'import\.meta' outside a module|await is only valid in async functions and the top level bodies of modules)$/;
function looksLikeEsm(src) {
  const s = src.replace(/\/\*[\s\S]*?\*\//g, '').replace(/^\s*\/\/.*$/gm, '');
  if (!/^\s*(import\s*[\w{*'"]|import\s*\.\s*meta|export\s+(default|const|let|var|function|class|async|\{|\*))/m.test(s)
    && !/\bimport\.meta\b/.test(s) && !/^(?:(?:const|let|var)\s+[^=\n]+=\s*)?await\s/m.test(s)) return false;
  try {
    new Function(src.startsWith('#!') ? src.slice(src.indexOf('\n') + 1) : src);
    return false;
  } catch (e) {
    return e instanceof SyntaxError && esmOnlyErrors.test(e.message);
  }
}
internal.looksLikeEsm = looksLikeEsm;

// ── ES modules (the C++ side compiles them; this side finds them) ───────────

const virtualModules = new Map();   // '[eval1]' and the like → source
const esmRegistry = new Map();      // id → exports object, for the synthetic modules
const ESM_KEY = Symbol.for('nx.esm');
Object.defineProperty(globalThis, ESM_KEY, { value: esmRegistry, enumerable: false, configurable: false, writable: false });

const reserved = new Set(('break case catch class const continue debugger default delete do else enum export extends false finally for function if ' +
  'import in instanceof new null return super switch this throw true try typeof var void while with yield let static implements interface ' +
  'package private protected public await arguments eval').split(' '));

function syntheticSource(id, exportsObj) {
  esmRegistry.set(id, exportsObj);
  let names = [];
  if (exportsObj !== null && (typeof exportsObj === 'object' || typeof exportsObj === 'function')) {
    names = Object.keys(exportsObj).filter((k) => /^[A-Za-z_$][\w$]*$/.test(k) && !reserved.has(k));
  }
  const key = JSON.stringify(id);
  let src = `const m = globalThis[Symbol.for('nx.esm')].get(${key});\nexport default m;\n`;
  if (names.length) src += `export const { ${names.join(', ')} } = m;\n`;
  return src;
}

function esmNotFound(spec, base, isPackage) {
  const err = new Error(isPackage
    ? `Cannot find package '${spec}' imported from ${base}`
    : `Cannot find module '${spec}' imported from ${base}`);
  Object.defineProperty(err, 'name', { value: 'Error [ERR_MODULE_NOT_FOUND]', configurable: true, writable: true });
  void err.stack;
  delete err.name;
  err.code = 'ERR_MODULE_NOT_FOUND';
  if (!isPackage) err.url = 'file://' + spec;
  return err;
}

function resolveModule(base, spec) {
  if (virtualModules.has(spec)) return spec;
  if (spec.startsWith('node:')) {
    if (!isBuiltin(spec)) {
      const err = new Error(`No such built-in module: ${spec}`);
      err.code = 'ERR_UNKNOWN_BUILTIN_MODULE';
      throw err;
    }
    return spec;
  }
  if (builtinSet.has(spec)) return 'node:' + spec;
  const baseFile = base && base.startsWith('/') ? fileOfId(base) : path.join(nx.cwd(), '[eval]');
  const dir = path.dirname(baseFile);
  if (spec.startsWith('file:') || spec.startsWith('/') || spec.startsWith('./') || spec.startsWith('../') || spec === '.' || spec === '..') {
    // a URL relative to the importer's: its query and fragment name a module
    // of their own, on the same file
    const u = new URL(spec, fileURLOf(baseFile));
    const suffix = u.search + u.hash;
    u.search = '';
    u.hash = '';
    const p = loadBuiltin('url').fileURLToPath(u);
    const k = statKind(p);
    if (k === 1) {
      if (!suffix) return p;
      const id = p + suffix;
      idSuffixes.set(id, [p, suffix]);
      return id;
    }
    if (k === 2) {
      const err = new Error(`Directory import '${p}' is not supported resolving ES modules imported from ${baseFile}`);
      err.code = 'ERR_UNSUPPORTED_DIR_IMPORT';
      throw err;
    }
    throw esmNotFound(p, baseFile, false);
  }
  if (spec.startsWith('#')) {
    const r = resolvePackageImports(spec, baseFile, ['import', 'node', 'default']);
    if (statKind(r) === 1) return r;
    throw esmNotFound(r, baseFile, false);
  }
  if (/^data:/.test(spec)) {
    const m = /^data:(text\/javascript|application\/json)(;base64)?,([\s\S]*)$/.exec(spec);
    if (!m) throw new Error(`Unsupported data: URL ${spec.slice(0, 40)}`);
    const body = m[2] ? loadBuiltin('buffer').Buffer.from(m[3], 'base64').toString() : decodeURIComponent(m[3]);
    virtualModules.set(spec, m[1] === 'application/json' ? syntheticSource(spec, JSON.parse(body)) : body);
    return spec;
  }
  // a URL of another scheme is what it says (loading it is what fails, or
  // a load hook's to do)
  if (/^[a-zA-Z][a-zA-Z0-9+.-]*:/.test(spec) && URL.canParse(spec)) return spec;
  const { name, sub } = splitPackage(spec);
  for (const nm of nodeModulePaths(dir)) {
    const pkgDir = path.join(nm, name);
    if (statKind(pkgDir) !== 2) continue;
    const pkg = readPackage(pkgDir);
    if (pkg && pkg.exports !== undefined && pkg.exports !== null) {
      const r = resolveExports(pkgDir, pkg.exports, sub, ['import', 'node', 'module-sync', 'default']);
      if (statKind(r) === 1) return r;
      throw esmNotFound(r, baseFile, false);
    }
    if (sub === '.') {
      const f = tryPackage(pkgDir, ['.js', '.json', '.mjs', '.cjs']);
      if (f) return f;
    } else {
      const f = loadAsFileOrDir(path.join(pkgDir, sub), ['.js', '.json', '.mjs', '.cjs']);
      if (f) return f;
    }
  }
  throw esmNotFound(name, baseFile, true);
}

function moduleFormat(file, src) {
  if (file.endsWith('.mjs') || file.endsWith('.mts')) return 'module';
  if (file.endsWith('.cjs') || file.endsWith('.cts')) return 'commonjs';
  if (file.endsWith('.json')) return 'json';
  const scope = packageScope(file);
  if (scope && scope.pkg.type === 'module') return 'module';
  if (scope && scope.pkg.type === 'commonjs') return 'commonjs';
  // a .ts file of no package type: what it is once its types are gone
  return looksLikeEsm(file.endsWith('.ts') ? stripTs(file, src) : src) ? 'module' : 'commonjs';
}

// TypeScript's types blanked out of a .ts, .mts or .cts file (Node's
// stripTypeScriptModuleTypes), kept while the file is the same so that
// telling its format and running it strip it once.
const tsStripped = new Map();
function isTsFile(file) {
  return file.endsWith('.ts') || file.endsWith('.mts') || file.endsWith('.cts');
}
function stripTs(file, src, name = file) {
  const hit = tsStripped.get(file);
  if (hit && hit.src === src) return hit.out;
  // an ES module's errors name it by its URL, as Node's
  const out = loadBuiltin('internal_modules_typescript').stripTypeScriptModuleTypes(src, name);
  tsStripped.set(file, { src, out });
  return out;
}

// ── import through the module hooks ──

const esmFormats = new Map();      // id → the format the resolve hooks gave
const directImports = new Set();   // require(esm)'s own import, resolved already
const isEvalModule = (id) => virtualModules.has(id) && !id.startsWith('data:');

function idToURL(id) { return id.startsWith('/') ? fileURLOf(id) : id; }
function urlToId(url) {
  if (url.startsWith('file:')) {
    const u = new URL(url);
    const suffix = u.search + u.hash;
    u.search = '';
    u.hash = '';
    const file = loadBuiltin('url').fileURLToPath(u);
    if (!suffix) return file;
    idSuffixes.set(file + suffix, [file, suffix]);
    return file + suffix;
  }
  if (builtinSet.has(url)) return `node:${url}`;
  return url;
}
const sourceText = (source) => (typeof source === 'string' ? source : nx.utf8Decode(source));

// Node's extname() of a module's URL path.
function urlExtname(file) {
  for (let i = file.length - 1; i > 0; i--) {
    if (file[i] === '/') return '';
    if (file[i] === '.') return file[i - 1] === '/' ? '' : file.slice(i);
  }
  return '';
}

// Node's format of a file: from its extension and package type, and, when
// those leave it open, from its source (null while there is none yet).
function fileFormat(file, source) {
  const ext = urlExtname(file);
  const type = () => {
    const scope = packageScope(file);
    const t = scope ? scope.pkg.type : undefined;
    return t === 'module' || t === 'commonjs' ? t : 'none';
  };
  if (ext === '.js' || ext === '') {
    const t = type();
    if (t !== 'none') return t;
    if (source == null) return null;
    return looksLikeEsm(sourceText(source)) ? 'module' : 'commonjs';
  }
  if (ext === '.ts') {
    const t = type();
    if (t !== 'none') return `${t}-typescript`;
    if (source == null) return null;
    return looksLikeEsm(stripTs(file, sourceText(source))) ? 'module-typescript' : 'commonjs-typescript';
  }
  return { '.cjs': 'commonjs', '.json': 'json', '.mjs': 'module', '.wasm': 'wasm', '.mts': 'module-typescript', '.cts': 'commonjs-typescript' }[ext];
}

function dataURLFormat(url) {
  const m = /^data:([^/]+\/[^;,]+)(?:[^,]*?)(;base64)?,/.exec(url);
  const mime = m ? m[1] : null;
  if (mime && /^\s*(text|application)\/javascript\s*(;\s*charset=utf-?8\s*)?$/i.test(mime)) return 'module';
  if (mime === 'application/json') return 'json';
  if (mime === 'application/wasm') return 'wasm';
  return null;
}

// import's resolution: the hooks' when there are any (their last nextResolve
// is the loader's own, answering as Node's defaultResolve does).
function resolveImport(base, spec) {
  if (!resolveHooked() || directImports.has(spec) || isEvalModule(spec)) return resolveModule(base, spec);
  const h = hooksModule();
  const parentURL = base ? idToURL(base) : undefined;
  const result = h.resolveWithHooks(spec, parentURL, { __proto__: null }, esmConditions, (specifier, context) => {
    const from = context.parentURL === undefined ? base : urlToId(`${context.parentURL}`);
    const id = resolveModule(from, `${specifier}`);
    const out = { __proto__: null, url: idToURL(id) };
    if (id.startsWith('/')) out.format = fileFormat(fileOfId(id));
    return out;
  });
  const id = urlToId(result.url);
  if (result.format != null) esmFormats.set(id, result.format);
  else esmFormats.delete(id);
  return id;
}

// The hooks' last nextLoad() for import: Node's defaultLoadSync.
function esmDefaultLoad(url, context) {
  url = `${url}`;
  let { format, source } = context;
  const scheme = /^([a-zA-Z][a-zA-Z0-9+.-]*):/.exec(url);
  const protocol = scheme ? `${scheme[1].toLowerCase()}:` : '';
  if (protocol !== 'file:' && protocol !== 'data:' && protocol !== 'node:') {
    throw new (errorCodes().ERR_UNSUPPORTED_ESM_URL_SCHEME)(new URL(url), ['file', 'data', 'node']);
  }
  let shouldBeReloadedByCJSLoader = false;
  if (protocol === 'node:') {
    source = null;
    format ??= 'builtin';
  } else {
    const B = loadBuiltin('buffer').Buffer;
    if (source == null) {
      if (protocol === 'file:') {
        source = loadBuiltin('fs').readFileSync(fileOfId(urlToId(url)));
      } else {
        const m = /^data:[^,]*?(;base64)?,([\s\S]*)$/.exec(url);
        if (!m) throw new (errorCodes().ERR_INVALID_URL)(url);
        source = m[1] ? B.from(m[2], 'base64') : B.from(decodeURIComponent(m[2]));
      }
    }
    if (format == null) {
      if (protocol === 'data:') {
        format = dataURLFormat(url);
      } else {
        const file = fileOfId(urlToId(url));
        format = fileFormat(file, source);
        if (format === undefined) throw new (errorCodes().ERR_UNKNOWN_FILE_EXTENSION)(urlExtname(file), file);
      }
    }
    shouldBeReloadedByCJSLoader = format === 'commonjs';
  }
  return { __proto__: null, format, responseURL: url, source, shouldBeReloadedByCJSLoader };
}

// A module's source through the load hooks, made into what QuickJS compiles.
function moduleSourceWithHooks(id) {
  const h = hooksModule();
  const url = idToURL(id);
  const result = h.loadWithHooks(url, esmFormats.get(id), { __proto__: null }, esmConditions, esmDefaultLoad, h.validateLoadSloppy);
  let { format, source } = result;
  if (format == null) {
    const m = /^data:([^/]+\/[^;,]+)(?:[^,]*?)(;base64)?,/.exec(url);
    throw new (errorCodes().ERR_UNKNOWN_MODULE_FORMAT)(m ? m[1] : format, url);
  }
  switch (format) {
    case 'builtin':
      return syntheticSource(id, loadBuiltin(id.startsWith('node:') ? id : urlToId(url)));
    case 'json':
      return syntheticSource(id, JSON.parse(sourceText(source)));
    case 'module-typescript':
    case 'module': {
      let src = sourceText(source);
      if (format === 'module-typescript') {
        try {
          src = stripTs(id, src, url);
        } catch (e) {
          throw addTsLoaderFrames(e, tsEsmFrames);
        }
      }
      sources.set(id, src);
      if (id.startsWith('/')) esmFiles.add(id);
      return src.startsWith('#!') ? '//' + src.slice(2) : src;
    }
    case 'commonjs-typescript':
    case 'commonjs': {
      const file = fileOfId(id);
      const cached = Module._cache[file];
      if (cached) return syntheticSource(id, cached.exports);
      if (format === 'commonjs' && (result.shouldBeReloadedByCJSLoader || source == null)) {
        return syntheticSource(id, Module._load(file, null, false));
      }
      let src = sourceText(source);
      if (format === 'commonjs-typescript') src = stripTs(id, src, url);
      // the hooks' source, run as CommonJS
      const mod = new Module(file, null);
      mod[kModuleSource] = src;
      mod[kFormat] = 'commonjs';
      mod[kURL] = url;
      Module._cache[file] = mod;
      try {
        mod.load(file);
      } catch (e) {
        delete Module._cache[file];
        throw e;
      }
      return syntheticSource(id, mod.exports);
    }
    default:
      throw new (errorCodes().ERR_UNKNOWN_MODULE_FORMAT)(format, url);
  }
}

function moduleSource(id) {
  if (esmSourceOverride.has(id)) {
    // require(esm) of a module whose source the hooks gave
    const src = esmSourceOverride.get(id);
    sources.set(id, src);
    if (id.startsWith('/')) esmFiles.add(id);
    return src.startsWith('#!') ? '//' + src.slice(2) : src;
  }
  if (loadHooked() && !isEvalModule(id)) return moduleSourceWithHooks(id);
  if (virtualModules.has(id)) {
    const code = virtualModules.get(id);
    return tsRetryModules.has(id) ? evalModuleSource(id, code) : code;
  }
  if (id.startsWith('node:')) return syntheticSource(id, loadBuiltin(id));
  if (!id.startsWith('/')) throw new (errorCodes().ERR_UNSUPPORTED_ESM_URL_SCHEME)(new URL(id), ['file', 'data', 'node']);
  const file = fileOfId(id);
  let src = readText(file);
  let fmt;
  try {
    fmt = moduleFormat(file, src);
    if (fmt === 'module' && isTsFile(file)) src = stripTs(id, src, fileURLOf(id));
  } catch (e) {
    throw addTsLoaderFrames(e, tsEsmFrames);
  }
  if (fmt === 'json') return syntheticSource(id, JSON.parse(src));
  if (fmt === 'commonjs') {
    const exp = Module._cache[file] ? Module._cache[file].exports : Module._load(file, null, false);
    return syntheticSource(id, exp);
  }
  sources.set(id, src);
  if (id.startsWith('/')) esmFiles.add(id);
  return src.startsWith('#!') ? '//' + src.slice(2) : src;
}

// import.meta as Node's: dirname and filename for a file, main, resolve, url.
let mainEsmId;
function moduleMeta(id, meta) {
  if (id.startsWith('/')) {
    const file = fileOfId(id);
    meta.dirname = path.dirname(file);
    meta.filename = file;
  }
  meta.main = id === mainEsmId;
  meta.resolve = metaResolve(id);
  meta.url = idToURL(id);
}

function metaResolve(id) {
  return function resolve(spec) {
    const r = resolveImport(id, String(spec));
    return r.startsWith('/') ? 'file://' + r : r;
  };
}

// ── Reporting errors that nobody caught ─────────────────────────────────────

function isErrorLike(e) {
  return e instanceof Error || internal.classOf(e) === 'Error';
}

// Where an uncaught error was thrown: "file:line", the line and an arrow
// under the place, as Node prints them before the error; or ''.
function fatalArrow(err) {
  const loc = err[Symbol.for('nx.noArrow')] ? null : errorLocation(err);
  if (!loc) return '';
  const src = sourceLine(loc.file, loc.line);
  if (src === undefined) return '';
  let col = Math.max(0, loc.col - 1);
  // a script's arrow is at the throw; a module's where the error was made
  const m = loc.parse || loc.file.startsWith('file://') ? null : /\bthrow\b[^;]*$/.exec(src.slice(0, col));
  if (m) col = m.index;
  // a syntax error underlines its token
  const width = loc.parse ? loc.span : 1;
  const hint = err[Symbol.for('nx.tsHint')];   // -e's: swc's message under the arrow
  return `${loc.file}:${loc.line}\n${src}\n${' '.repeat(col)}${'^'.repeat(width)}\n${hint ? hint + '\n' : ''}\n`;
}

// A Worker's uncaught error goes to its parent, as its 'error' event, with
// the arrow on top of its stack (an uncaught exception's, as Node's).
function postWorkerError(err, origin) {
  const { encode } = loadBuiltin('internal_worker_messaging');
  let payload;
  if (isErrorLike(err)) {
    const props = {};
    for (const k of Object.keys(err)) props[k] = err[k];
    let stack = err.stack;
    if (origin === 'uncaughtException') stack = fatalArrow(err) + stack;
    payload = { error: true, name: err.name, message: err.message, stack, props };
  } else {
    payload = { error: false, value: err };
  }
  let w;
  try {
    w = encode(payload);
  } catch {
    w = encode({ error: false, value: isErrorLike(err) ? String(err.stack) : internal.inspect(err) });
  }
  nx.portPost(internal.worker.ctrl, 3, w.bytes, w.sabs, w.ports);
}

function printFatal(err) {
  let out = '';
  if (isErrorLike(err)) {
    out += fatalArrow(err);
    let shown;
    try { shown = internal.inspect(err); } catch { shown = String(err); }
    out += shown + '\n';
  } else {
    let shown;
    try { shown = typeof err === 'string' ? err : internal.inspect(err); } catch { shown = String(err); }
    out += `Uncaught ${shown}\n(Use \`node --trace-uncaught ...\` to show where the exception was thrown)\n`;
  }
  out += `\nNode.js ${VERSION}\n`;
  try { process.stdout._flush && process.stdout._flush(); } catch {}
  nx.write(2, out);
}

let fatalShown = false;
function fatal(err, origin) {
  try {
    if (internal.domainFatal && internal.domainFatal(err)) return true;
    if (process._captureFn) {
      process._captureFn(err);
      return true;
    }
    if (process.listenerCount('uncaughtException') > 0) {
      process.emit('uncaughtException', err, origin);
      return true;
    }
  } finally {
    setFrame(undefined);   // the loop's own frame and resource again
    asyncNow.id = 0;
    asyncNow.trigger = 0;
    asyncNow.resource = topResource;
  }
  // One error ends the process once (an ES module's failure comes both as
  // the import's rejection and as its evaluation's).
  if (fatalShown) nx.exit(exitCodeValue ?? 1);
  fatalShown = true;
  if (process.listenerCount('uncaughtExceptionMonitor') > 0) process.emit('uncaughtExceptionMonitor', err, origin);
  if (internal.worker) postWorkerError(err, origin);
  else printFatal(err);
  process.exitCode = err && err.code === 'ERR_UNHANDLED_REJECTION' ? 1 : 1;
  emitExit();
  nx.exit(exitCodeValue ?? 1);
  return false;
}
internal.fatal = fatal;

function onRejection(reason, promise) {
  if (process.listenerCount('unhandledRejection') > 0) {
    process.emit('unhandledRejection', reason, promise);
    return true;
  }
  let err = reason;
  if (!isErrorLike(reason)) {
    let shown;
    if (reason === null || (typeof reason !== 'object' && typeof reason !== 'function')) shown = String(typeof reason === 'symbol' ? reason.toString() : reason);
    else shown = `#<${(reason.constructor && reason.constructor.name) || 'Object'}>`;
    err = new Error('This error originated either by throwing inside of an async function without a catch block, ' +
      `or by rejecting a promise which was not handled with .catch(). The promise rejected with the reason "${shown}".`);
    Object.defineProperty(err, 'name', { value: 'UnhandledPromiseRejection', configurable: true, writable: true });
    err.code = 'ERR_UNHANDLED_REJECTION';
    setOwnStack(err, `UnhandledPromiseRejection: ${err.message}`);
  }
  return fatal(err, 'unhandledRejection');
}

// ── The command line ────────────────────────────────────────────────────────

const USAGE = `Usage: node [options] [ script.js ] [arguments]
       node -e "script" [arguments]
       node -p "expression" [arguments]

Options:
  -                         script read from stdin (default if no file name is provided)
  --                        indicate the end of node options
  -c, --check               syntax check script without executing
  -e, --eval=...            evaluate script
  --env-file=...            set environment variables from supplied file
  -h, --help                print node command line options (currently set)
  --import=...              ES module to preload
  --input-type=...          set module type for string input (commonjs or module)
  -p, --print [...]         evaluate script and print result
  -r, --require=...         CommonJS module to preload (option can be repeated)
  --no-warnings             silence all process warnings
  --no-deprecation          silence deprecation warnings
  -v, --version             print Node.js version

This node is QuickJS ${nx.sysinfo().quickjs} with Node's built-in modules, written for OpenCodeNX.
`;

const valueOpts = new Set(['-e', '--eval', '-p', '--print', '-r', '--require', '--import', '--input-type', '--env-file',
  '--env-file-if-exists', '--title', '--stack-size', '--max-old-space-size', '--conditions', '-C', '--loader',
  '--experimental-loader', '--unhandled-rejections', '--redirect-warnings', '--disable-warning', '--max-http-header-size']);
internal.nodeValueOptions = valueOpts;
const flagOpts = new Set(['-c', '--check', '-h', '--help', '-v', '--version', '-i', '--interactive', '--no-warnings',
  '--no-deprecation', '--throw-deprecation', '--trace-deprecation', '--trace-warnings', '--trace-uncaught', '--enable-source-maps',
  '--preserve-symlinks', '--preserve-symlinks-main', '--pending-deprecation', '--no-experimental-fetch', '--expose-gc',
  '--harmony', '--abort-on-uncaught-exception', '--trace-exit', '--no-addons', '--use-strict', '--frozen-intrinsics',
  '--test', '--watch', '--inspect', '--inspect-brk', '--zero-fill-buffers', '--no-experimental-global-navigator',
  '--experimental-require-module', '--no-experimental-require-module', '--experimental-detect-module',
  '--no-experimental-detect-module', '--experimental-vm-modules', '--experimental-strip-types', '--experimental-transform-types',
  '--experimental-default-type', '--report-on-fatalerror', '--trace-sigint', '--jitless', '--prof', '--cpu-prof', '--heap-prof']);

function processFlag(name) {
  Object.defineProperty(process, name, { value: true, writable: false, enumerable: true, configurable: true });
}

function parseArgs(args) {
  const o = { evalCode: null, print: false, check: false, requires: [], imports: [], inputType: null, inputTs: false, script: null, rest: [], execArgv: [], envFiles: [] };
  let i = 1;   // args[0] is the command's name
  for (; i < args.length; i++) {
    let a = args[i];
    if (a === '--') { i++; break; }
    if (a === '-' || !a.startsWith('-')) break;
    let val;
    const eq = a.indexOf('=');
    if (a.startsWith('--') && eq > 0) { val = a.slice(eq + 1); a = a.slice(0, eq); }
    if (a === '-pe' || a === '-ep') { o.print = true; a = '-e'; }
    if (/^-[a-z]{2,}$/.test(a) && !valueOpts.has(a) && !flagOpts.has(a)) {
      // Grouped short flags such as -pc.
      const letters = a.slice(1).split('');
      if (letters.every((l) => flagOpts.has('-' + l) || l === 'p' || l === 'e')) {
        o.execArgv.push(args[i]);
        for (const l of letters) {
          if (l === 'p') o.print = true;
          else if (l === 'c') o.check = true;
          else if (l === 'e') { o.evalCode = args[++i] ?? ''; }
        }
        continue;
      }
    }
    o.execArgv.push(args[i]);
    if (valueOpts.has(a) || ((a === '-p' || a === '--print') && val === undefined)) {
      if (val === undefined) {
        if (a === '-p' || a === '--print') {
          o.print = true;
          if (i + 1 < args.length) { val = args[++i]; o.execArgv.push(val); }
          if (val !== undefined) o.evalCode = val;
          continue;
        }
        if (i + 1 >= args.length) {
          nx.write(2, `node: ${a} requires an argument\n`);
          nx.exit(9);
        }
        val = args[++i];
        o.execArgv.push(val);
      }
      switch (a) {
        case '-e': case '--eval': o.evalCode = val; break;
        case '-p': case '--print': o.print = true; o.evalCode = val; break;
        case '-r': case '--require': o.requires.push(val); break;
        case '--import': o.imports.push(val); break;
        case '--input-type':
          if (val !== 'module' && val !== 'commonjs' && val !== 'module-typescript' && val !== 'commonjs-typescript') {
            nx.write(2, `node: --input-type must be "module" or "commonjs"\n`);
            nx.exit(9);
          }
          o.inputType = val.replace('-typescript', '');
          o.inputTs = val.endsWith('-typescript');
          break;
        case '--env-file': o.envFiles.push([val, true]); break;
        case '--env-file-if-exists': o.envFiles.push([val, false]); break;
        case '--title': process.title = val; break;
        default: break;
      }
      continue;
    }
    if (a === '--expose-internals' || a === '--expose_internals') exposeInternals = true;
    if (!flagOpts.has(a)) {
      if (a.startsWith('--experimental-') || a.startsWith('--no-experimental-') || a.startsWith('--trace-') ||
          a.startsWith('--max-') || a.startsWith('--stack-') || a.startsWith('--expose') || a.startsWith('--harmony')) continue;
      nx.write(2, `${args[0] === 'qjs' ? 'qjs' : 'node'}: bad option: ${args[i]}\n`);
      nx.exit(9);
    }
    switch (a) {
      case '-c': case '--check': o.check = true; break;
      case '-h': case '--help': nx.write(1, USAGE); nx.exit(0); break;
      case '-v': case '--version': nx.write(1, VERSION + '\n'); nx.exit(0); break;
      case '-i': case '--interactive': o.interactive = true; break;
      // As Node's: read-only properties of process, there only when set.
      case '--no-warnings': processFlag('noProcessWarnings'); break;
      case '--no-deprecation': processFlag('noDeprecation'); break;
      case '--throw-deprecation': processFlag('throwDeprecation'); break;
      case '--trace-deprecation': processFlag('traceDeprecation'); break;
      case '--trace-warnings': processFlag('traceProcessWarnings'); break;
      case '--test': case '--watch':
        nx.write(2, `node: ${a} is not available in OpenCodeNX's node\n`);
        nx.exit(9);
        break;
      default: break;
    }
  }
  if (o.evalCode === null && i < args.length) {
    o.script = args[i++];
  }
  o.rest = args.slice(i);
  return o;
}

function runMainFile(file) {
  const filename = Module._resolveFilename(path.resolve(file), null, true);
  const src = readText(filename);
  let fmt;
  try {
    fmt = moduleFormat(filename, src);
  } catch (e) {
    throw addTsLoaderFrames(e, [...tsCjsFrames, ...cjsMainTail]);
  }
  if (fmt === 'module') {
    process.argv[1] = filename;
    mainEsmId = filename;
    importMain(filename);
  } else {
    Module._load(filename, null, true);
  }
}

function importMain(id) {
  import(id).catch((e) => {
    const loc = e instanceof SyntaxError && !Object.prototype.hasOwnProperty.call(e, 'stack') ? errorLocation(e) : null;
    if (loc && loc.parse && loc.file.startsWith('file://')) {
      const file = decodeURIComponent(loc.file.slice(7));
      if (virtualModules.has(file)) {
        if (file === id) withNodeFrames(e, tsRetryModules.has(file) ? nodeSyntaxFrames.evalTsEsm : nodeSyntaxFrames.evalEsm);
      } else {
        withNodeFrames(e, esmImportFrames(isTsFile(file), file === id));
      }
    }
    fatal(e, 'uncaughtException');
  });
}

let evalCounter = 0;
const tsRetryModules = new Set();
const kTsHint = Symbol.for('nx.tsHint');
const isTsSyntaxError = (e) => e && (e.code === 'ERR_INVALID_TYPESCRIPT_SYNTAX' || e.code === 'ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX');

// -e's ES module: compiled as it is, or else with its types stripped; when
// it is no TypeScript either, its own SyntaxError led by swc's message.
function evalModuleSource(id, code) {
  try {
    nx.evalScript(code, id, 2);
    return code;
  } catch (originalError) {
    let stripped;
    try {
      stripped = loadBuiltin('internal_modules_typescript').stripTypeScriptModuleTypes(code, '[eval]');
    } catch (tsError) {
      if (isTsSyntaxError(tsError)) {
        if (compileErrorPlace(originalError, id)) withNodeFrames(originalError, nodeSyntaxFrames.evalTsEsm);
        try { setOwnStack(originalError, `${tsError.message}\n\n${originalError.stack}`); } catch {}
        throw originalError;
      }
      throw tsError;
    }
    sources.set(id, stripped);
    return stripped;
  }
}

function runString(code, name, inputType, inputTs) {
  if (inputTs) code = loadBuiltin('internal_modules_typescript').stripTypeScriptModuleTypes(code, '[eval]');
  const isEsm = (c) => inputType === 'module' || (inputType !== 'commonjs' && looksLikeEsm(c) && !/\brequire\s*\(/.test(c));
  let esm = isEsm(code);
  let tsRetry = !inputTs && !inputType;
  if (!esm && tsRetry) {
    // a script that does not compile may be TypeScript
    sources.set(`[${name}]`, code);
    try {
      nx.evalScript(code, `[${name}]`, 1);
    } catch (originalError) {
      if (!(originalError instanceof SyntaxError)) throw originalError;
      let stripped;
      try {
        stripped = loadBuiltin('internal_modules_typescript').stripTypeScriptModuleTypes(code, '[eval]');
      } catch (tsError) {
        if (isTsSyntaxError(tsError)) {
          Object.defineProperty(originalError, kTsHint, { value: tsError.message, configurable: true });
          if (compileErrorPlace(originalError, `[${name}]`)) withNodeFrames(originalError, nodeSyntaxFrames[name === 'stdin' ? 'stdin' : 'eval']);
          throw originalError;
        }
        throw tsError;
      }
      if (isEsm(stripped)) esm = true;   // Node then compiles the original as a module
      else {
        code = stripped;
        tsRetry = false;
      }
    }
  }
  if (esm) {
    const id = path.join(nx.cwd(), `[${name}${++evalCounter}]`);
    virtualModules.set(id, code);
    if (tsRetry) tsRetryModules.add(id);
    esmFiles.add(id);   // file:///…/[eval1] in its errors, as Node's
    rawUrlFiles.add(id);
    sources.set(id, code);
    mainEsmId = id;
    importMain(id);
    return undefined;
  }
  const m = new Module(`[${name}]`, null);
  m.filename = path.join(nx.cwd(), `[${name}]`);
  m.paths = nodeModulePaths(nx.cwd());
  const require = makeRequire(m);
  defineGlobal('require', require);
  defineGlobal('module', m);
  defineGlobal('exports', m.exports);
  defineGlobal('__filename', `[${name}]`);
  defineGlobal('__dirname', '.');
  sources.set(`[${name}]`, code);
  if (inputType === 'commonjs' && name === 'eval') {
    try {
      nx.evalScript(code, `[${name}]`, 1);
    } catch (e) {
      if (compileErrorPlace(e, `[${name}]`)) withNodeFrames(e, nodeSyntaxFrames.evalCjs);
      throw e;
    }
  }
  return nx.evalScript(code, `[${name}]`);
}

// node -i: Node's REPL on stdin and stdout, the process ending with it.
function startRepl() {
  process.stdout.write(`Welcome to Node.js ${VERSION}.\nType ".help" for more information.\n`);
  const repl = loadBuiltin('repl').start({ useGlobal: true, ignoreUndefined: false, breakEvalOnSigint: true });
  repl.on('exit', () => process.exit());
}

// process's keys in Node's order, which console.log(process) shows.
function orderProcessKeys() {
  const order = ['version', 'versions', 'arch', 'platform', 'release', '_rawDebug', 'moduleLoadList', 'binding',
    '_linkedBinding', '_events', '_eventsCount', '_maxListeners', 'domain', '_exiting', 'exitCode', 'config', 'dlopen',
    'uptime', '_getActiveRequests', '_getActiveHandles', 'getActiveResourcesInfo', 'reallyExit', '_kill', 'loadEnvFile',
    'cpuUsage', 'threadCpuUsage', 'resourceUsage', 'memoryUsage', 'constrainedMemory', 'availableMemory', 'kill', 'exit',
    'execve', 'ref', 'unref', 'finalization', 'hrtime', 'openStdin', 'getuid', 'geteuid', 'getgid', 'getegid',
    'getgroups', 'allowedNodeEnvironmentFlags', 'assert', 'features', '_fatalException',
    'setUncaughtExceptionCaptureCallback', 'hasUncaughtExceptionCaptureCallback', 'emitWarning', 'nextTick',
    '_tickCallback', 'sourceMapsEnabled', 'setSourceMapsEnabled', 'getBuiltinModule', '_debugProcess', '_debugEnd',
    '_startProfilerIdleNotifier', '_stopProfilerIdleNotifier', 'stdout', 'stdin', 'stderr', 'abort', 'umask', 'chdir',
    'cwd', 'initgroups', 'setgroups', 'setegid', 'seteuid', 'setgid', 'setuid', 'env', 'title', 'argv', 'execArgv',
    'pid', 'ppid', 'execPath', 'debugPort', 'argv0', '_preload_modules', 'report'];
  const descs = Object.getOwnPropertyDescriptors(process);
  const keys = [...order.filter((k) => descs[k] && descs[k].enumerable && descs[k].configurable),
    ...Object.keys(descs).filter((k) => !order.includes(k) && descs[k].enumerable && descs[k].configurable)];
  for (const k of keys) delete process[k];
  for (const k of keys) Object.defineProperty(process, k, descs[k]);
}

// A Worker's thread (worker_threads): what to run is the first message on
// its control port.
function workerMain([threadId, ctrl, port]) {
  const messaging = loadBuiltin('internal_worker_messaging');
  const m = nx.portTake(ctrl);
  const init = messaging.decode(m[1], m[2], m[3]).data;
  internal.worker = { threadId, ctrl, port, init };
  for (const k of Object.keys(env)) delete env[k];
  Object.assign(env, init.env);
  process.execArgv = init.execArgv;
  process.argv = [EXEC_PATH, init.filename === null ? '[worker eval]' : init.filename, ...init.argv];
  orderProcessKeys();
  if (loadBuiltin('internal/options').getOptionValue('--warnings') && process.env.NODE_NO_WARNINGS !== '1') {
    process.on('warning', lazyWarning().onWarning);
  }
  nx.portPost(ctrl, 5);   // 'online'
  if (init.filename === null) runString(init.code, 'worker eval', init.dataUrl ? 'module' : undefined);
  else runMainFile(init.filename);
  drainTicks();
}

function main() {
  const self = nx.workerSelf();
  if (self) return workerMain(self);
  const o = parseArgs(argv);
  for (const [f, strict] of o.envFiles) {
    if (strict || statKind(path.resolve(f)) === 1) loadEnvFile(f, false);
  }
  process.execArgv = o.execArgv;
  if (loadBuiltin('internal/options').getOptionValue('--warnings') && process.env.NODE_NO_WARNINGS !== '1') {
    process.on('warning', lazyWarning().onWarning);
  }
  const scriptPath = o.script && o.script !== '-' ? path.resolve(o.script) : null;
  process.argv = [EXEC_PATH, ...(scriptPath ? [scriptPath] : o.evalCode === null && o.script === '-' ? ['-'] : []), ...o.rest];
  orderProcessKeys();
  if (!process.env.NODE_OPTIONS) { /* nothing to read */ }

  preloading = true;
  process._preload_modules = o.requires.slice();
  try {
    for (const r of o.requires) {
      const req = Module.createRequire(path.join(nx.cwd(), '[preload]'));
      req(r);
    }
  } finally {
    preloading = false;
  }
  for (const m of o.imports) {
    importMain(m.startsWith('.') || m.startsWith('/') ? path.resolve(m) : m);
  }

  if (o.evalCode !== null) {
    if (o.check) {
      nx.write(2, 'node: either --check or --eval can be used, not both\n');
      nx.exit(9);
    }
    const r = runString(o.evalCode, 'eval', o.inputType, o.inputTs);
    if (o.print) {
      // Node prints -p's value as the process exits, after its ticks
      process.on('exit', () => { loadBuiltin('console').log(r); });
    }
    drainTicks();
    return;
  }
  if (scriptPath) {
    if (o.check) {
      const filename = Module._resolveFilename(scriptPath, null, true);
      const src = readText(filename);
      sources.set(filename, src);
      // Node 22 checks TypeScript as JavaScript, as CommonJS, where an error
      // only ES modules' syntax gives (export, import) is no error: V8 would
      // retry such a file as a module.
      const ts = isTsFile(filename);
      if (!ts && moduleFormat(filename, src) === 'module') {
        try {
          nx.evalScript(src, filename, 2);
        } catch (e) {
          if (compileErrorPlace(e, filename)) withNodeFrames(e, nodeSyntaxFrames.checkEsm);
          throw e;
        }
        return;
      }
      const prefix = `(function ${WRAPPER_NAME}(exports, require, module, __filename, __dirname) {`;
      wrapperOffsets.set(filename, prefix.length);
      try {
        nx.evalScript(prefix + (src.startsWith('#!') ? '//' + src.slice(2) : src) + '\n})', filename, 1);
      } catch (e) {
        if (ts && e instanceof SyntaxError && /^(?:Cannot use import statement outside a module|Unexpected token 'export'|Cannot use 'import\.meta' outside a module)$/.test(e.message)) return;
        const loc = compileErrorPlace(e, filename);
        if (loc) {
          fixWrapperSyntaxError(e, loc, src);
          withNodeFrames(e, nodeSyntaxFrames.checkCjs);
        }
        throw e;
      }
      return;
    }
    runMainFile(scriptPath);
    drainTicks();
    return;
  }
  // No script: the REPL (node -i), or stdin as a program.
  if (o.interactive) {
    startRepl();
    return;
  }
  if (nx.isatty(0)) {
    nx.write(2, 'node: the REPL needs live keyboard input, which this shell does not have yet; '
      + 'pipe code to `node -i`, or run a script (node FILE) or code (node -e CODE)\n');
    nx.exit(9);
  }
  const input = nx.stdin();
  const code = input ? nx.utf8Decode(input) : '';
  runString(code, 'stdin', o.inputType, o.inputTs);
  drainTicks();
}

return {
  main,
  next,
  run,
  beforeExit() {
    if (process._exiting) return false;
    process.emit('beforeExit', exitCodeValue ?? 0);
    drainTicks();
    return next() !== -1;
  },
  exit(code) {
    if (code !== -1 && exitCodeValue === undefined) exitCodeValue = code;
    if (!process._exiting) {
      process._exiting = true;
      process.emit('exit', exitCodeValue ?? 0);
    }
    try { process.stdout._flush && process.stdout._flush(); } catch {}
    return exitCodeValue ?? 0;
  },
  uncaught(err) { return fatal(err, 'uncaughtException'); },
  rejection: onRejection,
  resolveModule: resolveImport,
  moduleSource,
  moduleMeta,
};
})
