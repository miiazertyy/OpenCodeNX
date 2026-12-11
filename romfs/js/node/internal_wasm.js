// WebAssembly for nxsh's node: the namespace, its classes, the checks of
// their arguments and the linking checks, with V8's (Node 22's) messages.
// The modules run on wasm3: src/core/nxsh_wasm.cpp has the natives, and
// says how they work. Every instance of a node run is in one wasm3 runtime,
// so instances share functions, memories, tables, globals and tags.
//
// A Memory, Table, Global or Tag made here is a small module of its own (a
// "holder", built below) that exports it. Functions, memories, tables,
// globals and tags are named by ids between here and the natives; an
// externref is an id into `externs`, which keeps its value for the run.
'use strict';

const nx = internal.nx;

// ── Errors ──

function errorClass(name) {
  const E = {
    [name]: function(message, options) {
      return Reflect.construct(Error, [message, options], new.target === undefined ? E : new.target);
    },
  }[name];
  Object.defineProperty(E, 'length', { value: 1 });
  Object.setPrototypeOf(E, Error);
  E.prototype = Object.create(Error.prototype, {
    constructor: { value: E, writable: true, configurable: true },
    name: { value: name, writable: true, configurable: true },
    message: { value: '', writable: true, configurable: true },
  });
  Object.defineProperty(E, 'prototype', { writable: false, enumerable: false, configurable: false });
  return E;
}
const CompileError = errorClass('CompileError');
const LinkError = errorClass('LinkError');
const RuntimeError = errorClass('RuntimeError');

// ── Conversions, as V8 does them ──

function toPrimitive(v) {
  if (v === null || (typeof v !== 'object' && typeof v !== 'function')) return v;
  const ex = v[Symbol.toPrimitive];
  if (ex !== undefined && ex !== null) {
    const r = ex.call(v, 'number');
    if (r !== null && (typeof r === 'object' || typeof r === 'function'))
      throw new TypeError('Cannot convert object to primitive value');
    return r;
  }
  for (const m of ['valueOf', 'toString']) {
    const f = v[m];
    if (typeof f === 'function') {
      const r = f.call(v);
      if (r === null || (typeof r !== 'object' && typeof r !== 'function')) return r;
    }
  }
  throw new TypeError('Cannot convert object to primitive value');
}

function toNumber(v) {
  const p = toPrimitive(v);
  if (typeof p === 'bigint') throw new TypeError('Cannot convert a BigInt value to a number');
  if (typeof p === 'symbol') throw new TypeError('Cannot convert a Symbol value to a number');
  return +p;
}

// ToBigInt, then wrapped to 64 bits
function toBigInt64(v) {
  const p = toPrimitive(v);
  let b;
  switch (typeof p) {
    case 'bigint': b = p; break;
    case 'boolean': b = p ? 1n : 0n; break;
    case 'string':
      try {
        b = BigInt(p);
      } catch {
        throw new SyntaxError(`Cannot convert ${p} to a BigInt`);
      }
      break;
    default: throw new TypeError(`Cannot convert ${String(p)} to a BigInt`);
  }
  return BigInt.asIntN(64, b);
}

// EnforceRange-like checks of an unsigned long, as V8's JS API words them
function toU32(v, what, prefix) {
  const n = toNumber(v);
  if (!Number.isFinite(n)) throw new TypeError(`${prefix}${what} must be convertible to a valid number`);
  if (n < 0) throw new TypeError(`${prefix}${what} must be non-negative`);
  if (n > 0xffffffff) throw new TypeError(`${prefix}${what} must be in the unsigned long range`);
  return Math.trunc(n);
}

// ── Externrefs and functions ──

const externs = [null];   // id -> value; 0 is null
const externIds = new Map();
let negZeroId = 0;
function externId(v) {
  if (v === null) return 0;
  if (Object.is(v, -0)) {
    if (!negZeroId) {
      negZeroId = externs.length;
      externs.push(-0);
    }
    return negZeroId;
  }
  let id = externIds.get(v);
  if (id === undefined) {
    id = externs.length;
    externs.push(v);
    externIds.set(v, id);
  }
  return id;
}
function externValue(id) { return id === 0 ? null : externs[id]; }

const funcObjects = new Map();   // id -> the exported function's object
const funcIds = new WeakMap();
function funcValue(id) {
  if (id === 0) return null;
  let f = funcObjects.get(id);
  if (f === undefined) {
    f = nx.wasmFunction(id);
    funcObjects.set(id, f);
    funcIds.set(f, id);
  }
  return f;
}
const kNotFunc = 'function-typed object must be null (if nullable) or a Wasm function object';
function wasmFuncId(v) {
  if (v === null) return 0;
  return typeof v === 'function' ? funcIds.get(v) : undefined;
}
function funcId(v) {
  const id = wasmFuncId(v);
  if (id === undefined) throw new TypeError('type incompatibility when transforming from/to JS');
  return id;
}

const TYPE_NAMES = { __proto__: null, 0x7f: 'i32', 0x7e: 'i64', 0x7d: 'f32', 0x7c: 'f64', 0x7b: 'v128',
  0x70: 'funcref', 0x6f: 'externref', 0x6e: 'anyref', 0x69: 'exnref' };
const TYPE_CODES = { __proto__: null, i32: 0x7f, i64: 0x7e, f32: 0x7d, f64: 0x7c, v128: 0x7b,
  anyfunc: 0x70, externref: 0x6f };

// A raw value (what the natives take and give) as JS sees it
function fromRaw(code, r) {
  if (code === 0x70) return funcValue(r);
  if (code === 0x6f) return externValue(r);
  return r;
}
// A JS value as a raw value (ToWebAssemblyValue); badFunc() is the error for
// a funcref that is not one
function toRaw(code, v, badFunc) {
  switch (code) {
    case 0x7f: return toNumber(v) | 0;
    case 0x7e: return toBigInt64(v);
    case 0x7d: return Math.fround(toNumber(v));
    case 0x7c: return toNumber(v);
    case 0x70: {
      const id = wasmFuncId(v);
      if (id === undefined) throw badFunc();
      return id;
    }
    case 0x6f: return externId(v);
  }
  throw new TypeError('type incompatibility when transforming from/to JS');
}

// ── The objects, by id ──

const MODULES = new WeakMap();     // Module -> its info (see compileModule)
const INSTANCES = new WeakMap();   // Instance -> its exports object
const MEMORIES = new WeakMap();    // Memory -> id
const TABLES = new WeakMap();      // Table -> id
const GLOBALS = new WeakMap();     // Global -> id
const TAGS = new WeakMap();        // Tag -> id
const EXCEPTIONS = new WeakMap();  // Exception -> { tag, values, raw }
const memoryObjects = new Map();
const tableObjects = new Map();
const globalObjects = new Map();
const tagObjects = new Map();

function objectFor(map, brand, proto, id) {
  let o = map.get(id);
  if (o === undefined) {
    o = Object.create(proto);
    brand.set(o, id);
    map.set(id, o);
  }
  return o;
}
const memoryObject = (id) => objectFor(memoryObjects, MEMORIES, Memory.prototype, id);
const tableObject = (id) => objectFor(tableObjects, TABLES, Table.prototype, id);
const globalObject = (id) => objectFor(globalObjects, GLOBALS, Global.prototype, id);
const tagObject = (id) => objectFor(tagObjects, TAGS, Tag.prototype, id);

function brand(map, v, what, cls) {
  const id = v !== null && typeof v === 'object' ? map.get(v) : undefined;
  if (id === undefined) throw new TypeError(`${what}: Receiver is not a WebAssembly.${cls}`);
  return id;
}

// ── The natives' helpers ──

const trapErrors = new WeakSet();   // what wasm may not catch
let jsTagId = 0;

function results(v, n) {
  if (v === null || v === undefined || typeof v[Symbol.iterator] !== 'function') {
    const what = v === null ? 'object null' : typeof v === 'number' || typeof v === 'boolean' ? `${typeof v} ${v}` : typeof v;
    throw new TypeError(`${what} is not iterable (cannot read property Symbol(Symbol.iterator))`);
  }
  const a = [...v];
  if (a.length !== n) throw new TypeError('multi-return length mismatch');
  return a;
}

function thrown(e) {
  if (e !== null && typeof e === 'object') {
    if (trapErrors.has(e)) return null;
    const x = EXCEPTIONS.get(e);
    if (x) return [TAGS.get(x.tag), ...x.raw];
  }
  return [jsTagId, externId(e)];
}

function newException(tag, values, raw) {
  const e = Object.create(Exception.prototype);
  EXCEPTIONS.set(e, { tag, values, raw });
  return e;
}

function exception(tagId, raw) {
  const types = nx.wasmTagInfo(tagId);
  return newException(tagObject(tagId), raw.map((r, i) => fromRaw(types[i], r)), raw);
}

function trap(message, stackOverflow) {
  const e = stackOverflow ? new RangeError(message) : new RuntimeError(message);
  trapErrors.add(e);
  return e;
}

nx.wasmInit({
  toBigInt: toBigInt64, externId, externValue, funcId, funcValue, results, thrown, exception, trap,
});
jsTagId = nx.wasmJSTag();

// ── Bytes ──

const typedArrayTag = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), Symbol.toStringTag).get;
const typedArrayBuffer = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), 'buffer').get;
const typedArrayOffset = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), 'byteOffset').get;
const typedArrayLength = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(Uint8Array.prototype), 'byteLength').get;
const arrayBufferLength = Object.getOwnPropertyDescriptor(ArrayBuffer.prototype, 'byteLength').get;

// A copy of a buffer source's bytes, or undefined if it is not one
function bufferBytes(v) {
  if (v === null || typeof v !== 'object') return undefined;
  if (typedArrayTag.call(v) !== undefined)
    return new Uint8Array(typedArrayBuffer.call(v), typedArrayOffset.call(v), typedArrayLength.call(v)).slice();
  try {
    arrayBufferLength.call(v);
  } catch {
    return undefined;
  }
  return new Uint8Array(v).slice();
}

const hex = (b, at, n) => Array.from(b.subarray(at, at + n), (x) => x.toString(16).padStart(2, '0')).join(' ');

class Reader {
  constructor(b, pos = 0, end = b.length) {
    this.b = b;
    this.pos = pos;
    this.end = end;
  }
  byte() {
    if (this.pos >= this.end) throw new RangeError('end');
    return this.b[this.pos++];
  }
  u32() {
    let r = 0, shift = 0, x;
    do {
      x = this.byte();
      r += (x & 0x7f) * 2 ** shift;
      shift += 7;
    } while (x & 0x80);
    return r;
  }
  s33() {
    let r = 0, shift = 0, x;
    do {
      x = this.byte();
      r += (x & 0x7f) * 2 ** shift;
      shift += 7;
    } while (x & 0x80);
    if (x & 0x40) r -= 2 ** shift;
    return r;
  }
  name() {
    const n = this.u32();
    if (this.pos + n > this.end) throw new RangeError('end');
    const s = new TextDecoder().decode(this.b.subarray(this.pos, this.pos + n));
    this.pos += n;
    return s;
  }
  // a value or reference type, as its one-byte code
  valtype() {
    const t = this.byte();
    if (t === 0x63 || t === 0x64) {
      const h = this.s33();
      return h < 0 ? h + 0x80 : 0x70;   // (ref null func) as funcref; a typed function ref as one too
    }
    return t;
  }
  limits() {
    const flags = this.byte();
    const l = { min: this.u32(), max: -1, shared: !!(flags & 2), mem64: !!(flags & 4) };
    if (flags & 1) l.max = this.u32();
    if (flags & 8) this.u32();   // custom page size
    return l;
  }
}

const KINDS = ['function', 'table', 'memory', 'global', 'tag'];

// The module's imports, exports and custom sections. wasm3 has already
// checked it, so this only takes what JS needs.
function readModule(b) {
  const imports = [], exports = [], customs = [];
  const r = new Reader(b, 8);
  while (r.pos < b.length) {
    const id = r.byte();
    const size = r.u32();
    const end = r.pos + size;
    const s = new Reader(b, r.pos, end);
    if (id === 0) {
      const name = s.name();
      customs.push({ name, bytes: b.slice(s.pos, end) });
    } else if (id === 2) {
      for (let n = s.u32(), i = 0; i < n; i++) {
        const imp = { module: s.name(), name: s.name(), kind: KINDS[s.byte()] };
        switch (imp.kind) {
          case 'function': imp.type = s.u32(); break;
          case 'table': imp.type = s.valtype(); Object.assign(imp, s.limits()); break;
          case 'memory': Object.assign(imp, s.limits()); break;
          case 'global': imp.type = s.valtype(); imp.mutable = s.byte() === 1; break;
          case 'tag': s.byte(); imp.type = s.u32(); break;
        }
        imports.push(imp);
      }
    } else if (id === 7) {
      for (let n = s.u32(), i = 0; i < n; i++) exports.push({ name: s.name(), kind: KINDS[s.byte()], index: s.u32() });
    }
    r.pos = end;
  }
  return { imports, exports, customs };
}

const SECTION_NAMES = ['Unknown', 'Type', 'Import', 'Function', 'Table', 'Memory', 'Global', 'Export', 'Start',
  'Element', 'Code', 'Data', 'DataCount', 'Tag'];

// Why the bytes are not a module, for what V8 checks before it decodes the
// sections; or undefined
function headerError(b) {
  if (b.length === 0) return 'BufferSource argument is empty';
  if (b.length < 4) return 'expected 4 bytes, fell off end @+0';
  if (b[0] !== 0 || b[1] !== 0x61 || b[2] !== 0x73 || b[3] !== 0x6d)
    return `expected magic word 00 61 73 6d, found ${hex(b, 0, 4)} @+0`;
  if (b.length < 8) return 'expected 4 bytes, fell off end @+4';
  if (b[4] !== 1 || b[5] !== 0 || b[6] !== 0 || b[7] !== 0)
    return `expected version 01 00 00 00, found ${hex(b, 4, 4)} @+4`;
  const r = new Reader(b, 8);
  try {
    while (r.pos < b.length) {
      const id = r.byte();
      const sizeAt = r.pos;
      const size = r.u32();
      if (id > 13) return `unknown section code #0x${id.toString(16)} @+${r.pos}`;
      if (r.pos + size > b.length) {
        return `section (code ${id}, "${SECTION_NAMES[id]}") extends past end of the module ` +
          `(length ${size}, remaining bytes ${b.length - r.pos}) @+${sizeAt}`;
      }
      r.pos += size;
    }
  } catch {
    return `expected section length @+${r.pos}`;
  }
  return undefined;
}

// A module from bytes: its info, or throws what V8 throws
function compileModule(v, prefix) {
  const b = bufferBytes(v);
  if (b === undefined) throw new TypeError(`${prefix}: Argument 0 must be a buffer source`);
  const bad = headerError(b);
  if (bad !== undefined) throw new CompileError(`${prefix}: ${bad}`);
  const id = nx.wasmCompile(b, true);
  if (typeof id === 'string') throw new CompileError(`${prefix}: ${id}`);
  const info = readModule(b);
  info.id = id;
  return info;
}

// ── Holders: what a Memory, Table, Global or Tag made in JS is ──

const uleb = (n) => {
  const o = [];
  do {
    let x = n % 128;
    n = Math.floor(n / 128);
    if (n) x |= 0x80;
    o.push(x);
  } while (n);
  return o;
};
const section = (id, body) => [id, ...uleb(body.length), ...body];

// The one thing a holder exports, by its kind: its id, or [kind, message]
function holder(sections, kind) {
  const b = new Uint8Array([0, 0x61, 0x73, 0x6d, 1, 0, 0, 0, ...sections, ...section(7, [1, 1, 0x78, kind, 0])]);
  const r = nx.wasmHolder(b);
  if (typeof r[0] === 'number') return r;
  return r[2];
}

const ZERO = { __proto__: null, 0x7f: [0x41, 0], 0x7e: [0x42, 0], 0x7d: [0x43, 0, 0, 0, 0],
  0x7c: [0x44, 0, 0, 0, 0, 0, 0, 0, 0], 0x7b: [0xfd, 12, ...new Array(16).fill(0)] };
function newGlobalId(code, mutable) {
  const init = code in ZERO ? ZERO[code] : [0xd0, code === 0x69 ? 0x69 : code];
  return holder(section(6, [1, code, mutable ? 1 : 0, ...init, 0x0b]), 3);
}
function newTagId(params) {
  return holder([...section(1, [1, 0x60, ...uleb(params.length), ...params, 0]), ...section(13, [1, 0, 0])], 4);
}

// ── Module ──

function Module(bytes) {
  if (new.target === undefined) throw new TypeError("WebAssembly.Module(): WebAssembly.Module must be invoked with 'new'");
  MODULES.set(this, compileModule(bytes, 'WebAssembly.Module()'));
}

function moduleInfo(m, what) {
  const info = m !== null && typeof m === 'object' ? MODULES.get(m) : undefined;
  if (info === undefined) throw new TypeError(`${what}: Argument 0 must be a WebAssembly.Module`);
  return info;
}

const moduleStatics = {
  imports(moduleObject) {
    const info = moduleInfo(moduleObject, 'WebAssembly.Module.imports()');
    return info.imports.map((i) => ({ module: i.module, name: i.name, kind: i.kind }));
  },
  exports(moduleObject) {
    const info = moduleInfo(moduleObject, 'WebAssembly.Module.exports()');
    return info.exports.map((e) => ({ name: e.name, kind: e.kind }));
  },
  customSections(moduleObject, sectionName) {
    const info = moduleInfo(moduleObject, 'WebAssembly.Module.customSections()');
    if (sectionName === undefined) throw new TypeError('WebAssembly.Module.customSections(): Argument 1 is required');
    const name = String(sectionName);
    return info.customs.filter((c) => c.name === name).map((c) => c.bytes.slice().buffer);
  },
};

// ── Instance ──

function importError(Err, prefix, i, imp, msg) {
  return new Err(`${prefix}: Import #${i} module="${imp.module}" function="${imp.name}": ${msg}`);
}

// Links and instantiates: the exports object, or throws what V8 throws
function instantiate(info, importObject, prefix) {
  if (importObject !== undefined && (importObject === null || (typeof importObject !== 'object' && typeof importObject !== 'function')))
    throw new TypeError(`${prefix}: Argument 1 must be an object`);
  if (info.imports.length && importObject === undefined)
    throw new TypeError(`${prefix}: Imports argument must be present and must be an object`);
  const funcs = [], mems = [], tables = [], globals = [], tags = [];
  for (let i = 0; i < info.imports.length; i++) {
    const imp = info.imports[i];
    const mod = importObject[imp.module];
    if (mod === null || (typeof mod !== 'object' && typeof mod !== 'function'))
      throw new TypeError(`${prefix}: Import #${i} module="${imp.module}": module is not an object or function`);
    const v = mod[imp.name];
    const link = (msg) => importError(LinkError, prefix, i, imp, msg);
    switch (imp.kind) {
      case 'function': {
        if (typeof v !== 'function') throw link('function import requires a callable');
        const id = funcIds.get(v);
        if (id !== undefined && nx.wasmImportOk(info.id, 0, funcs.length, id) !== 0)
          throw link('imported function does not match the expected type');
        funcs.push(id === undefined ? v : id);
        break;
      }
      case 'memory': {
        const id = v !== null && typeof v === 'object' ? MEMORIES.get(v) : undefined;
        if (id === undefined) throw link('memory import must be a WebAssembly.Memory object');
        const [pages, max, shared, mem64] = nx.wasmMemoryInfo(id);
        if (mem64 !== imp.mem64)
          throw new LinkError(`${prefix}: cannot import memory${mem64 ? 64 : 32} as memory${imp.mem64 ? 64 : 32}`);
        if (pages < imp.min) throw link(`memory import has ${pages} pages which is smaller than the declared initial of ${imp.min}`);
        if (imp.max !== -1) {
          if (max === -1) throw link('memory import has no maximum limit, expected at most 4294967295');
          if (max > imp.max) throw link(`memory import has a larger maximum size ${max} than the module's declared maximum ${imp.max}`);
        }
        if (shared !== imp.shared)
          throw link(`mismatch in shared state of memory, declared = ${imp.shared ? 1 : 0}, imported = ${shared ? 1 : 0}`);
        mems.push(id);
        break;
      }
      case 'table': {
        const id = v !== null && typeof v === 'object' ? TABLES.get(v) : undefined;
        if (id === undefined) throw link('table import requires a WebAssembly.Table');
        const [code, size, max] = nx.wasmTableInfo(id);
        const n = tables.length;
        if (size < imp.min) throw new LinkError(`${prefix}: table import ${n} is smaller than initial ${imp.min}, got ${size}`);
        if (imp.max !== -1) {
          if (max === -1) throw new LinkError(`${prefix}: table import ${n} has no maximum length, expected ${imp.max}`);
          if (max > imp.max)
            throw new LinkError(`${prefix}: table import ${n} has a larger maximum size ${max} than the module's declared maximum ${imp.max}`);
        }
        if (code !== imp.type) throw link('imported table does not match the expected type');
        tables.push(id);
        break;
      }
      case 'global': {
        const id = v !== null && typeof v === 'object' ? GLOBALS.get(v) : undefined;
        if (id !== undefined) {
          const ok = nx.wasmImportOk(info.id, 3, globals.length, id);
          if (ok === 2) throw link('imported global does not match the expected mutability');
          if (ok !== 0) throw link('imported global does not match the expected type');
          globals.push(id);
          break;
        }
        if (imp.mutable) throw link('imported mutable global must be a WebAssembly.Global object');
        let raw;
        switch (imp.type) {
          case 0x7f: case 0x7d: case 0x7c:
            if (typeof v !== 'number') throw link('global import must be a number, valid Wasm reference, or WebAssembly.Global object');
            raw = toRaw(imp.type, v);
            break;
          case 0x7e:
            if (typeof v !== 'bigint') throw link('global import must be a number, valid Wasm reference, or WebAssembly.Global object');
            raw = BigInt.asIntN(64, v);
            break;
          case 0x6f: raw = externId(v); break;
          case 0x70:
            raw = wasmFuncId(v);
            if (raw === undefined) throw link(kNotFunc);
            break;
          default: throw link('global import must be a number, valid Wasm reference, or WebAssembly.Global object');
        }
        const gid = newGlobalId(imp.type, false);
        if (typeof gid !== 'number') throw link('global import must be a number, valid Wasm reference, or WebAssembly.Global object');
        nx.wasmGlobalSet(gid, raw);
        globals.push(gid);
        break;
      }
      case 'tag': {
        const id = v !== null && typeof v === 'object' ? TAGS.get(v) : undefined;
        if (id === undefined) throw link('tag import requires a WebAssembly.Tag');
        if (nx.wasmImportOk(info.id, 4, tags.length, id) !== 0) throw link('imported tag does not match the expected type');
        tags.push(id);
        break;
      }
    }
  }
  const r = nx.wasmInstantiate(info.id, funcs, mems, tables, globals, tags);
  if (r.length === 2 && typeof r[0] === 'number')
    throw new (r[0] === 2 ? RangeError : RuntimeError)(`${prefix}: ${r[1]}`);
  const exports = { __proto__: null };
  for (let i = 0; i < r.length; i += 3) {
    const id = r[i + 2];
    switch (r[i + 1]) {
      case 0: exports[r[i]] = funcValue(id); break;
      case 1: exports[r[i]] = tableObject(id); break;
      case 2: exports[r[i]] = memoryObject(id); break;
      case 3: exports[r[i]] = globalObject(id); break;
      case 4: exports[r[i]] = tagObject(id); break;
    }
  }
  return Object.freeze(exports);
}

function Instance(module) {
  const importObject = arguments[1];
  if (new.target === undefined) throw new TypeError("WebAssembly.Instance(): WebAssembly.Instance must be invoked with 'new'");
  const info = moduleInfo(module, 'WebAssembly.Instance()');
  INSTANCES.set(this, instantiate(info, importObject, 'WebAssembly.Instance()'));
}
function newInstance(info, importObject, prefix) {
  const o = Object.create(Instance.prototype);
  INSTANCES.set(o, instantiate(info, importObject, prefix));
  return o;
}

const instanceProto = {
  get exports() {
    const e = this !== null && typeof this === 'object' ? INSTANCES.get(this) : undefined;
    if (e === undefined) throw new TypeError('WebAssembly.Instance.exports(): Receiver is not a WebAssembly.Instance');
    return e;
  },
};

// ── Memory ──

// A descriptor's unsigned long property: undefined when absent
function descriptorU32(d, prop, prefix, lower, upper) {
  const v = d[prop];
  if (v === undefined) return undefined;
  const n = toU32(v, `Property '${prop}'`, prefix);
  if (n < lower) throw new RangeError(`${prefix}Property '${prop}': value ${n} is below the lower bound ${lower}`);
  if (n > upper) throw new RangeError(`${prefix}Property '${prop}': value ${n} is above the upper bound ${upper}`);
  return n;
}

function Memory(descriptor) {
  const P = 'WebAssembly.Memory(): ';
  if (new.target === undefined) throw new TypeError("WebAssembly.Memory(): WebAssembly.Memory must be invoked with 'new'");
  if (descriptor === null || (typeof descriptor !== 'object' && typeof descriptor !== 'function'))
    throw new TypeError(`${P}Argument 0 must be a memory descriptor`);
  let mem64 = false;
  const index = descriptor.index;
  if (index !== undefined) {
    const s = String(index);
    if (s === 'i64') mem64 = true;
    else if (s !== 'i32') throw new TypeError(`${P}Unknown memory index`);
  }
  const initial = descriptorU32(descriptor, 'initial', P, 0, 65536);
  if (initial === undefined) throw new TypeError(`${P}Property 'initial' is required`);
  const maximum = descriptorU32(descriptor, 'maximum', P, initial, 65536);
  const shared = !!descriptor.shared;
  if (shared && maximum === undefined) throw new TypeError(`${P}If shared is true, maximum property should be defined.`);
  const flags = (maximum !== undefined ? 1 : 0) | (shared ? 2 : 0) | (mem64 ? 4 : 0);
  const id = holder(section(5, [1, flags, ...uleb(initial), ...(maximum !== undefined ? uleb(maximum) : [])]), 2);
  if (typeof id !== 'number') throw new RangeError(`${P}could not allocate memory`);
  MEMORIES.set(this, id);
  memoryObjects.set(id, this);
}

const memoryProto = {
  grow(delta) {
    const P = 'WebAssembly.Memory.grow(): ';
    const id = brand(MEMORIES, this, 'WebAssembly.Memory.grow()', 'Memory');
    const n = toU32(delta, 'Argument 0', P);
    const [pages, max] = nx.wasmMemoryInfo(id);
    if (pages + n > (max === -1 ? 65536 : max)) {
      if (max !== -1) throw new RangeError(`${P}Maximum memory size exceeded`);
      throw new RangeError(`${P}Unable to grow instance memory`);
    }
    const old = nx.wasmMemoryGrow(id, n);
    if (old === -1) throw new RangeError(`${P}Maximum memory size exceeded`);
    if (old < 0) throw new RangeError(`${P}Unable to grow instance memory`);
    return old;
  },
  get buffer() {
    const id = brand(MEMORIES, this, 'WebAssembly.Memory.buffer', 'Memory');
    const b = nx.wasmMemoryBuffer(id);
    if (nx.wasmMemoryInfo(id)[2]) Object.freeze(b);
    return b;
  },
};

// ── Table ──

function tableValue(code, args, i, error) {
  if (args.length <= i) return code === 0x70 ? 0 : externId(undefined);
  const v = args[i];
  if (code === 0x70 && v === undefined) return 0;
  return toRaw(code, v, error);
}

function Table(descriptor) {
  const P = 'WebAssembly.Table(): ';
  if (new.target === undefined) throw new TypeError("WebAssembly.Table(): WebAssembly.Table must be invoked with 'new'");
  if (descriptor === null || (typeof descriptor !== 'object' && typeof descriptor !== 'function'))
    throw new TypeError(`${P}Argument 0 must be a table descriptor`);
  const element = descriptor.element;
  const name = element === undefined ? undefined : String(element);
  const code = name === 'anyfunc' ? 0x70 : name === 'externref' ? 0x6f : 0;
  if (!code) throw new TypeError(`${P}Descriptor property 'element' must be a WebAssembly reference type`);
  const initial = descriptorU32(descriptor, 'initial', P, 0, 10000000);
  if (initial === undefined) throw new TypeError(`${P}Property 'initial' is required`);
  const maximum = descriptorU32(descriptor, 'maximum', P, initial, 0xffffffff);
  const init = tableValue(code, arguments, 1, () => new TypeError(
    `${P}Argument 2 must be undefined or a value of type compatible with the type of the new table: ${kNotFunc}.`));
  const limits = maximum !== undefined ? [1, 0, ...uleb(maximum)] : [0, 0];
  const id = holder(section(4, [1, code, ...limits]), 1);
  if (typeof id !== 'number' || nx.wasmTableGrow(id, initial, init) < 0) throw new RangeError(`${P}could not allocate table`);
  TABLES.set(this, id);
  tableObjects.set(id, this);
}

function tableIndex(id, index, what) {
  const P = `WebAssembly.Table.${what}(): `;
  const i = toU32(index, 'Argument 0', P);
  const [code, size] = nx.wasmTableInfo(id);
  if (i >= size) throw new RangeError(`${P}invalid index ${i} into ${TYPE_NAMES[code]} table of size ${size}`);
  return [i, code];
}

const tableProto = {
  get length() {
    return nx.wasmTableInfo(brand(TABLES, this, 'WebAssembly.Table.length()', 'Table'))[1];
  },
  grow(delta) {
    const P = 'WebAssembly.Table.grow(): ';
    const id = brand(TABLES, this, 'WebAssembly.Table.grow()', 'Table');
    const n = toU32(delta, 'Argument 0', P);
    const code = nx.wasmTableInfo(id)[0];
    const v = tableValue(code, arguments, 1, () => new TypeError(`${P}Argument 1 is invalid: ${kNotFunc}`));
    const old = nx.wasmTableGrow(id, n, v);
    if (old < 0) throw new RangeError(`${P}failed to grow table by ${n}`);
    return old;
  },
  set(index) {
    const P = 'WebAssembly.Table.set(): ';
    const id = brand(TABLES, this, 'WebAssembly.Table.set()', 'Table');
    const [i, code] = tableIndex(id, index, 'set');
    const v = tableValue(code, arguments, 1, () => new TypeError(`${P}Argument 1 is invalid for table: ${kNotFunc}`));
    nx.wasmTableSet(id, i, v);
  },
  get(index) {
    const id = brand(TABLES, this, 'WebAssembly.Table.get()', 'Table');
    const [i, code] = tableIndex(id, index, 'get');
    return fromRaw(code, nx.wasmTableGet(id, i));
  },
};

// ── Global ──

function Global(descriptor) {
  const P = 'WebAssembly.Global(): ';
  if (new.target === undefined) throw new TypeError("WebAssembly.Global(): WebAssembly.Global must be invoked with 'new'");
  if (descriptor === null || (typeof descriptor !== 'object' && typeof descriptor !== 'function'))
    throw new TypeError(`${P}Argument 0 must be a global descriptor`);
  const mutable = !!descriptor.mutable;
  const value = descriptor.value;
  const name = value === undefined ? undefined : String(value);
  const code = name === undefined ? undefined : TYPE_CODES[name];
  if (code === undefined) throw new TypeError(`${P}Descriptor property 'value' must be a WebAssembly type`);
  if (code === 0x7b) throw new TypeError(`${P}A global of type 'v128' cannot be created in JavaScript`);
  let raw;
  const v = arguments[1];
  if (code === 0x70 || code === 0x6f || code === 0x69) {
    if (arguments.length < 2) raw = code === 0x6f ? externId(undefined) : 0;
    else if (code === 0x69) throw new TypeError(`${P}${kNotFunc}`);
    else raw = toRaw(code, v, () => new TypeError(`${P}${kNotFunc}`));
  } else {
    raw = v === undefined ? (code === 0x7e ? 0n : 0) : toRaw(code, v);
  }
  const id = newGlobalId(code, mutable);
  if (typeof id !== 'number') throw new RangeError(`${P}could not allocate global`);
  if (code !== 0x69) nx.wasmGlobalSet(id, raw);
  GLOBALS.set(this, id);
  globalObjects.set(id, this);
}

function globalValue(id, what) {
  const code = nx.wasmGlobalInfo(id)[0];
  if (code === 0x7b || code === 0x69) throw new TypeError(`${what}: invalid type ${TYPE_NAMES[code]}`);
  return fromRaw(code, nx.wasmGlobalGet(id));
}

const globalProto = {
  valueOf() {
    return globalValue(brand(GLOBALS, this, 'WebAssembly.Global.valueOf()', 'Global'), 'WebAssembly.Global.valueOf()');
  },
  get value() {
    return globalValue(brand(GLOBALS, this, 'get WebAssembly.Global.value', 'Global'), 'get WebAssembly.Global.value');
  },
  set value(v) {
    const P = 'set WebAssembly.Global.value: ';
    const id = brand(GLOBALS, this, 'set WebAssembly.Global.value', 'Global');
    const [code, mutable] = nx.wasmGlobalInfo(id);
    if (!mutable) throw new TypeError(`${P}Can't set the value of an immutable global.`);
    if (arguments.length < 1) throw new TypeError(`${P}Argument 0 is required`);
    if (code === 0x7b || code === 0x69) throw new TypeError(`${P}invalid type ${TYPE_NAMES[code]}`);
    nx.wasmGlobalSet(id, toRaw(code, v, () => new TypeError(`${P}${kNotFunc}`)));
  },
};

// ── Tag ──

function Tag(type) {
  const P = 'WebAssembly.Tag(): ';
  if (new.target === undefined) throw new TypeError("WebAssembly.Tag(): WebAssembly.Tag must be invoked with 'new'");
  if (type === null || (typeof type !== 'object' && typeof type !== 'function'))
    throw new TypeError(`${P}Argument 0 must be a tag type`);
  const params = type.parameters;
  if (params === null || (typeof params !== 'object' && typeof params !== 'function'))
    throw new TypeError(`${P}Argument 0 must be a tag type with 'parameters'`);
  const len = params.length;
  if (len === undefined) throw new TypeError(`${P}Argument 0 contains parameters without 'length'`);
  const n = toU32(len, "Argument 0 contains parameters with 'length'", P);
  const codes = [];
  for (let i = 0; i < n; i++) {
    const c = TYPE_CODES[String(params[i])];
    if (c === undefined) throw new TypeError(`${P}Argument 0 parameter type at index #${i} must be a value type`);
    codes.push(c);
  }
  const id = newTagId(codes);
  if (typeof id !== 'number') throw new RangeError(`${P}could not allocate tag`);
  TAGS.set(this, id);
  tagObjects.set(id, this);
}

// ── Exception ──

function tagId(v, what) {
  const id = v !== null && typeof v === 'object' ? TAGS.get(v) : undefined;
  if (id === undefined) throw new TypeError(`${what}: Argument 0 must be a WebAssembly.Tag`);
  return id;
}

function Exception(tag) {
  const payload = arguments[1], options = arguments[2];
  const P = 'WebAssembly.Exception(): ';
  if (new.target === undefined) throw new TypeError("WebAssembly.Exception(): WebAssembly.Exception must be invoked with 'new'");
  const id = tag !== null && typeof tag === 'object' ? TAGS.get(tag) : undefined;
  if (id === undefined) throw new TypeError(`${P}Argument 0 must be a WebAssembly tag`);
  if (id === jsTagId) throw new TypeError(`${P}Argument 0 cannot be WebAssembly.JSTag`);
  if (payload === null || (typeof payload !== 'object' && typeof payload !== 'function'))
    throw new TypeError(`${P}Exception values must be an iterable object`);
  const types = nx.wasmTagInfo(id);
  const values = typeof payload[Symbol.iterator] === 'function' ? [...payload] : Array.from({ length: toNumber(payload.length) >>> 0 }, (_, i) => payload[i]);
  if (values.length !== types.length) throw new TypeError(`${P}Number of exception values does not match signature length`);
  const raw = [];
  for (let i = 0; i < types.length; i++) {
    if (types[i] === 0x7b || types[i] === 0x69) throw new TypeError(`${P}Invalid type ${TYPE_NAMES[types[i]]}`);
    raw.push(toRaw(types[i], values[i], () => new TypeError(kNotFunc)));
    values[i] = fromRaw(types[i], raw[i]);
  }
  EXCEPTIONS.set(this, { tag, values, raw });
  if (options !== null && typeof options === 'object' && options.traceStack) {
    let stack = new Error().stack;
    Object.defineProperty(this, 'stack', {
      get() { return stack; },
      set(v) { stack = v; },
      configurable: true,
    });
  }
}

const exceptionProto = {
  getArg(exceptionTag, index) {
    const P = 'WebAssembly.Exception.getArg()';
    const x = brandException(this, P);
    const id = tagId(exceptionTag, P);
    if (id !== TAGS.get(x.tag)) throw new TypeError(`${P}: First argument does not match the exception tag`);
    const i = toU32(index, 'Index', `${P}: `);
    if (i >= x.values.length) throw new RangeError(`${P}: Index out of range`);
    return x.values[i];
  },
  is(exceptionTag) {
    const P = 'WebAssembly.Exception.is()';
    const x = brandException(this, P);
    return tagId(exceptionTag, P) === TAGS.get(x.tag);
  },
};
function brandException(v, what) {
  const x = v !== null && typeof v === 'object' ? EXCEPTIONS.get(v) : undefined;
  if (x === undefined) throw new TypeError(`${what}: Receiver is not a WebAssembly.Exception`);
  return x;
}

// ── The classes' shape ──

function setUp(C, name, proto) {
  const p = C.prototype;
  if (proto) {
    for (const k of Reflect.ownKeys(proto)) {
      const d = Object.getOwnPropertyDescriptor(proto, k);
      d.enumerable = true;
      Object.defineProperty(p, k, d);
    }
  }
  Object.defineProperty(p, Symbol.toStringTag, { value: `WebAssembly.${name}`, configurable: true });
  Object.defineProperty(C, 'prototype', { writable: false });
}
setUp(Module, 'Module');
for (const k of Object.keys(moduleStatics))
  Object.defineProperty(Module, k, { value: moduleStatics[k], writable: true, enumerable: true, configurable: true });
setUp(Instance, 'Instance', instanceProto);
setUp(Memory, 'Memory', memoryProto);
setUp(Table, 'Table', tableProto);
setUp(Global, 'Global', globalProto);
setUp(Tag, 'Tag', undefined);
setUp(Exception, 'Exception', exceptionProto);

const JSTag = tagObject(jsTagId);

// ── The namespace's functions ──

function isBufferSource(v) {
  return bufferBytes(v) !== undefined;
}

const functions = {
  compile(bytes) {
    return new Promise((resolve) => resolve(newModuleObject(compileModule(bytes, 'WebAssembly.compile()'))));
  },
  validate(bytes) {
    const b = bufferBytes(bytes);
    if (b === undefined) throw new TypeError('WebAssembly.validate(): Argument 0 must be a buffer source');
    return headerError(b) === undefined && nx.wasmCompile(b, false) === true;
  },
  instantiate(source) {
    const importObject = arguments[1];
    const P = 'WebAssembly.instantiate()';
    return new Promise((resolve) => {
      const info = source !== null && typeof source === 'object' ? MODULES.get(source) : undefined;
      if (info === undefined && !isBufferSource(source))
        throw new TypeError(`${P}: Argument 0 must be a buffer source or a WebAssembly.Module object`);
      if (importObject !== undefined && (importObject === null || (typeof importObject !== 'object' && typeof importObject !== 'function')))
        throw new TypeError(`${P}: Argument 1 must be an object`);
      if (info !== undefined) {
        resolve(Promise.resolve().then(() => newInstance(info, importObject, P)));
        return;
      }
      const m = compileModule(source, P);
      resolve(Promise.resolve().then(() => ({ module: newModuleObject(m), instance: newInstance(m, importObject, P) })));
    });
  },
  compileStreaming(source) {
    return streamed(source, 'WebAssembly.compileStreaming()').then((m) => newModuleObject(m));
  },
  instantiateStreaming(source) {
    const importObject = arguments[1];
    const P = 'WebAssembly.instantiateStreaming()';
    return streamed(source, P).then((m) => ({ module: newModuleObject(m), instance: newInstance(m, importObject, P) }));
  },
};

function newModuleObject(info) {
  const o = Object.create(Module.prototype);
  MODULES.set(o, info);
  return o;
}

// The module a Response (or a promise of one) holds, as Node takes it
async function streamed(source, prefix) {
  const { ERR_INVALID_ARG_TYPE, ERR_WEBASSEMBLY_RESPONSE } = require('internal/errors').codes;
  const response = await source;
  if (!(response instanceof globalThis.Response))
    throw new ERR_INVALID_ARG_TYPE('source', ['Response', 'Promise resolving to Response'], response);
  const contentType = response.headers.get('Content-Type');
  if (contentType !== 'application/wasm') throw new ERR_WEBASSEMBLY_RESPONSE(`has unsupported MIME type '${contentType}'`);
  if (!response.ok) throw new ERR_WEBASSEMBLY_RESPONSE(`has status code ${response.status}`);
  if (response.bodyUsed !== false) throw new ERR_WEBASSEMBLY_RESPONSE('body has already been used');
  const bytes = await response.arrayBuffer();
  return compileModule(bytes, prefix);
}

// ── WebAssembly ──

const WebAssembly = {};
const value = (v, enumerable = false, writable = true) => ({ value: v, writable, enumerable, configurable: true });
Object.defineProperties(WebAssembly, {
  compile: value(functions.compile, true),
  validate: value(functions.validate, true),
  instantiate: value(functions.instantiate, true),
  Module: value(Module),
  Instance: value(Instance),
  Table: value(Table),
  Memory: value(Memory),
  Global: value(Global),
  Tag: value(Tag),
  JSTag: value(JSTag, false, false),
  Exception: value(Exception),
  CompileError: value(CompileError),
  LinkError: value(LinkError),
  RuntimeError: value(RuntimeError),
  compileStreaming: value(functions.compileStreaming, true),
  instantiateStreaming: value(functions.instantiateStreaming, true),
  [Symbol.toStringTag]: { value: 'WebAssembly', configurable: true },
});

module.exports = { WebAssembly };
