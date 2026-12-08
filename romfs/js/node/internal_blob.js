// Blob and File (the WHATWG File API), as Node's lib/internal/blob.js and
// file.js show them, their bytes held in memory.
'use strict';

const { Buffer } = require('buffer');
const { inspect } = require('internal/util/inspect');
const {
  codes: { ERR_INVALID_ARG_TYPE, ERR_INVALID_ARG_VALUE, ERR_INVALID_THIS, ERR_MISSING_ARGS },
} = require('internal/errors');

const kBytes = Symbol('kHandle');
const kType = Symbol('kType');
const kInspect = Symbol.for('nodejs.util.inspect.custom');

function isBlob(object) {
  return object != null && object[kBytes] !== undefined;
}

function normalizeType(type) {
  type = `${type}`;
  return /^[\x20-\x7e]*$/.test(type) ? type.toLowerCase() : '';
}

function toBytes(part, endings) {
  if (isBlob(part)) return part[kBytes];
  if (part instanceof ArrayBuffer || (typeof SharedArrayBuffer === 'function' && part instanceof SharedArrayBuffer)) {
    return new Uint8Array(part.slice(0));
  }
  if (ArrayBuffer.isView(part)) return new Uint8Array(part.buffer.slice(part.byteOffset, part.byteOffset + part.byteLength));
  let s = `${part}`;
  if (endings === 'native') s = s.replace(/\r?\n/g, '\n');
  return new Uint8Array(Buffer.from(s, 'utf8'));
}

class Blob {
  constructor(sources = [], options) {
    if (sources === null || typeof sources[Symbol.iterator] !== 'function' || typeof sources === 'string') {
      throw new ERR_INVALID_ARG_TYPE('sources', 'a sequence', sources);
    }
    if (options !== undefined && options !== null && typeof options !== 'object' && typeof options !== 'function') {
      throw new ERR_INVALID_ARG_TYPE('options', 'Object', options);
    }
    const { endings = 'transparent', type = '' } = options || {};
    const end = `${endings}`;
    if (end !== 'transparent' && end !== 'native') throw new ERR_INVALID_ARG_VALUE('options.endings', endings);
    const parts = [];
    let size = 0;
    for (const p of sources) {
      const b = toBytes(p, end);
      parts.push(b);
      size += b.length;
    }
    const all = new Uint8Array(size);
    let off = 0;
    for (const b of parts) {
      all.set(b, off);
      off += b.length;
    }
    this[kBytes] = all;
    this[kType] = normalizeType(type);
  }

  get size() {
    if (!isBlob(this)) throw new ERR_INVALID_THIS('Blob');
    return this[kBytes].length;
  }

  get type() {
    if (!isBlob(this)) throw new ERR_INVALID_THIS('Blob');
    return this[kType];
  }

  slice(start = 0, end = this[kBytes].length, contentType = '') {
    if (!isBlob(this)) throw new ERR_INVALID_THIS('Blob');
    const size = this[kBytes].length;
    start = Math.trunc(+start) || 0;
    end = Math.trunc(+end) || 0;
    if (start < 0) start = Math.max(size + start, 0);
    else start = Math.min(start, size);
    if (end < 0) end = Math.max(size + end, 0);
    else end = Math.min(end, size);
    const b = new Blob();
    b[kBytes] = this[kBytes].slice(start, Math.max(start, end));
    b[kType] = normalizeType(contentType);
    return b;
  }

  arrayBuffer() {
    if (!isBlob(this)) return Promise.reject(new ERR_INVALID_THIS('Blob'));
    return Promise.resolve(this[kBytes].slice().buffer);
  }

  bytes() {
    if (!isBlob(this)) throw new ERR_INVALID_THIS('Blob');
    return this.arrayBuffer().then((buffer) => new Uint8Array(buffer));
  }

  text() {
    if (!isBlob(this)) throw new ERR_INVALID_THIS('Blob');
    return this.arrayBuffer().then((buffer) => new TextDecoder().decode(buffer));
  }

  stream() {
    if (!isBlob(this)) throw new ERR_INVALID_THIS('Blob');
    const bytes = this[kBytes];
    const { ReadableStream } = require('stream/web');
    let pos = 0;
    return new ReadableStream({
      type: 'bytes',
      pull(c) {
        if (pos >= bytes.length) {
          c.close();
          return;
        }
        const chunk = bytes.slice(pos, pos + 65536);
        pos += chunk.length;
        c.enqueue(chunk);
      },
    });
  }

  [kInspect](depth, options) {
    if (depth < 0) return this;
    const opts = { ...options, depth: options.depth == null ? null : options.depth - 1 };
    return `Blob ${inspect({ size: this.size, type: this.type }, opts)}`;
  }
}
Object.defineProperty(Blob.prototype, Symbol.toStringTag, { value: 'Blob', configurable: true });
for (const k of ['size', 'type', 'slice', 'stream', 'text', 'arrayBuffer', 'bytes']) {
  Object.defineProperty(Blob.prototype, k, { enumerable: true });
}

class File extends Blob {
  #name;
  #lastModified;
  constructor(fileBits, fileName, options = {}) {
    if (arguments.length < 2) throw new ERR_MISSING_ARGS('fileBits', 'fileName');
    super(fileBits, options);
    let { lastModified } = options ?? {};
    if (lastModified !== undefined) {
      lastModified = +lastModified;
      if (Number.isNaN(lastModified)) lastModified = 0;
    } else {
      lastModified = Date.now();
    }
    this.#name = `${fileName}`;
    this.#lastModified = lastModified;
  }
  get name() { return this.#name; }
  get lastModified() { return this.#lastModified; }
  [kInspect](depth, options) {
    if (depth < 0) return this;
    const opts = { ...options, depth: options.depth == null ? null : options.depth - 1 };
    return `File ${inspect({ size: this.size, type: this.type, name: this.#name, lastModified: this.#lastModified }, opts)}`;
  }
}
Object.defineProperty(File.prototype, Symbol.toStringTag, { value: 'File', configurable: true });
for (const k of ['name', 'lastModified']) Object.defineProperty(File.prototype, k, { enumerable: true });

// Blob URLs (URL.createObjectURL) live as long as the process.
const blobUrls = new Map();
function createObjectURL(blob) {
  if (!isBlob(blob)) throw new ERR_INVALID_ARG_TYPE('obj', 'Blob', blob);
  const id = require('crypto').randomUUID();
  blobUrls.set(id, blob);
  return `blob:nodedata:${id}`;
}
function revokeObjectURL(url) {
  const m = /^blob:nodedata:(.*)$/.exec(`${url}`);
  if (m) blobUrls.delete(m[1]);
}
function resolveObjectURL(url) {
  const m = /^blob:nodedata:([^#?]*)/.exec(`${url}`);
  return m ? blobUrls.get(m[1]) : undefined;
}

module.exports = { Blob, File, isBlob, createObjectURL, revokeObjectURL, resolveObjectURL, kHandle: kBytes };
