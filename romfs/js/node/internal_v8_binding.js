// The bindings under Node's lib/v8.js: serdes (V8's ValueSerializer and
// ValueDeserializer, its wire format version 15 byte for byte), the heap
// statistics of internalBinding('v8') from this runtime's own count, and
// what needs V8's inspector (heap snapshots, queryObjects), which says so.
'use strict';

const nx = internal.nx;
const { Buffer } = require('buffer');
const {
  codes: { ERR_FEATURE_UNAVAILABLE_ON_PLATFORM, ERR_INVALID_ARG_TYPE },
} = require('internal/errors');

const kLatestVersion = 15;
// A Serializer with this method writes the objects it picks as host objects
// (internal/worker_messaging: ports and Blobs on their way to a Worker).
const kHostObject = Symbol('kHostObject');

// ── The tags of V8's value-serializer.cc ──
const T = {
  version: 0xFF, padding: 0x00, verifyObjectCount: 0x3F, theHole: 0x2D, undefined: 0x5F, null: 0x30,
  true: 0x54, false: 0x46, int32: 0x49, uint32: 0x55, double: 0x4E, bigint: 0x5A, utf8String: 0x53,
  oneByteString: 0x22, twoByteString: 0x63, objectReference: 0x5E, beginJSObject: 0x6F, endJSObject: 0x7B,
  beginSparseJSArray: 0x61, endSparseJSArray: 0x40, beginDenseJSArray: 0x41, endDenseJSArray: 0x24,
  date: 0x44, trueObject: 0x79, falseObject: 0x78, numberObject: 0x6E, bigintObject: 0x7A, stringObject: 0x73,
  regexp: 0x52, beginJSMap: 0x3B, endJSMap: 0x3A, beginJSSet: 0x27, endJSSet: 0x2C, arrayBuffer: 0x42,
  resizableArrayBuffer: 0x7E, arrayBufferTransfer: 0x74, arrayBufferView: 0x56, sharedArrayBuffer: 0x75,
  hostObject: 0x5C, error: 0x72,
};
const errorTags = { EvalError: 0x45, RangeError: 0x52, ReferenceError: 0x46, SyntaxError: 0x53, TypeError: 0x54, URIError: 0x55 };
const errorByTag = new Map(Object.entries(errorTags).map(([k, v]) => [v, k]));
const kErrMessage = 0x6D;
const kErrCause = 0x63;
const kErrStack = 0x73;
const kErrEnd = 0x2E;

const viewTags = new Map([
  ['Int8Array', 0x62], ['Uint8Array', 0x42], ['Uint8ClampedArray', 0x43], ['Int16Array', 0x77],
  ['Uint16Array', 0x57], ['Int32Array', 0x64], ['Uint32Array', 0x44], ['Float16Array', 0x68],
  ['Float32Array', 0x66], ['Float64Array', 0x46], ['BigInt64Array', 0x71], ['BigUint64Array', 0x51],
  ['DataView', 0x3F],
]);
const viewByTag = new Map([...viewTags].map(([k, v]) => [v, k]));

const regexpFlags = { g: 1, i: 2, m: 4, y: 8, u: 16, s: 32, l: 64, d: 128, v: 256 };

function isView(v) {
  return ArrayBuffer.isView(v);
}

// What V8's message names a value it cannot clone by.
function describe(v) {
  if (typeof v === 'function') return Function.prototype.toString.call(v);
  if (typeof v === 'symbol') return v.toString();
  let name;
  try { name = v.constructor && v.constructor.name; } catch { /* a throwing getter */ }
  return `#<${name || 'Object'}>`;
}

const f64 = new Float64Array(1);
const f64bytes = new Uint8Array(f64.buffer);

class Serializer {
  #buf = new Uint8Array(64);
  #len = 0;
  #ids = new Map();
  #nextId = 0;
  #viewsAsHostObjects = false;
  #transfers = new Map();

  #reserve(n) {
    if (this.#len + n <= this.#buf.length) return;
    let size = this.#buf.length * 2;
    while (size < this.#len + n) size *= 2;
    const b = new Uint8Array(size);
    b.set(this.#buf.subarray(0, this.#len));
    this.#buf = b;
  }

  #byte(b) {
    this.#reserve(1);
    this.#buf[this.#len++] = b;
  }

  #bytes(u8) {
    this.#reserve(u8.length);
    this.#buf.set(u8, this.#len);
    this.#len += u8.length;
  }

  #varint(n) {
    // n: a non-negative integer up to 2^53, or a BigInt.
    if (typeof n === 'bigint') {
      do {
        let b = Number(n & 0x7Fn);
        n >>= 7n;
        if (n) b |= 0x80;
        this.#byte(b);
      } while (n);
      return;
    }
    do {
      let b = n % 128;
      n = Math.floor(n / 128);
      if (n) b |= 0x80;
      this.#byte(b);
    } while (n);
  }

  #zigzag(n) {
    this.#varint(((n << 1) ^ (n >> 31)) >>> 0);
  }

  #double(d) {
    f64[0] = d;
    this.#bytes(f64bytes);
  }

  #cloneError(v) {
    const E = this._getDataCloneError || Error;
    return new E(`${describe(v)} could not be cloned.`);
  }

  #string(s) {
    let oneByte = true;
    for (let i = 0; i < s.length; i++) {
      if (s.charCodeAt(i) > 0xFF) { oneByte = false; break; }
    }
    if (oneByte) {
      this.#byte(T.oneByteString);
      this.#varint(s.length);
      this.#reserve(s.length);
      for (let i = 0; i < s.length; i++) this.#buf[this.#len++] = s.charCodeAt(i);
      return;
    }
    const byteLength = s.length * 2;
    // Two-byte data starts at an even offset.
    if ((this.#len + 1 + varintSize(byteLength)) & 1) this.#byte(T.padding);
    this.#byte(T.twoByteString);
    this.#varint(byteLength);
    this.#reserve(byteLength);
    for (let i = 0; i < s.length; i++) {
      const c = s.charCodeAt(i);
      this.#buf[this.#len++] = c & 0xFF;
      this.#buf[this.#len++] = c >> 8;
    }
  }

  #bigintContents(n) {
    const neg = n < 0n;
    let m = neg ? -n : n;
    const words = [];
    while (m > 0n) {
      words.push(m & 0xFFFFFFFFFFFFFFFFn);
      m >>= 64n;
    }
    this.#varint(words.length * 8 * 2 + (neg ? 1 : 0));
    for (const w of words) {
      let x = w;
      for (let i = 0; i < 8; i++) {
        this.#byte(Number(x & 0xFFn));
        x >>= 8n;
      }
    }
  }

  // A number as V8 writes a Smi or a heap number.
  #number(n) {
    if (Number.isInteger(n) && n >= -0x80000000 && n <= 0x7FFFFFFF && !Object.is(n, -0)) {
      this.#byte(T.int32);
      this.#zigzag(n);
    } else {
      this.#byte(T.double);
      this.#double(n);
    }
  }

  // A property key: an array index as a number, the rest as strings.
  #key(k) {
    const i = arrayIndex(k);
    if (i >= 0) this.#number(i);
    else this.#string(k);
  }

  #value(v) {
    switch (typeof v) {
      case 'undefined': this.#byte(T.undefined); return;
      case 'boolean': this.#byte(v ? T.true : T.false); return;
      case 'number': this.#number(v); return;
      case 'bigint': this.#byte(T.bigint); this.#bigintContents(v); return;
      case 'string': this.#string(v); return;
      case 'symbol': throw this.#cloneError(v);
      default:
        if (v === null) {
          this.#byte(T.null);
          return;
        }
        this.#receiver(v);
    }
  }

  #receiver(o) {
    const cls = typeof o === 'function' ? 'Function' : internal.classOf(o);
    // A view's buffer goes first, before the view takes its id.
    if (!this.#viewsAsHostObjects && viewTags.has(cls) && !this.#ids.has(o)) {
      this.#receiver(o.buffer);
    }
    const id = this.#ids.get(o);
    if (id !== undefined) {
      this.#byte(T.objectReference);
      this.#varint(id);
      return;
    }
    this.#ids.set(o, this.#nextId++);
    if (typeof o === 'function' || internal.proxyDetails(o) !== undefined) throw this.#cloneError(o);
    if (this[kHostObject] !== undefined && this[kHostObject](o)) {
      this.#byte(T.hostObject);
      this._writeHostObject(o);
      return;
    }
    switch (cls) {
      case 'Array': this.#array(o); return;
      case 'Object': case 'Arguments': this.#object(o); return;
      case 'Date':
        this.#byte(T.date);
        this.#double(Date.prototype.getTime.call(o));
        return;
      case 'Boolean':
        this.#byte(Boolean.prototype.valueOf.call(o) ? T.trueObject : T.falseObject);
        return;
      case 'Number':
        this.#byte(T.numberObject);
        this.#double(Number.prototype.valueOf.call(o));
        return;
      case 'BigInt':
        this.#byte(T.bigintObject);
        this.#bigintContents(BigInt.prototype.valueOf.call(o));
        return;
      case 'String':
        this.#byte(T.stringObject);
        this.#string(String.prototype.valueOf.call(o));
        return;
      case 'RegExp': {
        this.#byte(T.regexp);
        this.#string(o.source);
        let flags = 0;
        for (const ch of o.flags) flags |= regexpFlags[ch] || 0;
        this.#varint(flags);
        return;
      }
      case 'Map': {
        const entries = [...Map.prototype.entries.call(o)];
        this.#byte(T.beginJSMap);
        for (const [k, v] of entries) {
          this.#value(k);
          this.#value(v);
        }
        this.#byte(T.endJSMap);
        this.#varint(entries.length * 2);
        return;
      }
      case 'Set': {
        const values = [...Set.prototype.values.call(o)];
        this.#byte(T.beginJSSet);
        for (const v of values) this.#value(v);
        this.#byte(T.endJSSet);
        this.#varint(values.length);
        return;
      }
      case 'ArrayBuffer': {
        if (this.#transfers.has(o)) {
          this.#byte(T.arrayBufferTransfer);
          this.#varint(this.#transfers.get(o));
          return;
        }
        const bytes = new Uint8Array(o);
        if (o.resizable) {
          this.#byte(T.resizableArrayBuffer);
          this.#varint(o.byteLength);
          this.#varint(o.maxByteLength);
        } else {
          this.#byte(T.arrayBuffer);
          this.#varint(o.byteLength);
        }
        this.#bytes(bytes);
        return;
      }
      case 'SharedArrayBuffer': {
        if (typeof this._getSharedArrayBufferId !== 'function') throw this.#cloneError(o);
        this.#byte(T.sharedArrayBuffer);
        this.#varint(this._getSharedArrayBufferId(o) >>> 0);
        return;
      }
      case 'Error': this.#error(o); return;
      default:
        if (viewTags.has(cls)) {
          if (this.#viewsAsHostObjects) {
            this.#byte(T.hostObject);
            this._writeHostObject(o);
            return;
          }
          this.#byte(T.arrayBufferView);
          this.#byte(viewTags.get(cls));
          this.#varint(o.byteOffset);
          this.#varint(o.byteLength);
          this.#varint(0);   // flags: not length-tracking, not on a resizable buffer
          return;
        }
        throw this.#cloneError(o);
    }
  }

  #object(o) {
    this.#byte(T.beginJSObject);
    let n = 0;
    for (const k of Object.keys(o)) {
      if (!Object.prototype.propertyIsEnumerable.call(o, k)) continue;   // gone meanwhile
      this.#key(k);
      this.#value(o[k]);
      n++;
    }
    this.#byte(T.endJSObject);
    this.#varint(n);
  }

  #array(a) {
    const length = a.length;
    let dense = true;
    for (let i = 0; i < length; i++) {
      if (!Object.prototype.hasOwnProperty.call(a, i)) { dense = false; break; }
    }
    if (dense) {
      this.#byte(T.beginDenseJSArray);
      this.#varint(length);
      for (let i = 0; i < length; i++) {
        if (Object.prototype.hasOwnProperty.call(a, i)) this.#value(a[i]);
        else this.#byte(T.theHole);
      }
      let n = 0;
      for (const k of Object.keys(a)) {
        if (arrayIndex(k) >= 0 && arrayIndex(k) < length) continue;
        this.#key(k);
        this.#value(a[k]);
        n++;
      }
      this.#byte(T.endDenseJSArray);
      this.#varint(n);
      this.#varint(length);
      return;
    }
    this.#byte(T.beginSparseJSArray);
    this.#varint(length);
    let n = 0;
    for (const k of Object.keys(a)) {
      this.#key(k);
      this.#value(a[k]);
      n++;
    }
    this.#byte(T.endSparseJSArray);
    this.#varint(n);
    this.#varint(length);
  }

  #error(e) {
    const message = Object.getOwnPropertyDescriptor(e, 'message');
    const cause = Object.getOwnPropertyDescriptor(e, 'cause');
    this.#byte(T.error);
    const name = String(e.name);
    if (Object.prototype.hasOwnProperty.call(errorTags, name)) this.#varint(errorTags[name]);
    if (message && 'value' in message) {
      this.#varint(kErrMessage);
      this.#string(String(message.value));
    }
    const stack = e.stack;
    if (typeof stack === 'string') {
      this.#varint(kErrStack);
      this.#string(stack);
    }
    if (cause && 'value' in cause) {
      this.#varint(kErrCause);
      this.#value(cause.value);
    }
    this.#varint(kErrEnd);
  }

  writeHeader() {
    this.#byte(T.version);
    this.#varint(kLatestVersion);
  }

  writeValue(value) {
    this.#value(value);
    return true;
  }

  releaseBuffer() {
    const out = Buffer.from(this.#buf.subarray(0, this.#len));
    this.#buf = new Uint8Array(64);
    this.#len = 0;
    return out;
  }

  transferArrayBuffer(id, arrayBuffer) {
    if (internal.classOf(arrayBuffer) !== 'ArrayBuffer' && internal.classOf(arrayBuffer) !== 'SharedArrayBuffer') {
      throw new ERR_INVALID_ARG_TYPE('arrayBuffer', ['ArrayBuffer', 'SharedArrayBuffer'], arrayBuffer);
    }
    this.#transfers.set(arrayBuffer, id >>> 0);
  }

  writeUint32(value) {
    this.#varint(value >>> 0);
  }

  writeUint64(hi, lo) {
    this.#varint((BigInt(hi >>> 0) << 32n) | BigInt(lo >>> 0));
  }

  writeDouble(value) {
    this.#double(Number(value));
  }

  writeRawBytes(source) {
    if (!isView(source)) {
      throw new ERR_INVALID_ARG_TYPE('source', ['Buffer', 'TypedArray', 'DataView'], source);
    }
    this.#bytes(new Uint8Array(source.buffer, source.byteOffset, source.byteLength));
  }

  _setTreatArrayBufferViewsAsHostObjects(value) {
    this.#viewsAsHostObjects = Boolean(value);
  }

  _writeHostObject(object) {
    throw this.#cloneError(object);
  }
}

function varintSize(n) {
  let size = 1;
  while (n >= 128) {
    n = Math.floor(n / 128);
    size++;
  }
  return size;
}

// The array index a key names (0 to 2^32 - 2), or -1.
function arrayIndex(k) {
  if (typeof k !== 'string' || k.length === 0 || k.length > 10) return -1;
  if (k.length > 1 && k[0] === '0') return -1;
  for (let i = 0; i < k.length; i++) {
    const c = k.charCodeAt(i);
    if (c < 0x30 || c > 0x39) return -1;
  }
  const n = Number(k);
  return n <= 0xFFFFFFFE ? n : -1;
}

function deserializeError() {
  return new Error('Unable to deserialize cloned data.');
}

const utf8 = new TextDecoder();

class Deserializer {
  #buf;
  #pos = 0;
  #version = 0;
  #objects = [];
  #transfers = new Map();

  constructor(buffer) {
    if (!isView(buffer)) {
      throw new ERR_INVALID_ARG_TYPE('buffer', ['Buffer', 'TypedArray', 'DataView'], buffer);
    }
    this.#buf = new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.byteLength);
    this.buffer = buffer;
  }

  #byte() {
    if (this.#pos >= this.#buf.length) throw deserializeError();
    return this.#buf[this.#pos++];
  }

  #varint() {
    let n = 0;
    let scale = 1;
    for (;;) {
      const b = this.#byte();
      n += (b & 0x7F) * scale;
      scale *= 128;
      if (!(b & 0x80)) return n;
    }
  }

  #varintBig() {
    let n = 0n;
    let shift = 0n;
    for (;;) {
      const b = this.#byte();
      n |= BigInt(b & 0x7F) << shift;
      shift += 7n;
      if (!(b & 0x80)) return n;
    }
  }

  #zigzag() {
    const n = this.#varint();
    return (n % 2 === 0) ? n / 2 : -(n + 1) / 2;
  }

  #double() {
    if (this.#pos + 8 > this.#buf.length) throw deserializeError();
    f64bytes.set(this.#buf.subarray(this.#pos, this.#pos + 8));
    this.#pos += 8;
    return f64[0];
  }

  #raw(n) {
    if (this.#pos + n > this.#buf.length) throw deserializeError();
    const out = this.#buf.subarray(this.#pos, this.#pos + n);
    this.#pos += n;
    return out;
  }

  #tag() {
    let t;
    do t = this.#byte(); while (t === T.padding);
    return t;
  }

  #peekTag() {
    let p = this.#pos;
    while (p < this.#buf.length && this.#buf[p] === T.padding) p++;
    return p < this.#buf.length ? this.#buf[p] : -1;
  }

  #stringOf(tag) {
    const n = this.#varint();
    const bytes = this.#raw(n);
    if (tag === T.oneByteString) {
      let s = '';
      for (let i = 0; i < bytes.length; i += 4096) s += String.fromCharCode.apply(null, bytes.subarray(i, i + 4096));
      return s;
    }
    if (tag === T.utf8String) return utf8.decode(bytes);
    if (n & 1) throw deserializeError();
    let s = '';
    for (let i = 0; i < n; i += 2) s += String.fromCharCode(bytes[i] | (bytes[i + 1] << 8));
    return s;
  }

  #string() {
    const tag = this.#tag();
    if (tag !== T.oneByteString && tag !== T.twoByteString && tag !== T.utf8String) throw deserializeError();
    return this.#stringOf(tag);
  }

  #bigintContents() {
    const bitfield = this.#varint();
    const neg = bitfield & 1;
    const bytes = this.#raw(Math.floor(bitfield / 2));
    let n = 0n;
    for (let i = bytes.length - 1; i >= 0; i--) n = (n << 8n) | BigInt(bytes[i]);
    return neg ? -n : n;
  }

  #add(id, v) {
    this.#objects[id] = v;
    return v;
  }

  #value() {
    let v = this.#object(this.#tag());
    // A view reads the buffer before it.
    const cls = internal.classOf(v);
    if ((cls === 'ArrayBuffer' || cls === 'SharedArrayBuffer') && this.#peekTag() === T.arrayBufferView) {
      this.#tag();
      v = this.#view(v);
    }
    return v;
  }

  #properties(target, endTag) {
    let n = 0;
    for (;;) {
      if (this.#peekTag() === endTag) {
        this.#tag();
        return n;
      }
      const k = this.#value();
      if (typeof k !== 'string' && typeof k !== 'number') throw deserializeError();
      target[k] = this.#value();
      n++;
    }
  }

  #object(tag) {
    switch (tag) {
      case T.undefined: return undefined;
      case T.null: return null;
      case T.true: return true;
      case T.false: return false;
      case T.int32: return this.#zigzag();
      case T.uint32: return this.#varint();
      case T.double: return this.#double();
      case T.bigint: return this.#bigintContents();
      case T.oneByteString: case T.twoByteString: case T.utf8String: return this.#stringOf(tag);
      case T.objectReference: {
        const id = this.#varint();
        if (!(id in this.#objects)) throw deserializeError();
        return this.#objects[id];
      }
      case T.beginJSObject: {
        const id = this.#objects.length;
        const o = this.#add(id, {});
        const n = this.#properties(o, T.endJSObject);
        if (this.#varint() !== n) throw deserializeError();
        return o;
      }
      case T.beginDenseJSArray: {
        const length = this.#varint();
        const id = this.#objects.length;
        const a = this.#add(id, new Array(length));
        for (let i = 0; i < length; i++) {
          if (this.#peekTag() === T.theHole) {
            this.#tag();
            continue;
          }
          a[i] = this.#value();
        }
        const n = this.#properties(a, T.endDenseJSArray);
        if (this.#varint() !== n || this.#varint() !== length) throw deserializeError();
        return a;
      }
      case T.beginSparseJSArray: {
        const length = this.#varint();
        const id = this.#objects.length;
        const a = this.#add(id, new Array(length));
        const n = this.#properties(a, T.endSparseJSArray);
        if (this.#varint() !== n || this.#varint() !== length) throw deserializeError();
        return a;
      }
      case T.date: return this.#add(this.#objects.length, new Date(this.#double()));
      case T.trueObject: return this.#add(this.#objects.length, Object(true));
      case T.falseObject: return this.#add(this.#objects.length, Object(false));
      case T.numberObject: return this.#add(this.#objects.length, Object(this.#double()));
      case T.bigintObject: return this.#add(this.#objects.length, Object(this.#bigintContents()));
      case T.stringObject: {
        const id = this.#objects.length;
        this.#objects.length++;
        return this.#add(id, Object(this.#string()));
      }
      case T.regexp: {
        const id = this.#objects.length;
        this.#objects.length++;
        const source = this.#string();
        const bits = this.#varint();
        let flags = '';
        for (const ch of 'dgimsuvy') if (bits & regexpFlags[ch]) flags += ch;
        try {
          return this.#add(id, new RegExp(source, flags));
        } catch {
          throw deserializeError();
        }
      }
      case T.beginJSMap: {
        const id = this.#objects.length;
        const m = this.#add(id, new Map());
        let n = 0;
        while (this.#peekTag() !== T.endJSMap) {
          const k = this.#value();
          m.set(k, this.#value());
          n += 2;
        }
        this.#tag();
        if (this.#varint() !== n) throw deserializeError();
        return m;
      }
      case T.beginJSSet: {
        const id = this.#objects.length;
        const s = this.#add(id, new Set());
        let n = 0;
        while (this.#peekTag() !== T.endJSSet) {
          s.add(this.#value());
          n++;
        }
        this.#tag();
        if (this.#varint() !== n) throw deserializeError();
        return s;
      }
      case T.arrayBuffer: {
        const n = this.#varint();
        const ab = new ArrayBuffer(n);
        new Uint8Array(ab).set(this.#raw(n));
        return this.#add(this.#objects.length, ab);
      }
      case T.resizableArrayBuffer: {
        const n = this.#varint();
        const max = this.#varint();
        if (n > max) throw deserializeError();
        const ab = new ArrayBuffer(n, { maxByteLength: max });
        new Uint8Array(ab).set(this.#raw(n));
        return this.#add(this.#objects.length, ab);
      }
      case T.arrayBufferTransfer: {
        const id = this.#varint();
        if (!this.#transfers.has(id)) throw deserializeError();
        return this.#add(this.#objects.length, this.#transfers.get(id));
      }
      case T.sharedArrayBuffer: {
        // Node's Deserializer has no SharedArrayBuffers (its delegate gives
        // none); a Worker's messages (kHostObject) have them
        const id = this.#varint();
        if (this[kHostObject] === undefined || !this.#transfers.has(id)) throw deserializeError();
        return this.#add(this.#objects.length, this.#transfers.get(id));
      }
      case T.error: return this.#error();
      case T.hostObject: {
        const id = this.#objects.length;
        this.#objects.length++;
        if (typeof this._readHostObject !== 'function') throw deserializeError();
        const o = this._readHostObject();
        if (o === null || typeof o !== 'object') throw deserializeError();
        return this.#add(id, o);
      }
      default: throw deserializeError();
    }
  }

  #view(buffer) {
    const tag = this.#byte();
    const byteOffset = this.#varint();
    const byteLength = this.#varint();
    if (this.#version >= 14) this.#varint();   // flags
    const name = viewByTag.get(tag);
    if (name === undefined || byteOffset + byteLength > buffer.byteLength) throw deserializeError();
    const C = globalThis[name];
    if (typeof C !== 'function') throw deserializeError();
    if (name === 'DataView') return this.#add(this.#objects.length, new DataView(buffer, byteOffset, byteLength));
    if (byteOffset % C.BYTES_PER_ELEMENT || byteLength % C.BYTES_PER_ELEMENT) throw deserializeError();
    return this.#add(this.#objects.length, new C(buffer, byteOffset, byteLength / C.BYTES_PER_ELEMENT));
  }

  #error() {
    const id = this.#objects.length;
    this.#objects.length++;
    let name = 'Error';
    let message;
    let stack;
    let cause;
    let hasCause = false;
    for (;;) {
      const t = this.#varint();
      if (errorByTag.has(t)) name = errorByTag.get(t);
      else if (t === kErrMessage) message = this.#string();
      else if (t === kErrStack) stack = this.#string();
      else if (t === kErrCause) {
        cause = this.#value();
        hasCause = true;
      } else if (t === kErrEnd) break;
      else throw deserializeError();
    }
    const C = globalThis[name];
    const e = hasCause ? new C(message, { cause }) : new C(message);
    if (message === undefined) delete e.message;
    Object.defineProperty(e, 'stack', { value: stack, writable: true, enumerable: false, configurable: true });
    return this.#add(id, e);
  }

  readHeader() {
    if (this.#peekTag() === T.version) {
      this.#tag();
      this.#version = this.#varint();
      if (this.#version > kLatestVersion) {
        throw new Error('Unable to deserialize cloned data due to invalid or unsupported version.');
      }
    }
    return true;
  }

  readValue() {
    // Nothing at all: V8 takes it for its oldest format, and refuses it.
    if (this.#version === 0 && this.#pos >= this.#buf.length) {
      throw new Error('Unable to deserialize cloned data due to invalid or unsupported version.');
    }
    return this.#value();
  }

  getWireFormatVersion() {
    return this.#version;
  }

  transferArrayBuffer(id, arrayBuffer) {
    if (internal.classOf(arrayBuffer) !== 'ArrayBuffer' && internal.classOf(arrayBuffer) !== 'SharedArrayBuffer') {
      throw new ERR_INVALID_ARG_TYPE('arrayBuffer', ['ArrayBuffer', 'SharedArrayBuffer'], arrayBuffer);
    }
    this.#transfers.set(id >>> 0, arrayBuffer);
  }

  readUint32() {
    return this.#varint() >>> 0;
  }

  readUint64() {
    const n = this.#varintBig();
    return [Number((n >> 32n) & 0xFFFFFFFFn), Number(n & 0xFFFFFFFFn)];
  }

  readDouble() {
    return this.#double();
  }

  _readRawBytes(length) {
    const offset = this.#pos;
    this.#raw(length);
    return offset;
  }
}

// ── internalBinding('v8'): the heap as this runtime counts it ──

const kLimit = 256 * 1024 * 1024;
const kHeapSpaces = ['read_only_space', 'new_space', 'old_space', 'code_space', 'shared_space', 'trusted_space',
  'new_large_object_space', 'large_object_space', 'code_large_object_space', 'shared_large_object_space',
  'trusted_large_object_space'];
const heapStatisticsBuffer = new Float64Array(14);
const heapSpaceStatisticsBuffer = new Float64Array(4);
const heapCodeStatisticsBuffer = new Float64Array(4);
let peak = 0;

function used() {
  const n = nx.sysinfo().rss || 0;
  if (n > peak) peak = n;
  return n;
}

const v8 = {
  // V8's tag changes with its version and flags; this one with QuickJS's.
  cachedDataVersionTag() {
    let h = 0x811C9DC5;
    for (const ch of `quickjs-${nx.sysinfo().quickjs}`) h = Math.imul(h ^ ch.charCodeAt(0), 16777619) >>> 0;
    return h;
  },
  setFlagsFromString() {},
  isStringOneByteRepresentation(s) {
    for (let i = 0; i < s.length; i++) if (s.charCodeAt(i) > 0xFF) return false;
    return true;
  },
  updateHeapStatisticsBuffer() {
    const u = used();
    const total = Math.ceil(u / 262144) * 262144;
    const b = heapStatisticsBuffer;
    b[0] = total;              // total_heap_size
    b[1] = 0;                  // total_heap_size_executable
    b[2] = total;              // total_physical_size
    b[3] = kLimit - u;         // total_available_size
    b[4] = u;                  // used_heap_size
    b[5] = kLimit;             // heap_size_limit
    b[6] = u;                  // malloced_memory
    b[7] = peak;               // peak_malloced_memory
    b[8] = 0;                  // does_zap_garbage
    b[9] = 1;                  // number_of_native_contexts
    b[10] = 0;                 // number_of_detached_contexts
    b[11] = 0;                 // total_global_handles_size
    b[12] = 0;                 // used_global_handles_size
    b[13] = 0;                 // external_memory
  },
  updateHeapSpaceStatisticsBuffer(i) {
    const b = heapSpaceStatisticsBuffer;
    if (kHeapSpaces[i] === 'old_space') {
      const u = used();
      b[0] = Math.ceil(u / 262144) * 262144;
      b[1] = u;
      b[2] = kLimit - u;
      b[3] = b[0];
    } else {
      b.fill(0);
    }
  },
  updateHeapCodeStatisticsBuffer() {
    heapCodeStatisticsBuffer.fill(0);
  },
  setHeapSnapshotNearHeapLimit() {},
  kTotalHeapSizeIndex: 0,
  kTotalHeapSizeExecutableIndex: 1,
  kTotalPhysicalSizeIndex: 2,
  kTotalAvailableSize: 3,
  kUsedHeapSizeIndex: 4,
  kHeapSizeLimitIndex: 5,
  kMallocedMemoryIndex: 6,
  kPeakMallocedMemoryIndex: 7,
  kDoesZapGarbageIndex: 8,
  kNumberOfNativeContextsIndex: 9,
  kNumberOfDetachedContextsIndex: 10,
  kTotalGlobalHandlesSizeIndex: 11,
  kUsedGlobalHandlesSizeIndex: 12,
  kExternalMemoryIndex: 13,
  kHeapSpaces,
  kSpaceSizeIndex: 0,
  kSpaceUsedSizeIndex: 1,
  kSpaceAvailableSizeIndex: 2,
  kPhysicalSpaceSizeIndex: 3,
  kCodeAndMetadataSizeIndex: 0,
  kBytecodeAndMetadataSizeIndex: 1,
  kExternalScriptSourceSizeIndex: 2,
  kCPUProfilerMetaDataSizeIndex: 3,
  heapStatisticsBuffer,
  heapCodeStatisticsBuffer,
  heapSpaceStatisticsBuffer,
  detailLevel: { DETAILED: 0, BRIEF: 1 },
  // No C++ heap (cppgc) here: V8's report with nothing in it.
  getCppHeapStatistics(level) {
    const spaces = ['NormalPageSpace0', 'NormalPageSpace1', 'NormalPageSpace2', 'NormalPageSpace3', 'LargePageSpace'];
    const empty = () => ({ __proto__: null, committed_size_bytes: 0, resident_size_bytes: 0, used_size_bytes: 0 });
    return {
      __proto__: null,
      ...empty(),
      space_statistics: level === 0 ? spaces.map((name) => ({
        __proto__: null, name, ...empty(), page_stats: [], free_list_stats: { __proto__: null },
      })) : [],
      type_names: [],
    };
  },
  GCProfiler: class GCProfiler {
    #start = 0;
    start() { this.#start = Date.now(); }
    stop() {
      return JSON.stringify({ version: 1, startTime: this.#start, statistics: [], endTime: Date.now() });
    }
  },
};

function noInspector(what) {
  return new ERR_FEATURE_UNAVAILABLE_ON_PLATFORM(`${what} (it needs V8's inspector, which this node has not)`);
}

const heap_utils = {
  triggerHeapSnapshot() { throw noInspector('v8.writeHeapSnapshot'); },
  createHeapSnapshotStream() { throw noInspector('v8.getHeapSnapshot'); },
};

const heapUtils = {
  HeapSnapshotStream: class HeapSnapshotStream {},
  getHeapSnapshotOptions(options = {}) {
    if (options === null || typeof options !== 'object') throw new ERR_INVALID_ARG_TYPE('options', 'Object', options);
    return new Uint8Array([Number(Boolean(options.exposeInternals)), Number(Boolean(options.exposeNumericValues))]);
  },
  queryObjects() { throw noInspector('v8.queryObjects'); },
};

// V8's promise hooks see each promise QuickJS makes; this node cannot, so
// the hooks are kept and never called.
const promiseHooks = {
  createHook() { return function stop() {}; },
  onInit() { return function stop() {}; },
  onBefore() { return function stop() {}; },
  onAfter() { return function stop() {}; },
  onSettled() { return function stop() {}; },
};

module.exports = {
  serdes: { Serializer, Deserializer },
  kHostObject,
  v8,
  heap_utils,
  heapUtils,
  promiseHooks,
};
