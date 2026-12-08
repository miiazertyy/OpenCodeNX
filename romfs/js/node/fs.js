// node:fs on the console's file system (the shell's natives). The
// synchronous calls do the work; the callback and promise forms do it from
// the event loop, as Node's thread pool would, with the same results,
// errors and messages.
'use strict';

const { Buffer } = require('buffer');
const pathModule = require('path');
const { Readable, Writable } = require('stream');
const {
  codes: {
    ERR_INVALID_ARG_TYPE, ERR_INVALID_ARG_VALUE, ERR_OUT_OF_RANGE, ERR_FS_EISDIR, ERR_FS_CP_EINVAL,
    ERR_METHOD_NOT_IMPLEMENTED, ERR_DIR_CLOSED, ERR_INVALID_STATE,
  },
} = require('internal/errors');
const { validateFunction, validateInteger, validateBoolean, validateObject, validateAbortSignal } = require('internal/validators');
const { kEmptyObject, promisify } = require('internal/util');

const nx = internal.nx;
const kType = Symbol('type');
const kStats = Symbol('stats');

// ── Errors ──

const uvErrors = {
  ENOENT: [-2, 'no such file or directory'], EEXIST: [-17, 'file already exists'], ENOTDIR: [-20, 'not a directory'],
  EISDIR: [-21, 'illegal operation on a directory'], ENOTEMPTY: [-39, 'directory not empty'], EBADF: [-9, 'bad file descriptor'],
  EACCES: [-13, 'permission denied'], EPERM: [-1, 'operation not permitted'], EINVAL: [-22, 'invalid argument'],
  ENOSYS: [-38, 'function not implemented'], ELOOP: [-40, 'too many symbolic links encountered'],
};
function uvError(code, syscall, path, dest) {
  const [errno, desc] = uvErrors[code];
  let msg = `${code}: ${desc}, ${syscall}`;
  if (path !== undefined) msg += ` '${path}'`;
  if (dest !== undefined) msg += ` -> '${dest}'`;
  const err = new Error(msg);
  err.errno = errno;
  err.code = code;
  err.syscall = syscall;
  if (path !== undefined) err.path = path;
  if (dest !== undefined) err.dest = dest;
  return err;
}

function nodeError(e) {
  if (e && typeof e === 'object' && e.__nxSysError) {
    if (e.code === 'ERR_FS_EISDIR') {
      const path = e.message.replace(/^.*\(is a directory\) /, '');
      return new ERR_FS_EISDIR({ code: 'EISDIR', message: 'is a directory', path, syscall: 'rm', errno: 21 });
    }
    return internal.sysError(e);
  }
  return e;
}
function sys(fn, ...args) {
  try {
    return fn(...args);
  } catch (e) {
    throw nodeError(e);
  }
}

// ── Arguments ──

function toPathIfFileURL(p) {
  if (p != null && typeof p === 'object' && p.href !== undefined && p.protocol !== undefined) {
    return require('url').fileURLToPath(p);
  }
  return p;
}

function getValidatedPath(p, name = 'path') {
  p = toPathIfFileURL(p);
  if (typeof p !== 'string' && !(p instanceof Uint8Array)) {
    throw new ERR_INVALID_ARG_TYPE(name, ['string', 'Buffer', 'URL'], p);
  }
  const s = typeof p === 'string' ? p : Buffer.from(p).toString();
  if (s.includes('\u0000')) {
    throw new ERR_INVALID_ARG_VALUE(name, p, 'must be a string, Uint8Array, or URL without null bytes');
  }
  return s;
}

function getValidatedFd(fd, name = 'fd') {
  if (Object.is(fd, -0)) return 0;
  validateInteger(fd, name, 0, 2147483647);
  return fd;
}

function assertEncoding(encoding) {
  if (encoding && !Buffer.isEncoding(encoding)) {
    throw new ERR_INVALID_ARG_VALUE('encoding', encoding, 'is invalid encoding');
  }
}

function getOptions(options, defaults = kEmptyObject) {
  if (options == null || typeof options === 'function') return defaults;
  if (typeof options === 'string') {
    defaults = { ...defaults };
    defaults.encoding = options;
    options = defaults;
  } else if (typeof options !== 'object') {
    throw new ERR_INVALID_ARG_TYPE('options', ['string', 'Object'], options);
  }
  if (options.encoding !== 'buffer') assertEncoding(options.encoding);
  if (options.signal !== undefined) validateAbortSignal(options.signal, 'options.signal');
  return options;
}

const O = {
  O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2, O_CREAT: 64, O_EXCL: 128, O_NOCTTY: 256, O_TRUNC: 512, O_APPEND: 1024,
  O_DIRECTORY: 65536, O_NOATIME: 262144, O_NOFOLLOW: 131072, O_SYNC: 1052672, O_DSYNC: 4096, O_DIRECT: 16384, O_NONBLOCK: 2048,
};
const flagStrings = new Set(['r', 'rs', 'sr', 'r+', 'rs+', 'sr+', 'w', 'wx', 'xw', 'w+', 'wx+', 'xw+', 'a', 'ax', 'xa', 'as', 'sa', 'a+', 'ax+', 'xa+', 'as+', 'sa+']);
// A flag as fopen takes it ('r', 'w+', 'ax'...).
function flagString(flags, def = 'r') {
  if (flags === undefined || flags === null) return def;
  if (typeof flags === 'number') {
    const acc = flags & 3;
    const x = flags & O.O_EXCL ? 'x' : '';
    if (flags & O.O_APPEND) return (acc === 2 ? 'a+' : 'a') + x;
    if (flags & O.O_TRUNC || flags & O.O_CREAT) return (acc === 2 ? 'w+' : 'w') + x;
    return acc === 0 ? 'r' : 'r+';
  }
  if (typeof flags !== 'string' || !flagStrings.has(flags)) {
    throw new ERR_INVALID_ARG_VALUE('flags', flags);
  }
  return flags.replace(/s/g, '').split('').sort((a, b) => 'rwa+x'.indexOf(a) - 'rwa+x'.indexOf(b)).join('')
    .replace(/^([rwa])x\+$/, '$1x+').replace(/^([rwa])\+x$/, '$1x+');
}

function toData(data, encoding = 'utf8', name = 'data') {
  if (typeof data === 'string') return Buffer.from(data, encoding || 'utf8');
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  throw new ERR_INVALID_ARG_TYPE(name, ['string', 'Buffer', 'TypedArray', 'DataView'], data);
}

function encodeResult(buf, encoding) {
  if (!encoding || encoding === 'buffer') return buf;
  return buf.toString(encoding);
}
function encodeName(name, encoding) {
  if (encoding === 'buffer') return Buffer.from(name);
  if (!encoding || encoding === 'utf8' || encoding === 'utf-8') return name;
  return Buffer.from(name).toString(encoding);
}

// ── Stats, Dirent ──

const S_IFMT = 0o170000, S_IFREG = 0o100000, S_IFDIR = 0o040000, S_IFLNK = 0o120000, S_IFIFO = 0o010000,
  S_IFSOCK = 0o140000, S_IFBLK = 0o060000, S_IFCHR = 0o020000;

function msToDate(ms) { return new Date(Math.round(ms)); }

function StatsBase(dev, mode, nlink, uid, gid, rdev, blksize, ino, size, blocks) {
  this.dev = dev;
  this.mode = mode;
  this.nlink = nlink;
  this.uid = uid;
  this.gid = gid;
  this.rdev = rdev;
  this.blksize = blksize;
  this.ino = ino;
  this.size = size;
  this.blocks = blocks;
}
StatsBase.prototype.isDirectory = function () { return this._checkModeProperty(S_IFDIR); };
StatsBase.prototype.isFile = function () { return this._checkModeProperty(S_IFREG); };
StatsBase.prototype.isBlockDevice = function () { return this._checkModeProperty(S_IFBLK); };
StatsBase.prototype.isCharacterDevice = function () { return this._checkModeProperty(S_IFCHR); };
StatsBase.prototype.isSymbolicLink = function () { return this._checkModeProperty(S_IFLNK); };
StatsBase.prototype.isFIFO = function () { return this._checkModeProperty(S_IFIFO); };
StatsBase.prototype.isSocket = function () { return this._checkModeProperty(S_IFSOCK); };

function Stats(dev, mode, nlink, uid, gid, rdev, blksize, ino, size, blocks, atimeMs, mtimeMs, ctimeMs, birthtimeMs) {
  StatsBase.call(this, dev, mode, nlink, uid, gid, rdev, blksize, ino, size, blocks);
  this.atimeMs = atimeMs;
  this.mtimeMs = mtimeMs;
  this.ctimeMs = ctimeMs;
  this.birthtimeMs = birthtimeMs;
}
Object.setPrototypeOf(Stats.prototype, StatsBase.prototype);
Object.setPrototypeOf(Stats, StatsBase);
Stats.prototype._checkModeProperty = function (property) {
  return (this.mode & S_IFMT) === property;
};
for (const k of ['atime', 'mtime', 'ctime', 'birthtime']) {
  Object.defineProperty(Stats.prototype, k, {
    enumerable: true, configurable: true,
    get() {
      const v = msToDate(this[`${k}Ms`]);
      Object.defineProperty(this, k, { value: v, writable: true, enumerable: true, configurable: true });
      return v;
    },
    set(v) { Object.defineProperty(this, k, { value: v, writable: true, enumerable: true, configurable: true }); },
  });
}

function BigIntStats(dev, mode, nlink, uid, gid, rdev, blksize, ino, size, blocks, atimeNs, mtimeNs, ctimeNs, birthtimeNs) {
  StatsBase.call(this, dev, mode, nlink, uid, gid, rdev, blksize, ino, size, blocks);
  this.atimeMs = atimeNs / 1000000n;
  this.mtimeMs = mtimeNs / 1000000n;
  this.ctimeMs = ctimeNs / 1000000n;
  this.birthtimeMs = birthtimeNs / 1000000n;
  this.atimeNs = atimeNs;
  this.mtimeNs = mtimeNs;
  this.ctimeNs = ctimeNs;
  this.birthtimeNs = birthtimeNs;
}
Object.setPrototypeOf(BigIntStats.prototype, StatsBase.prototype);
BigIntStats.prototype._checkModeProperty = function (property) {
  return (this.mode & BigInt(S_IFMT)) === BigInt(property);
};
for (const k of ['atime', 'mtime', 'ctime', 'birthtime']) {
  Object.defineProperty(BigIntStats.prototype, k, {
    enumerable: true, configurable: true,
    get() { return msToDate(Number(this[`${k}Ms`])); },
  });
}

function makeStats(o, bigint) {
  if (bigint) {
    const B = (v) => BigInt(Math.floor(v));
    const ns = (ms) => BigInt(Math.floor(ms)) * 1000000n + BigInt(Math.round((ms % 1) * 1e6));
    return new BigIntStats(B(o.dev), B(o.mode), B(o.nlink), B(o.uid), B(o.gid), 0n, B(o.blksize), B(o.ino), B(o.size),
      B(o.blocks), ns(o.atimeMs), ns(o.mtimeMs), ns(o.ctimeMs), ns(o.birthtimeMs));
  }
  return new Stats(o.dev, o.mode, o.nlink, o.uid, o.gid, 0, o.blksize, o.ino, o.size, o.blocks,
    o.atimeMs, o.mtimeMs, o.ctimeMs, o.birthtimeMs);
}

const UV_DIRENT_FILE = 1, UV_DIRENT_DIR = 2;
class Dirent {
  constructor(name, type, path) {
    this.name = name;
    this.parentPath = path;
    this.path = path;
    this[kType] = type;
  }
  isDirectory() { return this[kType] === UV_DIRENT_DIR; }
  isFile() { return this[kType] === UV_DIRENT_FILE; }
  isBlockDevice() { return this[kType] === 6; }
  isCharacterDevice() { return this[kType] === 5; }
  isSymbolicLink() { return this[kType] === 3; }
  isFIFO() { return this[kType] === 4; }
  isSocket() { return this[kType] === 7; }
}

// ── Synchronous calls ──

const fdPaths = new Map();     // fd → [path, flags]

function existsSync(path) {
  try {
    path = getValidatedPath(path);
  } catch {
    return false;
  }
  return nx.stat(path, true) !== undefined;
}

function accessSync(path, mode) {
  path = getValidatedPath(path);
  if (mode !== undefined) validateInteger(mode, 'mode', 0, 7);
  if (nx.stat(path, true) === undefined) throw uvError('ENOENT', 'access', path);
}

function statSync(path, options = { bigint: false, throwIfNoEntry: true }) {
  path = getValidatedPath(path);
  const o = sys(nx.stat, path, options.throwIfNoEntry === false);
  if (o === undefined) return undefined;
  return makeStats(o, options.bigint);
}
function lstatSync(path, options = { bigint: false, throwIfNoEntry: true }) {
  path = getValidatedPath(path);
  const o = nx.stat(path, true);
  if (o === undefined) {
    if (options.throwIfNoEntry === false) return undefined;
    throw uvError('ENOENT', 'lstat', path);
  }
  return makeStats(o, options.bigint);
}
function fstatSync(fd, options = { bigint: false }) {
  fd = getValidatedFd(fd);
  if (fd <= 2) {
    return makeStats({ dev: 0, mode: 0o20620, nlink: 1, uid: 0, gid: 0, blksize: 1024, ino: fd, size: 0, blocks: 0,
      atimeMs: Date.now(), mtimeMs: Date.now(), ctimeMs: Date.now(), birthtimeMs: Date.now() }, options.bigint);
  }
  const entry = fdPaths.get(fd);
  if (!entry) throw uvError('EBADF', 'fstat');
  const o = nx.stat(entry[0], true) || { dev: 0, mode: 0o100644, nlink: 1, uid: 0, gid: 0, blksize: 4096, ino: 0, size: 0, blocks: 0, atimeMs: 0, mtimeMs: 0, ctimeMs: 0, birthtimeMs: 0 };
  o.size = sys(nx.fsize, fd);
  o.blocks = Math.ceil(o.size / 512);
  return makeStats(o, options.bigint);
}

function statfsSync(path, options = { bigint: false }) {
  path = getValidatedPath(path);
  if (nx.stat(path, true) === undefined) throw uvError('ENOENT', 'statfs', path);
  const B = options.bigint ? BigInt : Number;
  return { type: B(61267), bsize: B(4096), blocks: B(1 << 24), bfree: B(1 << 23), bavail: B(1 << 23), files: B(1 << 20), ffree: B(1 << 19) };
}

function readFileSync(path, options) {
  options = getOptions(options, { flag: 'r' });
  if (typeof path === 'number') {
    const fd = getValidatedFd(path);
    const chunks = [];
    for (;;) {
      const b = Buffer.allocUnsafe(65536);
      const n = sys(nx.read, fd, b, 0, b.length, -1);
      if (!n) break;
      chunks.push(b.subarray(0, n));
    }
    return encodeResult(Buffer.concat(chunks), options.encoding);
  }
  path = getValidatedPath(path);
  const flag = flagString(options.flag, 'r');
  if (flag[0] !== 'r') {
    if (nx.stat(path, true) === undefined) sys(nx.writeFile, path, '', flag.includes('x') ? 'wx' : 'a');
  }
  const st = nx.stat(path, true);
  if (st && st.isDir) throw uvError('EISDIR', 'read');
  const buf = Buffer.from(sys(nx.readFile, path));
  return encodeResult(buf, options.encoding);
}

function writeAll(path, data, options, defFlag) {
  options = getOptions(options, { encoding: 'utf8', mode: 0o666, flag: defFlag });
  const bytes = toData(data, options.encoding);
  if (typeof path === 'number') {
    sys(nx.writefd, getValidatedFd(path), bytes, -1);
    return;
  }
  path = getValidatedPath(path);
  let flag = flagString(options.flag, defFlag);
  if (flag[0] === 'r') flag = 'w';
  sys(nx.writeFile, path, bytes, flag.replace('+', ''));
}
function writeFileSync(path, data, options) {
  if (typeof data !== 'string' && !ArrayBuffer.isView(data)) {
    throw new ERR_INVALID_ARG_TYPE('data', ['string', 'Buffer', 'TypedArray', 'DataView'], data);
  }
  writeAll(path, data, options, 'w');
}
function appendFileSync(path, data, options) {
  options = getOptions(options, { encoding: 'utf8', mode: 0o666, flag: 'a' });
  options = { ...options };
  if (!options.flag || typeof path === 'number') options.flag = 'a';
  if (typeof data !== 'string' && !ArrayBuffer.isView(data)) data = `${data}`;
  writeAll(path, data, options, 'a');
}

function readdirSync(path, options) {
  options = getOptions(options);
  path = getValidatedPath(path);
  const list = [];
  // Breadth first, as Node: a folder's entries, then those of its folders.
  const queue = [[path, '']];
  while (queue.length) {
    const [dir, rel] = queue.shift();
    const entries = sys(nx.readdir, dir);
    entries.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
    for (const [name, isDir] of entries) {
      const relName = rel ? `${rel}/${name}` : name;
      if (options.withFileTypes) list.push(new Dirent(encodeName(name, options.encoding), isDir ? UV_DIRENT_DIR : UV_DIRENT_FILE, dir));
      else list.push(encodeName(relName, options.encoding));
      if (options.recursive && isDir) queue.push([`${dir}/${name}`, relName]);
    }
  }
  return list;
}

function mkdirSync(path, options) {
  let mode = 0o777;
  let recursive = false;
  if (typeof options === 'number' || typeof options === 'string') mode = options;
  else if (options) {
    if (options.recursive !== undefined) {
      recursive = options.recursive;
      validateBoolean(recursive, 'options.recursive');
    }
    if (options.mode !== undefined) mode = options.mode;
  }
  void mode;
  path = getValidatedPath(path);
  const r = sys(nx.mkdir, path, recursive);
  if (!recursive) return undefined;
  return r === undefined || r === '' ? undefined : internal.nx.realpath(r) && pathModule.resolve(r);
}

function mkdtempSync(prefix, options) {
  options = getOptions(options);
  prefix = getValidatedPath(prefix, 'prefix');
  const chars = 'abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789';
  for (let tries = 0; tries < 100; tries++) {
    const rnd = new Uint8Array(nx.randomBytes(6));
    let name = prefix;
    for (const b of rnd) name += chars[b % chars.length];
    if (nx.stat(name, true) === undefined) {
      sys(nx.mkdir, name, false);
      return encodeName(name, options.encoding);
    }
  }
  throw uvError('EEXIST', 'mkdtemp', `${prefix}XXXXXX`);
}

function rmSync(path, options) {
  path = getValidatedPath(path);
  options = options || {};
  validateObject(options, 'options');
  const recursive = Boolean(options.recursive), force = Boolean(options.force);
  if (options.maxRetries !== undefined) validateInteger(options.maxRetries, 'options.maxRetries', 0);
  sys(nx.rm, path, recursive, force, 'rm');
}
function rmdirSync(path, options) {
  path = getValidatedPath(path);
  if (options?.recursive) {
    internal.emitWarning('In future versions of Node.js, fs.rmdir(path, { recursive: true }) will be removed. Use fs.rm(path, { recursive: true }) instead', 'DeprecationWarning', 'DEP0147');
    sys(nx.rm, path, true, true, 'rm');
    return;
  }
  sys(nx.rm, path, false, false, 'rmdir');
}
function unlinkSync(path) {
  path = getValidatedPath(path);
  sys(nx.rm, path, false, false, 'unlink');
}
function renameSync(oldPath, newPath) {
  oldPath = getValidatedPath(oldPath, 'oldPath');
  newPath = getValidatedPath(newPath, 'newPath');
  sys(nx.rename, oldPath, newPath);
}
function copyFileSync(src, dest, mode = 0) {
  src = getValidatedPath(src, 'src');
  dest = getValidatedPath(dest, 'dest');
  validateInteger(mode, 'mode', 0, 7);
  sys(nx.copyFile, src, dest, (mode & 1) !== 0);
}
function cpSync(src, dest, options = kEmptyObject) {
  src = getValidatedPath(src, 'src');
  dest = getValidatedPath(dest, 'dest');
  const st = nx.stat(src, true);
  if (st === undefined) throw uvError('ENOENT', 'lstat', src);
  if (st.isDir && !options.recursive) {
    throw new (require('internal/errors').codes.ERR_FS_EISDIR)({ message: `Recursive option is required to copy a directory: ${src}`, path: src, syscall: 'cp', errno: 21, code: 'EISDIR' });
  }
  const rs = pathModule.resolve(src), rd = pathModule.resolve(dest);
  if (rs === rd || rd.startsWith(rs + '/')) {
    throw new ERR_FS_CP_EINVAL({ message: `cannot copy ${src} to a subdirectory of self ${dest}`, path: dest, syscall: 'cp', errno: 22, code: 'EINVAL' });
  }
  if (typeof options.filter === 'function') {
    copyFiltered(src, dest, options);
    return;
  }
  if (st.isDir) {
    if (options.force === false || options.errorOnExist) {
      const d = nx.stat(dest, true);
      if (d && options.errorOnExist && !d.isDir) throw uvError('EEXIST', 'cp', dest);
    }
    sys(nx.cpTree, src, dest);
  } else {
    if (nx.stat(dest, true) !== undefined && options.force === false) {
      if (options.errorOnExist) throw new (require('internal/errors').codes.ERR_FS_CP_EEXIST)({ message: `${dest} already exists`, path: dest, syscall: 'cp', errno: 17, code: 'EEXIST' });
      return;
    }
    sys(nx.copyFile, src, dest, false);
  }
}
function copyFiltered(src, dest, options) {
  if (!options.filter(src, dest)) return;
  const st = nx.stat(src, true);
  if (st.isDir) {
    if (nx.stat(dest, true) === undefined) sys(nx.mkdir, dest, true);
    for (const [name] of sys(nx.readdir, src)) copyFiltered(`${src}/${name}`, `${dest}/${name}`, options);
  } else if (!(options.force === false && nx.stat(dest, true) !== undefined)) {
    sys(nx.copyFile, src, dest, false);
  }
}

function realpathSync(path, options) {
  options = getOptions(options);
  path = getValidatedPath(path);
  return encodeName(sys(nx.realpath, path), options.encoding);
}
realpathSync.native = realpathSync;

function toUnixTimestamp(time, name = 'time') {
  if (typeof time === 'string' && +time == time) return +time;
  if (Number.isFinite(time)) return time < 0 ? Date.now() / 1000 : time;
  if (time instanceof Date) return time.getTime() / 1000;
  throw new ERR_INVALID_ARG_TYPE(name, ['Date', 'Time in seconds'], time);
}
function utimesSync(path, atime, mtime) {
  path = getValidatedPath(path);
  sys(nx.utimes, path, toUnixTimestamp(atime, 'atime'), toUnixTimestamp(mtime, 'mtime'));
}
function futimesSync(fd, atime, mtime) {
  fd = getValidatedFd(fd);
  const entry = fdPaths.get(fd);
  if (!entry) throw uvError('EBADF', 'futime');
  sys(nx.utimes, entry[0], toUnixTimestamp(atime, 'atime'), toUnixTimestamp(mtime, 'mtime'));
}

// Modes and owners: the console's FAT/exFAT card has neither; the file must exist.
function checkExists(path, syscall) {
  path = getValidatedPath(path);
  if (nx.stat(path, true) === undefined) throw uvError('ENOENT', syscall, path);
}
function chmodSync(path, mode) { checkExists(path, 'chmod'); void mode; }
function lchmodSync(path, mode) { checkExists(path, 'lchmod'); void mode; }
function chownSync(path, uid, gid) {
  validateInteger(uid, 'uid', -1, 4294967295);
  validateInteger(gid, 'gid', -1, 4294967295);
  checkExists(path, 'chown');
}
function lchownSync(path, uid, gid) { chownSync(path, uid, gid); }
function fchmodSync(fd) { fd = getValidatedFd(fd); if (fd > 2 && !fdPaths.has(fd)) throw uvError('EBADF', 'fchmod'); }
function fchownSync(fd) { fd = getValidatedFd(fd); if (fd > 2 && !fdPaths.has(fd)) throw uvError('EBADF', 'fchown'); }
function fsyncSync(fd) { fd = getValidatedFd(fd); if (fd > 2 && !fdPaths.has(fd)) throw uvError('EBADF', 'fsync'); }
function fdatasyncSync(fd) { fd = getValidatedFd(fd); if (fd > 2 && !fdPaths.has(fd)) throw uvError('EBADF', 'fdatasync'); }

function symlinkSync(target, path) {
  getValidatedPath(target, 'target');
  path = getValidatedPath(path);
  throw uvError('EPERM', 'symlink', `${target}`, path);
}
function linkSync(existingPath, newPath) {
  existingPath = getValidatedPath(existingPath, 'existingPath');
  newPath = getValidatedPath(newPath, 'newPath');
  if (nx.stat(existingPath, true) === undefined) throw uvError('ENOENT', 'link', existingPath, newPath);
  throw uvError('EPERM', 'link', existingPath, newPath);
}
function readlinkSync(path) {
  path = getValidatedPath(path);
  if (nx.stat(path, true) === undefined) throw uvError('ENOENT', 'readlink', path);
  throw uvError('EINVAL', 'readlink', path);
}

function truncateSync(path, len = 0) {
  if (typeof path === 'number') return ftruncateSync(path, len);
  path = getValidatedPath(path);
  validateInteger(len, 'len');
  len = Math.max(0, len);
  const data = Buffer.from(sys(nx.readFile, path));
  const out = Buffer.alloc(len);
  data.copy(out, 0, 0, Math.min(len, data.length));
  sys(nx.writeFile, path, out, 'w');
}
function ftruncateSync(fd, len = 0) {
  fd = getValidatedFd(fd);
  validateInteger(len, 'len');
  const entry = fdPaths.get(fd);
  if (!entry) throw uvError('EBADF', 'ftruncate');
  truncateSync(entry[0], len);
}

function openSync(path, flags, mode) {
  path = getValidatedPath(path);
  const f = flagString(flags, 'r');
  void mode;
  const fd = sys(nx.open, path, f.replace('x', '') === f ? f : f);
  fdPaths.set(fd, [pathModule.resolve(path), f]);
  return fd;
}
function closeSync(fd) {
  fd = getValidatedFd(fd);
  sys(nx.close, fd);
  fdPaths.delete(fd);
}

function readSync(fd, buffer, offsetOrOptions, length, position) {
  fd = getValidatedFd(fd);
  if (!ArrayBuffer.isView(buffer)) throw new ERR_INVALID_ARG_TYPE('buffer', ['Buffer', 'TypedArray', 'DataView'], buffer);
  let offset = offsetOrOptions;
  if (arguments.length <= 3 || typeof offsetOrOptions === 'object') {
    const o = offsetOrOptions && typeof offsetOrOptions === 'object' ? offsetOrOptions : {};
    ({ offset = 0, length = buffer.byteLength - offset, position = null } = o);
  }
  if (offset === undefined) offset = 0;
  else validateInteger(offset, 'offset', 0);
  length |= 0;
  if (length === 0) return 0;
  if (buffer.byteLength === 0) throw new ERR_INVALID_ARG_VALUE('buffer', buffer, 'is empty and cannot be written');
  if (length < 0 || offset + length > buffer.byteLength) {
    throw new ERR_OUT_OF_RANGE('length', `<= ${buffer.byteLength - offset}`, length);
  }
  if (position === null || position === undefined || position === -1) position = -1;
  else if (typeof position === 'bigint') position = Number(position);
  const view = new Uint8Array(buffer.buffer, buffer.byteOffset, buffer.byteLength);
  return sys(nx.read, fd, view, offset, length, position);
}

function writeSync(fd, buffer, offsetOrOptions, length, position) {
  fd = getValidatedFd(fd);
  let bytes;
  if (ArrayBuffer.isView(buffer)) {
    let offset = offsetOrOptions;
    if (offset !== null && typeof offset === 'object') ({ offset = 0, length = buffer.byteLength - offset, position = null } = offset);
    if (offset == null) offset = 0;
    else validateInteger(offset, 'offset', 0);
    if (typeof length !== 'number') length = buffer.byteLength - offset;
    if (typeof position !== 'number') position = null;
    bytes = new Uint8Array(buffer.buffer, buffer.byteOffset + offset, length);
  } else {
    if (typeof buffer !== 'string') throw new ERR_INVALID_ARG_TYPE('buffer', ['string', 'Buffer', 'TypedArray', 'DataView'], buffer);
    position = offsetOrOptions;
    bytes = Buffer.from(buffer, length || 'utf8');
  }
  return sys(nx.writefd, fd, bytes, position == null ? -1 : Number(position));
}

function readvSync(fd, buffers, position) {
  let total = 0;
  for (const b of buffers) {
    const n = readSync(fd, b, 0, b.byteLength, position == null ? null : position + total);
    total += n;
    if (n < b.byteLength) break;
  }
  return total;
}
function writevSync(fd, buffers, position) {
  let total = 0;
  for (const b of buffers) total += writeSync(fd, b, 0, b.byteLength, position == null ? null : position + total);
  return total;
}

// ── Dir ──

class Dir {
  constructor(path, entries) {
    this.path = path;
    Object.defineProperties(this, {
      _entries: { value: entries, writable: true },
      _closed: { value: false, writable: true },
    });
  }
  readSync() {
    if (this._closed) throw new ERR_DIR_CLOSED();
    return this._entries.shift() ?? null;
  }
  read(callback) {
    if (typeof callback === 'function') {
      let r, e;
      try { r = this.readSync(); } catch (err) { e = err; }
      internal.enqueue(() => (e ? callback(e) : callback(null, r)));
      return undefined;
    }
    return new Promise((res, rej) => internal.enqueue(() => {
      try { res(this.readSync()); } catch (err) { rej(err); }
    }));
  }
  closeSync() {
    if (this._closed) throw new ERR_DIR_CLOSED();
    this._closed = true;
  }
  close(callback) {
    if (typeof callback === 'function') {
      let e;
      try { this.closeSync(); } catch (err) { e = err; }
      internal.enqueue(() => callback(e ?? null));
      return undefined;
    }
    return new Promise((res, rej) => internal.enqueue(() => {
      try { this.closeSync(); res(); } catch (err) { rej(err); }
    }));
  }
  async* entries() {
    try {
      for (;;) {
        const e = await this.read();
        if (e === null) break;
        yield e;
      }
    } finally {
      if (!this._closed) this._closed = true;
    }
  }
  [Symbol.asyncIterator]() { return this.entries(); }
  [Symbol.dispose]() { if (!this._closed) this.closeSync(); }
  async [Symbol.asyncDispose]() { if (!this._closed) await this.close(); }
}
function opendirSync(path, options) {
  options = getOptions(options);
  path = getValidatedPath(path);
  const st = nx.stat(path, true);
  if (st === undefined) throw uvError('ENOENT', 'opendir', path);
  if (!st.isDir) throw uvError('ENOTDIR', 'opendir', path);
  return new Dir(path, readdirSync(path, { withFileTypes: true, recursive: options.recursive, encoding: options.encoding }));
}

// ── glob ──

function globSync(pattern, options = kEmptyObject) {
  const patterns = Array.isArray(pattern) ? pattern : [pattern];
  const cwd = options.cwd ? getValidatedPath(options.cwd, 'options.cwd') : process.cwd();
  const exclude = options.exclude;
  const results = new Set();
  const all = [];
  const walk = (dir, rel) => {
    let entries;
    try { entries = nx.readdir(dir); } catch { return; }
    for (const [name, isDir] of entries) {
      const r = rel ? `${rel}/${name}` : name;
      all.push([r, isDir, name, dir]);
      if (isDir) walk(`${dir}/${name}`, r);
    }
  };
  walk(cwd, '');
  for (const p of patterns) {
    const re = pathModule.matchesGlob ? null : null;
    void re;
    for (const [r, isDir, name, dir] of all) {
      if (pathModule.matchesGlob(r, p)) {
        if (typeof exclude === 'function' && exclude(options.withFileTypes ? new Dirent(name, isDir ? 2 : 1, dir) : r)) continue;
        if (Array.isArray(exclude) && exclude.some((x) => pathModule.matchesGlob(r, x))) continue;
        if (!results.has(r)) {
          results.add(r);
        }
      }
    }
  }
  const out = [...results];
  if (options.withFileTypes) {
    return out.map((r) => {
      const e = all.find((x) => x[0] === r);
      return new Dirent(e[2], e[1] ? 2 : 1, e[3]);
    });
  }
  return out;
}

// ── Callbacks ──

function makeCallback(cb) {
  validateFunction(cb, 'cb');
  return cb;
}
function maybeCallback(cb) {
  validateFunction(cb, 'cb');
  return cb;
}

// The callback form of a synchronous call: done from the event loop.
// Node's whole-file calls take several trips to the thread pool (open,
// stat, read, close): their callbacks come that many turns later.
function defer(fn, turns) {
  if (turns <= 1) internal.enqueue(fn);
  else internal.enqueue(() => defer(fn, turns - 1));
}
const turnsOf = { readFile: 4, writeFile: 3, appendFile: 3, cp: 2, rm: 2, mkdtemp: 2 };
function asyncForm(syncFn, name, resultCount = 1) {
  const turns = turnsOf[name] || 1;
  const f = {
    [name](...args) {
      const cb = args.length ? args[args.length - 1] : undefined;
      if (typeof cb !== 'function') {
        validateFunction(cb, 'cb');
      }
      args.pop();
      internal.ref();
      defer(() => {
        internal.unref();
        let result, err = null;
        try {
          result = syncFn(...args);
        } catch (e) {
          err = e;
        }
        if (err) cb(err);
        else if (resultCount === 0) cb(null);
        else cb(null, result);
      }, turns);
    },
  }[name];
  return f;
}

function readFile(path, options, callback) {
  callback = maybeCallback(callback || options);
  options = getOptions(options, { flag: 'r' });
  asyncForm(readFileSync, 'readFile')(path, options, callback);
}
function writeFile(path, data, options, callback) {
  callback = maybeCallback(callback || options);
  options = getOptions(options, { encoding: 'utf8', mode: 0o666, flag: 'w' });
  if (typeof data !== 'string' && !ArrayBuffer.isView(data)) {
    throw new ERR_INVALID_ARG_TYPE('data', ['string', 'Buffer', 'TypedArray', 'DataView'], data);
  }
  asyncForm(writeFileSync, 'writeFile', 0)(path, data, options, callback);
}
function appendFile(path, data, options, callback) {
  callback = maybeCallback(callback || options);
  options = getOptions(options, { encoding: 'utf8', mode: 0o666, flag: 'a' });
  asyncForm(appendFileSync, 'appendFile', 0)(path, data, options, callback);
}
function exists(path, callback) {
  validateFunction(callback, 'cb');
  internal.enqueue(() => callback(existsSync(path)));
}
Object.defineProperty(exists, promisify.custom, {
  value: (path) => new Promise((resolve) => exists(path, resolve)),
});

function withOptions(syncFn, name, resultCount = 1) {
  const run = asyncForm(syncFn, name, resultCount);
  return {
    [name](...args) {
      const cb = args[args.length - 1];
      validateFunction(cb, 'cb');
      return run(...args);
    },
  }[name];
}

function read(fd, buffer, offsetOrOptions, length, position, callback) {
  fd = getValidatedFd(fd);
  let offset = offsetOrOptions;
  let params = null;
  if (arguments.length <= 4) {
    if (arguments.length === 4) {
      validateObject(offsetOrOptions, 'options', { nullable: true });
      callback = length;
      params = offsetOrOptions;
    } else if (arguments.length === 3) {
      if (!ArrayBuffer.isView(buffer)) {
        params = buffer;
        ({ buffer = Buffer.alloc(16384) } = params ?? kEmptyObject);
      }
      callback = offsetOrOptions;
    } else {
      callback = buffer;
      buffer = Buffer.alloc(16384);
    }
    if (params) ({ offset = 0, length = buffer?.byteLength - offset, position = null } = params);
    else {
      offset = 0;
      length = buffer.byteLength;
      position = null;
    }
  }
  validateFunction(callback, 'cb');
  internal.enqueue(() => {
    let n, err = null;
    try {
      n = readSync(fd, buffer, offset ?? 0, length, position);
    } catch (e) {
      err = e;
    }
    if (err) callback(err);
    else callback(null, n, buffer);
  });
}
Object.defineProperty(read, internal.load('internal_util').promisify.custom ? Symbol.for('nodejs.util.promisify.customArgs') : 'x', {
  value: ['bytesRead', 'buffer'], enumerable: false,
});

function write(fd, buffer, offsetOrOptions, length, position, callback) {
  const args = [...arguments];
  callback = args.pop();
  validateFunction(callback, 'cb');
  internal.enqueue(() => {
    let n, err = null;
    try {
      n = writeSync(...args);
    } catch (e) {
      err = e;
    }
    if (err) callback(err);
    else callback(null, n, buffer);
  });
}
Object.defineProperty(write, Symbol.for('nodejs.util.promisify.customArgs'), { value: ['bytesWritten', 'buffer'], enumerable: false });

function readv(fd, buffers, position, callback) {
  if (typeof position === 'function') {
    callback = position;
    position = null;
  }
  validateFunction(callback, 'cb');
  internal.enqueue(() => {
    let n, err = null;
    try { n = readvSync(fd, buffers, position); } catch (e) { err = e; }
    if (err) callback(err);
    else callback(null, n, buffers);
  });
}
function writev(fd, buffers, position, callback) {
  if (typeof position === 'function') {
    callback = position;
    position = null;
  }
  validateFunction(callback, 'cb');
  internal.enqueue(() => {
    let n, err = null;
    try { n = writevSync(fd, buffers, position); } catch (e) { err = e; }
    if (err) callback(err);
    else callback(null, n, buffers);
  });
}

function rm(path, options, callback) {
  if (typeof options === 'function') {
    callback = options;
    options = undefined;
  }
  validateFunction(callback, 'cb');
  asyncForm(rmSync, 'rm', 0)(path, options, callback);
}
function mkdir(path, options, callback) {
  if (typeof options === 'function') {
    callback = options;
    options = undefined;
  }
  validateFunction(callback, 'cb');
  asyncForm(mkdirSync, 'mkdir')(path, options, callback);
}
function cp(src, dest, options, callback) {
  if (typeof options === 'function') {
    callback = options;
    options = undefined;
  }
  validateFunction(callback, 'cb');
  asyncForm(cpSync, 'cp', 0)(src, dest, options, callback);
}
function glob(pattern, options, callback) {
  if (typeof options === 'function') {
    callback = options;
    options = undefined;
  }
  validateFunction(callback, 'cb');
  asyncForm(globSync, 'glob')(pattern, options, callback);
}
function opendir(path, options, callback) {
  if (typeof options === 'function') {
    callback = options;
    options = undefined;
  }
  validateFunction(callback, 'cb');
  asyncForm(opendirSync, 'opendir')(path, options, callback);
}

// fs.watch and fs.watchFile: the card does not report changes; watchFile polls.
const watchers = new Map();
function watchFile(filename, options, listener) {
  filename = pathModule.resolve(getValidatedPath(filename, 'filename'));
  if (typeof options === 'function') {
    listener = options;
    options = {};
  }
  validateFunction(listener, 'listener');
  const interval = options?.interval ?? 5007;
  let w = watchers.get(filename);
  if (!w) {
    const EventEmitter = require('events');
    w = new EventEmitter();
    const zero = makeStats({ dev: 0, mode: 0, nlink: 0, uid: 0, gid: 0, blksize: 0, ino: 0, size: 0, blocks: 0, atimeMs: 0, mtimeMs: 0, ctimeMs: 0, birthtimeMs: 0 }, false);
    let prev = statSync(filename, { throwIfNoEntry: false }) || zero;
    w.timer = setInterval(() => {
      const cur = statSync(filename, { throwIfNoEntry: false }) || zero;
      if (cur.mtimeMs !== prev.mtimeMs || cur.size !== prev.size) w.emit('change', cur, prev);
      prev = cur;
    }, interval);
    if (options?.persistent === false) w.timer.unref();
    w.ref = () => { w.timer.ref(); return w; };
    w.unref = () => { w.timer.unref(); return w; };
    watchers.set(filename, w);
  }
  w.on('change', listener);
  return w;
}
function unwatchFile(filename, listener) {
  filename = pathModule.resolve(getValidatedPath(filename, 'filename'));
  const w = watchers.get(filename);
  if (!w) return;
  if (listener) w.removeListener('change', listener);
  else w.removeAllListeners('change');
  if (w.listenerCount('change') === 0) {
    clearInterval(w.timer);
    watchers.delete(filename);
  }
}
function watch(filename, options, listener) {
  getValidatedPath(filename, 'filename');
  if (typeof options === 'function') {
    listener = options;
    options = {};
  }
  const EventEmitter = require('events');
  const w = new EventEmitter();
  let prev = statSync(filename, { throwIfNoEntry: false });
  if (!prev) throw uvError('ENOENT', 'watch', `${filename}`);
  const timer = setInterval(() => {
    const cur = statSync(filename, { throwIfNoEntry: false });
    if (!cur) w.emit('change', 'rename', pathModule.basename(`${filename}`));
    else if (cur.mtimeMs !== prev.mtimeMs || cur.size !== prev.size) w.emit('change', 'change', pathModule.basename(`${filename}`));
    prev = cur || prev;
  }, 1000);
  if (options?.persistent === false) timer.unref();
  if (listener) w.on('change', listener);
  w.close = () => { clearInterval(timer); w.emit('close'); };
  w.ref = () => { timer.ref(); return w; };
  w.unref = () => { timer.unref(); return w; };
  return w;
}

function openAsBlob(path, options = kEmptyObject) {
  path = getValidatedPath(path);
  const { Blob } = require('internal/blob');
  return Promise.resolve(new Blob([readFileSync(path)], { type: options.type ?? '' }));
}

// ── Streams ──

const kIsPerformingIO = Symbol('kIsPerformingIO');
function ReadStream(path, options) {
  if (!(this instanceof ReadStream)) return new ReadStream(path, options);
  options = { ...getOptions(options, kEmptyObject) };
  if (options.highWaterMark === undefined) options.highWaterMark = 64 * 1024;
  if (options.autoDestroy === undefined) options.autoDestroy = false;
  this.fd = options.fd === undefined ? null : (typeof options.fd === 'object' ? options.fd.fd : getValidatedFd(options.fd));
  this.path = this.fd === null ? getValidatedPath(path) : (path ?? undefined);
  this.flags = options.flags === undefined ? 'r' : options.flags;
  this.mode = options.mode === undefined ? 0o666 : options.mode;
  this.start = options.start;
  this.end = options.end ?? Infinity;
  this.pos = this.start;
  this.bytesRead = 0;
  this[kIsPerformingIO] = false;
  if (this.start !== undefined) validateInteger(this.start, 'start', 0);
  if (this.end !== Infinity) validateInteger(this.end, 'end', 0);
  if (this.start !== undefined && this.start > this.end) {
    throw new ERR_OUT_OF_RANGE('start', `<= "end" (here: ${this.end})`, this.start);
  }
  Readable.call(this, { ...options, autoDestroy: true, emitClose: options.emitClose ?? true });
  if (options.encoding) this.setEncoding(options.encoding);
}
Object.setPrototypeOf(ReadStream.prototype, Readable.prototype);
Object.setPrototypeOf(ReadStream, Readable);
Object.defineProperty(ReadStream.prototype, 'pending', { get() { return this.fd === null; }, configurable: true });
ReadStream.prototype._construct = function (callback) {
  if (this.fd !== null) {
    callback();
    return;
  }
  internal.enqueue(() => {
    try {
      this.fd = openSync(this.path, this.flags, this.mode);
    } catch (e) {
      callback(e);
      return;
    }
    callback();
    this.emit('open', this.fd);
    this.emit('ready');
  });
};
ReadStream.prototype._read = function (n) {
  n = this.pos !== undefined ? Math.min(this.end - this.pos + 1, n) : Math.min(this.end - this.bytesRead + 1, n);
  if (n <= 0) {
    this.push(null);
    return;
  }
  const buf = Buffer.allocUnsafe(n);
  this[kIsPerformingIO] = true;
  internal.enqueue(() => {
    this[kIsPerformingIO] = false;
    let bytesRead;
    try {
      bytesRead = readSync(this.fd, buf, 0, n, this.pos ?? null);
    } catch (e) {
      this.destroy(e);
      return;
    }
    if (this.destroyed) {
      this.emit(kIsPerformingIO + 'done');
      return;
    }
    if (bytesRead > 0) {
      if (this.pos !== undefined) this.pos += bytesRead;
      this.bytesRead += bytesRead;
      this.push(bytesRead !== buf.length ? buf.subarray(0, bytesRead) : buf);
    } else {
      this.push(null);
    }
  });
};
ReadStream.prototype._destroy = function (err, cb) {
  if (this.fd !== null && this.fd > 2 && !this._noClose) {
    try { closeSync(this.fd); } catch (e) { err = err || e; }
    this.fd = null;
  }
  cb(err);
};
ReadStream.prototype.close = function (cb) {
  if (typeof cb === 'function') require('stream').finished(this, cb);
  this.destroy();
};

function WriteStream(path, options) {
  if (!(this instanceof WriteStream)) return new WriteStream(path, options);
  options = { ...getOptions(options, kEmptyObject) };
  options.decodeStrings = true;
  this.fd = options.fd === undefined ? null : (typeof options.fd === 'object' ? options.fd.fd : getValidatedFd(options.fd));
  this.path = this.fd === null ? getValidatedPath(path) : (path ?? undefined);
  this.flags = options.flags === undefined ? 'w' : options.flags;
  this.mode = options.mode === undefined ? 0o666 : options.mode;
  this.start = options.start;
  this.pos = this.start;
  this.bytesWritten = 0;
  if (this.start !== undefined) validateInteger(this.start, 'start', 0);
  Writable.call(this, { ...options, autoDestroy: true, emitClose: options.emitClose ?? true });
  if (options.encoding) this.setDefaultEncoding(options.encoding);
}
Object.setPrototypeOf(WriteStream.prototype, Writable.prototype);
Object.setPrototypeOf(WriteStream, Writable);
Object.defineProperty(WriteStream.prototype, 'pending', { get() { return this.fd === null; }, configurable: true });
WriteStream.prototype._construct = function (callback) {
  if (this.fd !== null) {
    callback();
    return;
  }
  internal.enqueue(() => {
    try {
      this.fd = openSync(this.path, this.flags, this.mode);
    } catch (e) {
      callback(e);
      return;
    }
    callback();
    this.emit('open', this.fd);
    this.emit('ready');
  });
};
WriteStream.prototype._write = function (data, encoding, cb) {
  internal.enqueue(() => {
    let n;
    try {
      n = writeSync(this.fd, data, 0, data.length, this.pos ?? null);
    } catch (e) {
      cb(e);
      return;
    }
    this.bytesWritten += n;
    if (this.pos !== undefined) this.pos += n;
    cb();
  });
};
WriteStream.prototype._writev = function (chunks, cb) {
  this._write(Buffer.concat(chunks.map((c) => c.chunk)), 'buffer', cb);
};
WriteStream.prototype._destroy = ReadStream.prototype._destroy;
WriteStream.prototype.close = function (cb) {
  if (cb) {
    if (this.closed) {
      process.nextTick(cb);
      return;
    }
    this.on('close', cb);
  }
  if (!this.autoClose) this.on('finish', this.destroy);
  this.end();
};
WriteStream.prototype.destroySoon = WriteStream.prototype.end;

function createReadStream(path, options) { return new ReadStream(path, options); }
function createWriteStream(path, options) { return new WriteStream(path, options); }

// ── Constants ──

const constants = {
  UV_FS_SYMLINK_DIR: 1, UV_FS_SYMLINK_JUNCTION: 2, O_RDONLY: 0, O_WRONLY: 1, O_RDWR: 2,
  UV_DIRENT_UNKNOWN: 0, UV_DIRENT_FILE: 1, UV_DIRENT_DIR: 2, UV_DIRENT_LINK: 3, UV_DIRENT_FIFO: 4,
  UV_DIRENT_SOCKET: 5, UV_DIRENT_CHAR: 6, UV_DIRENT_BLOCK: 7, EXTENSIONLESS_FORMAT_JAVASCRIPT: 0,
  EXTENSIONLESS_FORMAT_WASM: 1, S_IFMT, S_IFREG, S_IFDIR, S_IFCHR, S_IFBLK, S_IFIFO, S_IFLNK, S_IFSOCK,
  O_CREAT: 64, O_EXCL: 128, UV_FS_O_FILEMAP: 0, O_NOCTTY: 256, O_TRUNC: 512, O_APPEND: 1024, O_DIRECTORY: 65536,
  O_NOATIME: 262144, O_NOFOLLOW: 131072, O_SYNC: 1052672, O_DSYNC: 4096, O_DIRECT: 16384, O_NONBLOCK: 2048,
  S_IRWXU: 448, S_IRUSR: 256, S_IWUSR: 128, S_IXUSR: 64, S_IRWXG: 56, S_IRGRP: 32, S_IWGRP: 16, S_IXGRP: 8,
  S_IRWXO: 7, S_IROTH: 4, S_IWOTH: 2, S_IXOTH: 1, F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1, UV_FS_COPYFILE_EXCL: 1,
  COPYFILE_EXCL: 1, UV_FS_COPYFILE_FICLONE: 2, COPYFILE_FICLONE: 2, UV_FS_COPYFILE_FICLONE_FORCE: 4,
  COPYFILE_FICLONE_FORCE: 4,
};
Object.freeze(constants);

module.exports = {
  appendFile, appendFileSync,
  access: withOptions(accessSync, 'access', 0), accessSync,
  chown: withOptions(chownSync, 'chown', 0), chownSync,
  chmod: withOptions(chmodSync, 'chmod', 0), chmodSync,
  close: (fd, cb = () => {}) => asyncForm(closeSync, 'close', 0)(fd, cb), closeSync,
  copyFile: (src, dest, mode, cb) => {
    if (typeof mode === 'function') {
      cb = mode;
      mode = 0;
    }
    return asyncForm(copyFileSync, 'copyFile', 0)(src, dest, mode, cb);
  },
  copyFileSync,
  cp, cpSync,
  createReadStream, createWriteStream,
  exists, existsSync,
  fchown: withOptions(fchownSync, 'fchown', 0), fchownSync,
  fchmod: withOptions(fchmodSync, 'fchmod', 0), fchmodSync,
  fdatasync: withOptions(fdatasyncSync, 'fdatasync', 0), fdatasyncSync,
  fstat: (fd, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(fstatSync, 'fstat')(fd, options, cb);
  },
  fstatSync,
  fsync: withOptions(fsyncSync, 'fsync', 0), fsyncSync,
  ftruncate: (fd, len, cb) => {
    if (typeof len === 'function') {
      cb = len;
      len = 0;
    }
    return asyncForm(ftruncateSync, 'ftruncate', 0)(fd, len, cb);
  },
  ftruncateSync,
  futimes: withOptions(futimesSync, 'futimes', 0), futimesSync,
  glob, globSync,
  lchown: withOptions(lchownSync, 'lchown', 0), lchownSync,
  lchmod: withOptions(lchmodSync, 'lchmod', 0), lchmodSync,
  link: withOptions(linkSync, 'link', 0), linkSync,
  lstat: (p, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(lstatSync, 'lstat')(p, options, cb);
  },
  lstatSync,
  lutimes: withOptions(utimesSync, 'lutimes', 0), lutimesSync: utimesSync,
  mkdir, mkdirSync,
  mkdtemp: (prefix, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(mkdtempSync, 'mkdtemp')(prefix, options, cb);
  },
  mkdtempSync,
  open: (p, flags, mode, cb) => {
    if (typeof flags === 'function') {
      cb = flags;
      flags = 'r';
    } else if (typeof mode === 'function') {
      cb = mode;
      mode = 0o666;
    }
    return asyncForm(openSync, 'open')(p, flags, mode, cb);
  },
  openSync,
  openAsBlob,
  readdir: (p, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(readdirSync, 'readdir')(p, options, cb);
  },
  readdirSync,
  read, readSync,
  readv, readvSync,
  readFile, readFileSync,
  readlink: (p, options, cb) => asyncForm(readlinkSync, 'readlink')(p, typeof options === 'function' ? undefined : options, typeof options === 'function' ? options : cb),
  readlinkSync,
  realpath: Object.assign((p, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(realpathSync, 'realpath')(p, options, cb);
  }, { native: (p, options, cb) => module.exports.realpath(p, options, cb) }),
  realpathSync,
  rename: withOptions(renameSync, 'rename', 0), renameSync,
  rm, rmSync,
  rmdir: (p, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(rmdirSync, 'rmdir', 0)(p, options, cb);
  },
  rmdirSync,
  stat: (p, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(statSync, 'stat')(p, options, cb);
  },
  statfs: (p, options, cb) => {
    if (typeof options === 'function') {
      cb = options;
      options = undefined;
    }
    return asyncForm(statfsSync, 'statfs')(p, options, cb);
  },
  statSync, statfsSync,
  symlink: (target, p, type, cb) => asyncForm(symlinkSync, 'symlink', 0)(target, p, typeof type === 'function' ? type : cb),
  symlinkSync,
  truncate: (p, len, cb) => {
    if (typeof len === 'function') {
      cb = len;
      len = 0;
    }
    return asyncForm(truncateSync, 'truncate', 0)(p, len, cb);
  },
  truncateSync,
  unwatchFile,
  unlink: withOptions(unlinkSync, 'unlink', 0), unlinkSync,
  utimes: withOptions(utimesSync, 'utimes', 0), utimesSync,
  watch, watchFile,
  writeFile, writeFileSync,
  write, writeSync,
  writev, writevSync,
  Dirent, Stats,
  get ReadStream() { return ReadStream; },
  set ReadStream(v) { void v; },
  get WriteStream() { return WriteStream; },
  set WriteStream(v) { void v; },
  get FileReadStream() { return ReadStream; },
  set FileReadStream(v) { void v; },
  get FileWriteStream() { return WriteStream; },
  set FileWriteStream(v) { void v; },
  _toUnixTimestamp: toUnixTimestamp,
  Dir, opendir, opendirSync,
  F_OK: 0, R_OK: 4, W_OK: 2, X_OK: 1,
  constants,
};
Object.defineProperty(module.exports, 'promises', {
  configurable: true, enumerable: true,
  get() { return require('fs/promises'); },
});

// For fs/promises and others.
Object.defineProperty(module.exports, '_internal', {
  enumerable: false,
  value: {
    defer, getValidatedPath, getValidatedFd, getOptions, toData, flagString, uvError, sys, makeStats, Dirent, fdPaths,
    readFileSync, writeFileSync, appendFileSync, statSync, lstatSync, fstatSync, readdirSync, mkdirSync, rmSync,
    rmdirSync, unlinkSync, renameSync, copyFileSync, cpSync, realpathSync, utimesSync, futimesSync, accessSync,
    chmodSync, chownSync, lchownSync, lchmodSync, linkSync, symlinkSync, readlinkSync, truncateSync, ftruncateSync,
    openSync, closeSync, readSync, writeSync, mkdtempSync, opendirSync, statfsSync, globSync, watch,
    ReadStream, WriteStream,
  },
});
void makeCallback; void ERR_METHOD_NOT_IMPLEMENTED; void ERR_INVALID_STATE;
