// node:fs/promises: fs's calls as promises, done from the event loop, and
// FileHandle.
'use strict';

const fs = require('fs');
const { Buffer } = require('buffer');
const EventEmitter = require('events');
const { inspect } = require('internal/util/inspect');
const { codes: { ERR_INVALID_ARG_TYPE, ERR_INVALID_STATE } } = require('internal/errors');
const f = fs._internal;
const kInspect = Symbol.for('nodejs.util.inspect.custom');

// Runs a synchronous call from the event loop: its result or its error.
function laterTurns(turns, fn, ...args) {
  return new Promise((resolve, reject) => {
    internal.ref();
    f.defer(() => {
      internal.unref();
      try {
        resolve(fn(...args));
      } catch (e) {
        reject(e);
      }
    }, turns);
  });
}
function later(fn, ...args) {
  return laterTurns(1, fn, ...args);
}
function checkSignal(options) {
  const signal = options && typeof options === 'object' ? options.signal : undefined;
  if (signal?.aborted) {
    const { AbortError } = require('internal/errors');
    throw new AbortError(undefined, { cause: signal.reason });
  }
}

const kFd = Symbol('kFd');
const kClosePromise = Symbol('kClosePromise');
class FileHandle extends EventEmitter {
  constructor(fd) {
    super();
    this[kFd] = fd;
    this[kClosePromise] = null;
  }
  get fd() { return this[kFd]; }
  getAsyncId() { return this[kFd]; }
  appendFile(data, options) { return later(() => fs.appendFileSync(this.#fdOrThrow('appendFile'), data, options)); }
  chmod() { return later(() => { this.#fdOrThrow('fchmod'); }); }
  chown() { return later(() => { this.#fdOrThrow('fchown'); }); }
  datasync() { return later(() => { this.#fdOrThrow('fdatasync'); }); }
  sync() { return later(() => { this.#fdOrThrow('fsync'); }); }
  read(buffer, offset, length, position) {
    return later(() => {
      const fd = this.#fdOrThrow('read');
      if (buffer === undefined || buffer === null || (!ArrayBuffer.isView(buffer) && typeof buffer === 'object')) {
        const o = buffer ?? {};
        buffer = o.buffer ?? Buffer.alloc(16384);
        offset = o.offset ?? 0;
        length = o.length ?? buffer.byteLength - offset;
        position = o.position ?? null;
      } else if (offset !== null && typeof offset === 'object') {
        ({ offset = 0, length = buffer.byteLength - offset, position = null } = offset);
      }
      offset ??= 0;
      length ??= buffer.byteLength - offset;
      const bytesRead = length === 0 ? 0 : f.readSync(fd, buffer, offset, length, position ?? null);
      return { bytesRead, buffer };
    });
  }
  readv(buffers, position) {
    return later(() => ({ bytesRead: fs.readvSync(this.#fdOrThrow('read'), buffers, position), buffers }));
  }
  readFile(options) {
    return later(() => {
      const fd = this.#fdOrThrow('read');
      return fs.readFileSync(fd, options);
    });
  }
  readLines(options) {
    return require('readline').createInterface({ input: this.createReadStream(options), crlfDelay: Infinity });
  }
  stat(options) { return later(() => fs.fstatSync(this.#fdOrThrow('fstat'), options)); }
  truncate(len = 0) { return later(() => fs.ftruncateSync(this.#fdOrThrow('ftruncate'), len)); }
  utimes(atime, mtime) { return later(() => fs.futimesSync(this.#fdOrThrow('futime'), atime, mtime)); }
  write(buffer, offsetOrOptions, length, position) {
    return later(() => {
      const fd = this.#fdOrThrow('write');
      const bytesWritten = typeof buffer === 'string'
        ? f.writeSync(fd, buffer, offsetOrOptions, length)
        : f.writeSync(fd, buffer, offsetOrOptions, length, position);
      return { bytesWritten, buffer };
    });
  }
  writev(buffers, position) {
    return later(() => ({ bytesWritten: fs.writevSync(this.#fdOrThrow('write'), buffers, position), buffers }));
  }
  writeFile(data, options) {
    return later(() => fs.writeFileSync(this.#fdOrThrow('write'), data, options));
  }
  close() {
    if (this[kFd] === -1) return Promise.resolve();
    if (this[kClosePromise]) return this[kClosePromise];
    const fd = this[kFd];
    this[kClosePromise] = later(() => {
      f.closeSync(fd);
      this[kFd] = -1;
      this.emit('close');
    }).finally(() => { this[kClosePromise] = null; });
    return this[kClosePromise];
  }
  async [Symbol.asyncDispose]() { return this.close(); }
  createReadStream(options = undefined) {
    return new f.ReadStream(undefined, { ...options, fd: this });
  }
  createWriteStream(options = undefined) {
    return new f.WriteStream(undefined, { ...options, fd: this });
  }
  readableWebStream(options = {}) {
    const { ReadableStream } = require('stream/web');
    const fd = this.#fdOrThrow('read');
    void options;
    return new ReadableStream({
      type: 'bytes',
      pull: (c) => {
        const b = Buffer.alloc(65536);
        const n = f.readSync(fd, b, 0, b.length, null);
        if (n === 0) {
          c.close();
          c.byobRequest?.respond(0);
        } else c.enqueue(new Uint8Array(b.buffer, b.byteOffset, n));
      },
    });
  }
  #fdOrThrow(syscall) {
    if (this[kFd] === -1) throw f.uvError('EBADF', syscall);
    return this[kFd];
  }
  [kInspect](depth, options) {
    if (depth < 0) return this;
    return `FileHandle ${inspect({ fd: this[kFd], ...Object.fromEntries(Object.entries(this)) }, options)}`;
  }
}

function open(path, flags, mode) {
  return later(() => new FileHandle(f.openSync(path, flags, mode)));
}

async function readFile(path, options) {
  checkSignal(options);
  if (path instanceof FileHandle) return path.readFile(options);
  return laterTurns(4, f.readFileSync, path, options);
}
async function writeFile(path, data, options) {
  checkSignal(options);
  if (data != null && typeof data === 'object' && !ArrayBuffer.isView(data) &&
      (typeof data[Symbol.asyncIterator] === 'function' || typeof data[Symbol.iterator] === 'function')) {
    const chunks = [];
    for await (const c of data) chunks.push(typeof c === 'string' ? Buffer.from(c, options?.encoding || 'utf8') : c);
    data = Buffer.concat(chunks);
  } else if (typeof data !== 'string' && !ArrayBuffer.isView(data)) {
    throw new ERR_INVALID_ARG_TYPE('data', ['string', 'Buffer', 'TypedArray', 'DataView', 'AsyncIterable', 'Iterable', 'Stream'], data);
  }
  if (path instanceof FileHandle) return path.writeFile(data, options);
  return laterTurns(3, f.writeFileSync, path, data, options);
}
async function appendFile(path, data, options) {
  if (path instanceof FileHandle) return path.appendFile(data, options);
  return laterTurns(3, f.appendFileSync, path, data, options);
}

async function* watch(filename, options = {}) {
  const w = f.watch(filename, options);
  const queue = [];
  let wake = null;
  w.on('change', (eventType, name) => {
    queue.push({ eventType, filename: name });
    if (wake) wake();
  });
  if (options.signal) options.signal.addEventListener('abort', () => w.close(), { once: true });
  let closed = false;
  w.on('close', () => {
    closed = true;
    if (wake) wake();
  });
  try {
    while (!closed) {
      if (!queue.length) await new Promise((r) => (wake = r));
      wake = null;
      while (queue.length) yield queue.shift();
    }
  } finally {
    w.close();
  }
}

async function* globIterator(pattern, options) {
  for (const x of f.globSync(pattern, options)) yield x;
}

internal.fsPromisesFileHandle = FileHandle;   // for internal/fs/promises

module.exports = {
  access: (p, mode) => later(f.accessSync, p, mode),
  copyFile: (src, dest, mode) => later(f.copyFileSync, src, dest, mode),
  cp: (src, dest, options) => later(f.cpSync, src, dest, options),
  glob: (pattern, options) => globIterator(pattern, options),
  open,
  opendir: (p, options) => later(f.opendirSync, p, options),
  rename: (a, b) => later(f.renameSync, a, b),
  truncate: (p, len) => later(f.truncateSync, p, len),
  rm: (p, options) => later(f.rmSync, p, options),
  rmdir: (p, options) => later(f.rmdirSync, p, options),
  mkdir: (p, options) => later(f.mkdirSync, p, options),
  readdir: (p, options) => later(f.readdirSync, p, options),
  readlink: (p, options) => later(f.readlinkSync, p, options),
  symlink: (t, p, type) => later(f.symlinkSync, t, p, type),
  lstat: (p, options) => later(f.lstatSync, p, options),
  stat: (p, options) => later(f.statSync, p, options),
  statfs: (p, options) => later(f.statfsSync, p, options),
  link: (a, b) => later(f.linkSync, a, b),
  unlink: (p) => later(f.unlinkSync, p),
  chmod: (p, mode) => later(f.chmodSync, p, mode),
  lchmod: (p, mode) => later(f.lchmodSync, p, mode),
  lchown: (p, uid, gid) => later(f.lchownSync, p, uid, gid),
  chown: (p, uid, gid) => later(f.chownSync, p, uid, gid),
  utimes: (p, a, m) => later(f.utimesSync, p, a, m),
  lutimes: (p, a, m) => later(f.utimesSync, p, a, m),
  realpath: (p, options) => later(f.realpathSync, p, options),
  mkdtemp: (prefix, options) => later(f.mkdtempSync, prefix, options),
  writeFile,
  appendFile,
  readFile,
  watch,
  constants: fs.constants,
};
void ERR_INVALID_STATE;
