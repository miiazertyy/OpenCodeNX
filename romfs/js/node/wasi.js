// node:wasi: the WASI class, its options checked as Node checks them, and
// WASI preview 1 (and "unstable", its earlier form) as Node's uvwasi gives
// it: arguments, environment, clocks, random bytes, standard streams and
// the files under the preopened directories, on node's own fs. A path that
// would leave its directory is refused (ENOTCAPABLE), as uvwasi does.
'use strict';

const fs = require('fs');
const { validateArray, validateBoolean, validateFunction, validateInt32, validateObject, validateString, validateUndefined } = require('internal/validators');
const { ERR_INVALID_ARG_VALUE, ERR_WASI_ALREADY_STARTED } = require('internal/errors').codes;

process.emitWarning('WASI is an experimental feature and might change at any time', 'ExperimentalWarning');

const kStarted = Symbol('kStarted');
const kBindingName = Symbol('kBindingName');
const kExitCode = Symbol('kExitCode');
const kSetMemory = Symbol('kSetMemory');
const kInstance = Symbol('kInstance');

// errno
const E = {
  SUCCESS: 0, '2BIG': 1, ACCES: 2, AGAIN: 6, BADF: 8, BUSY: 10, EXIST: 20, FAULT: 21, INVAL: 28, IO: 29,
  ISDIR: 31, LOOP: 32, MFILE: 33, NAMETOOLONG: 37, NOENT: 44, NOSPC: 51, NOSYS: 52, NOTDIR: 54, NOTEMPTY: 55,
  NOTSUP: 58, PERM: 63, ROFS: 69, SPIPE: 70, XDEV: 75, NOTCAPABLE: 76,
};
const fromCode = { __proto__: null, ENOENT: E.NOENT, EEXIST: E.EXIST, ENOTDIR: E.NOTDIR, EISDIR: E.ISDIR, EACCES: E.ACCES,
  EPERM: E.PERM, ENOTEMPTY: E.NOTEMPTY, EBADF: E.BADF, EINVAL: E.INVAL, ELOOP: E.LOOP, ENAMETOOLONG: E.NAMETOOLONG,
  EXDEV: E.XDEV, EMFILE: E.MFILE, ENOSPC: E.NOSPC, EROFS: E.ROFS, EIO: E.IO, ESPIPE: E.SPIPE, ENOSYS: E.NOSYS,
  EBUSY: E.BUSY, EAGAIN: E.AGAIN, ENOTSUP: E.NOTSUP };
class WasiError extends Error {
  constructor(errno) {
    super('wasi');
    this.errno = errno;
  }
}
const fail = (errno) => { throw new WasiError(errno); };

// file types
const FT = { UNKNOWN: 0, BLOCK: 1, CHAR: 2, DIR: 3, FILE: 4, SOCKET_STREAM: 6, SYMLINK: 7 };
function fileType(st) {
  if (st.isFile()) return FT.FILE;
  if (st.isDirectory()) return FT.DIR;
  if (st.isSymbolicLink()) return FT.SYMLINK;
  if (st.isCharacterDevice()) return FT.CHAR;
  if (st.isBlockDevice()) return FT.BLOCK;
  if (st.isSocket()) return FT.SOCKET_STREAM;
  return FT.UNKNOWN;
}

// rights: each call needs its own on the fd, and what an fd may hold is
// uvwasi's for its file type
const R = {
  DATASYNC: 1n, READ: 2n, SEEK: 4n, FDSTAT_SET_FLAGS: 8n, SYNC: 16n, TELL: 32n, WRITE: 64n, ADVISE: 128n,
  ALLOCATE: 256n, PATH_CREATE_DIRECTORY: 1n << 9n, PATH_CREATE_FILE: 1n << 10n, PATH_LINK_SOURCE: 1n << 11n,
  PATH_LINK_TARGET: 1n << 12n, PATH_OPEN: 1n << 13n, READDIR: 1n << 14n, PATH_READLINK: 1n << 15n,
  PATH_RENAME_SOURCE: 1n << 16n, PATH_RENAME_TARGET: 1n << 17n, PATH_FILESTAT_GET: 1n << 18n,
  PATH_FILESTAT_SET_SIZE: 1n << 19n, PATH_FILESTAT_SET_TIMES: 1n << 20n, FILESTAT_GET: 1n << 21n,
  FILESTAT_SET_SIZE: 1n << 22n, FILESTAT_SET_TIMES: 1n << 23n, PATH_SYMLINK: 1n << 24n,
  PATH_REMOVE_DIRECTORY: 1n << 25n, PATH_UNLINK_FILE: 1n << 26n,
};
const RIGHTS_FILE = 0x8e001ffn;
const RIGHTS_DIR = 0xfbffe98n;
const RIGHTS_TTY = 0x820004an;
const FDFLAG_APPEND = 1;
const OFLAG_CREAT = 1, OFLAG_DIRECTORY = 2, OFLAG_EXCL = 4, OFLAG_TRUNC = 8;
const LOOKUP_SYMLINK_FOLLOW = 1;
const FST_ATIM = 1, FST_ATIM_NOW = 2, FST_MTIM = 4, FST_MTIM_NOW = 8;

function wasiApi(args, env, preopens, stdio, unstable) {
  let memory;
  const mem = () => {
    if (!memory) fail(E.FAULT);
    return memory.buffer;
  };
  const dv = () => new DataView(mem());
  const bytes = (p, n) => {
    const b = mem();
    if (p + n > b.byteLength) fail(E.FAULT);
    return new Uint8Array(b, p, n);
  };
  const text = (p, n) => Buffer.from(bytes(p, n)).toString();
  const u32 = (p, v) => dv().setUint32(p, v, true);
  const u64 = (p, v) => dv().setBigUint64(p, BigInt(v), true);

  // the fd table
  const fds = new Map();
  for (let i = 0; i < 3; i++)
    fds.set(i, { kind: 'stdio', host: stdio[i], type: FT.CHAR, pos: null, append: false, base: RIGHTS_TTY, inherit: 0n });
  for (let i = 0; i < preopens.length; i += 2) {
    fds.set(3 + i / 2, { kind: 'dir', name: preopens[i], path: require('path').resolve(preopens[i + 1]), preopen: true,
      type: FT.DIR, base: RIGHTS_DIR, inherit: RIGHTS_DIR | RIGHTS_FILE });
  }
  const fdOf = (fd, need = 0n) => {
    const f = fds.get(fd) || fail(E.BADF);
    if ((f.base & need) !== need) fail(E.NOTCAPABLE);
    return f;
  };
  const dirOf = (fd, need) => {
    const f = fdOf(fd, need);
    if (f.kind !== 'dir') fail(E.NOTDIR);
    return f;
  };
  let nextFd = 3 + preopens.length / 2;
  const newFd = (entry) => {
    while (fds.has(nextFd)) nextFd++;
    fds.set(nextFd, entry);
    return nextFd++;
  };

  // A path under a directory fd, on the host; never above the directory
  function resolve(fd, p, n, need) {
    const dir = dirOf(fd, need);
    const s = text(p, n);
    if (s.includes('\0')) fail(E.INVAL);
    if (s.startsWith('/')) fail(E.NOTCAPABLE);
    const parts = [];
    for (const part of s.split('/')) {
      if (part === '' || part === '.') continue;
      if (part === '..') {
        if (!parts.length) fail(E.NOTCAPABLE);
        parts.pop();
      } else {
        parts.push(part);
      }
    }
    return parts.length ? `${dir.path}/${parts.join('/')}` : dir.path;
  }
  const hostCall = (f) => {
    try {
      return f();
    } catch (e) {
      if (e instanceof WasiError) throw e;
      fail(fromCode[e && e.code] ?? E.IO);
    }
  };
  const ns = (t) => BigInt(Math.round(t * 1e6));   // ms to ns

  function writeFilestat(p, st) {
    const v = dv();
    v.setBigUint64(p, BigInt(st.dev), true);
    v.setBigUint64(p + 8, BigInt(st.ino), true);
    v.setUint8(p + 16, fileType(st));
    if (unstable) {
      v.setUint32(p + 20, st.nlink, true);
      v.setBigUint64(p + 24, BigInt(st.size), true);
      v.setBigUint64(p + 32, ns(st.atimeMs), true);
      v.setBigUint64(p + 40, ns(st.mtimeMs), true);
      v.setBigUint64(p + 48, ns(st.ctimeMs), true);
    } else {
      v.setBigUint64(p + 24, BigInt(st.nlink), true);
      v.setBigUint64(p + 32, BigInt(st.size), true);
      v.setBigUint64(p + 40, ns(st.atimeMs), true);
      v.setBigUint64(p + 48, ns(st.mtimeMs), true);
      v.setBigUint64(p + 56, ns(st.ctimeMs), true);
    }
  }
  const statOf = (f) => (f.kind === 'dir' ? fs.statSync(f.path) : fs.fstatSync(f.host));

  // the scattered buffers of an iovec list
  function iovecs(p, n) {
    const v = dv();
    const out = [];
    for (let i = 0; i < n; i++) out.push(bytes(v.getUint32(p + 8 * i, true), v.getUint32(p + 8 * i + 4, true)));
    return out;
  }
  function readInto(f, list, position) {
    let total = 0;
    for (const b of list) {
      if (!b.length) continue;
      const pos = position === null ? null : position + total;
      const n = fs.readSync(f.host, b, 0, b.length, pos);
      total += n;
      if (n < b.length) break;
    }
    return total;
  }
  function writeFrom(f, list, position) {
    let total = 0;
    for (const b of list) {
      if (!b.length) continue;
      total += fs.writeSync(f.host, b, 0, b.length, position === null ? null : position + total);
    }
    return total;
  }
  function times(st, atim, mtim, flags) {
    const now = Date.now() / 1000;
    const a = flags & FST_ATIM_NOW ? now : flags & FST_ATIM ? Number(atim) / 1e9 : st.atimeMs / 1000;
    const m = flags & FST_MTIM_NOW ? now : flags & FST_MTIM ? Number(mtim) / 1e9 : st.mtimeMs / 1000;
    return [a, m];
  }

  const api = {
    args_get(argv, buf) {
      for (const a of args) {
        u32(argv, buf);
        argv += 4;
        const b = Buffer.from(`${a}\0`);
        bytes(buf, b.length).set(b);
        buf += b.length;
      }
    },
    args_sizes_get(argc, size) {
      u32(argc, args.length);
      u32(size, args.reduce((n, a) => n + Buffer.byteLength(a) + 1, 0));
    },
    environ_get(environ, buf) {
      for (const a of env) {
        u32(environ, buf);
        environ += 4;
        const b = Buffer.from(`${a}\0`);
        bytes(buf, b.length).set(b);
        buf += b.length;
      }
    },
    environ_sizes_get(count, size) {
      u32(count, env.length);
      u32(size, env.reduce((n, a) => n + Buffer.byteLength(a) + 1, 0));
    },
    clock_res_get(id, res) {
      if (id < 0 || id > 3) fail(E.INVAL);
      u64(res, id === 0 ? 1000n : 1n);
    },
    clock_time_get(id, precision, time) {
      switch (id) {
        case 0: u64(time, BigInt(Date.now()) * 1000000n); break;
        case 1: u64(time, process.hrtime.bigint()); break;
        case 2: case 3: {
          const u = process.cpuUsage();
          u64(time, BigInt(u.user + u.system) * 1000n);
          break;
        }
        default: fail(E.INVAL);
      }
    },
    fd_advise(fd) { fdOf(fd, R.ADVISE); },
    fd_allocate(fd, offset, len) {
      const f = fdOf(fd, R.ALLOCATE);
      if (f.kind !== 'file') fail(E.BADF);
      const size = BigInt(fs.fstatSync(f.host).size);
      if (offset + len > size) hostCall(() => fs.ftruncateSync(f.host, Number(offset + len)));
    },
    fd_close(fd) {
      const f = fdOf(fd);
      if (f.kind === 'file') hostCall(() => fs.closeSync(f.host));
      fds.delete(fd);
    },
    fd_datasync(fd) {
      const f = fdOf(fd, R.DATASYNC);
      if (f.kind === 'file') hostCall(() => fs.fdatasyncSync(f.host));
    },
    fd_sync(fd) {
      const f = fdOf(fd, R.SYNC);
      if (f.kind === 'file') hostCall(() => fs.fsyncSync(f.host));
    },
    fd_fdstat_get(fd, p) {
      const f = fdOf(fd);
      const v = dv();
      v.setUint8(p, f.type);
      v.setUint16(p + 2, f.append ? FDFLAG_APPEND : 0, true);
      v.setBigUint64(p + 8, f.base, true);
      v.setBigUint64(p + 16, f.inherit, true);
    },
    fd_fdstat_set_flags(fd, flags) {
      const f = fdOf(fd, R.FDSTAT_SET_FLAGS);
      if (flags & ~FDFLAG_APPEND) fail(E.NOTSUP);
      f.append = !!(flags & FDFLAG_APPEND);
    },
    fd_fdstat_set_rights(fd, base, inherit) {
      const f = fdOf(fd);
      if ((f.base | base) !== f.base || (f.inherit | inherit) !== f.inherit) fail(E.NOTCAPABLE);
      f.base = base;
      f.inherit = inherit;
    },
    fd_filestat_get(fd, p) {
      const f = fdOf(fd, R.FILESTAT_GET);
      writeFilestat(p, hostCall(() => statOf(f)));
    },
    fd_filestat_set_size(fd, size) {
      const f = fdOf(fd, R.FILESTAT_SET_SIZE);
      if (f.kind !== 'file') fail(E.BADF);
      hostCall(() => fs.ftruncateSync(f.host, Number(size)));
    },
    fd_filestat_set_times(fd, atim, mtim, flags) {
      const f = fdOf(fd, R.FILESTAT_SET_TIMES);
      hostCall(() => {
        const [a, m] = times(statOf(f), atim, mtim, flags);
        if (f.kind === 'dir') fs.utimesSync(f.path, a, m);
        else fs.futimesSync(f.host, a, m);
      });
    },
    fd_pread(fd, iovs, n, offset, nread) {
      const f = fdOf(fd, R.READ | R.SEEK);
      if (f.kind === 'dir') fail(E.ISDIR);
      if (f.kind !== 'file') fail(E.SPIPE);
      u32(nread, hostCall(() => readInto(f, iovecs(iovs, n), Number(offset))));
    },
    fd_pwrite(fd, iovs, n, offset, nwritten) {
      const f = fdOf(fd, R.WRITE | R.SEEK);
      if (f.kind === 'dir') fail(E.ISDIR);
      if (f.kind !== 'file') fail(E.SPIPE);
      u32(nwritten, hostCall(() => writeFrom(f, iovecs(iovs, n), Number(offset))));
    },
    fd_prestat_get(fd, p) {
      const f = fdOf(fd);
      if (!f.preopen) fail(E.BADF);
      dv().setUint8(p, 0);
      u32(p + 4, Buffer.byteLength(f.name));
    },
    fd_prestat_dir_name(fd, p, n) {
      const f = fdOf(fd);
      if (!f.preopen) fail(E.BADF);
      const b = Buffer.from(f.name);
      if (n < b.length) fail(E.NAMETOOLONG);
      bytes(p, b.length).set(b);
    },
    fd_read(fd, iovs, n, nread) {
      const f = fdOf(fd, R.READ);
      if (f.kind === 'dir') fail(E.ISDIR);
      const got = hostCall(() => readInto(f, iovecs(iovs, n), f.pos));
      if (f.pos !== null) f.pos += got;
      u32(nread, got);
    },
    fd_write(fd, iovs, n, nwritten) {
      const f = fdOf(fd, R.WRITE);
      if (f.kind === 'dir') fail(E.ISDIR);
      if (f.append && f.kind === 'file') f.pos = fs.fstatSync(f.host).size;
      const put = hostCall(() => writeFrom(f, iovecs(iovs, n), f.pos));
      if (f.pos !== null) f.pos += put;
      u32(nwritten, put);
    },
    fd_readdir(fd, buf, len, cookie, bufused) {
      const f = dirOf(fd, R.READDIR);
      const names = hostCall(() => fs.readdirSync(f.path));
      const out = [];
      let size = 0;
      for (let i = Number(cookie); i < names.length && size < len; i++) {
        const name = Buffer.from(names[i]);
        let st;
        try {
          st = fs.lstatSync(`${f.path}/${names[i]}`);
        } catch {
          st = null;
        }
        const head = new DataView(new ArrayBuffer(24));
        head.setBigUint64(0, BigInt(i + 1), true);
        head.setBigUint64(8, st ? BigInt(st.ino) : 0n, true);
        head.setUint32(16, name.length, true);
        head.setUint8(20, st ? fileType(st) : FT.UNKNOWN);
        const entry = Buffer.concat([Buffer.from(head.buffer), name]);
        out.push(entry);
        size += entry.length;
      }
      const all = Buffer.concat(out).subarray(0, len);
      bytes(buf, all.length).set(all);
      u32(bufused, all.length);
    },
    fd_renumber(from, to) {
      const f = fdOf(from);
      const old = fdOf(to);
      if (old.kind === 'file') hostCall(() => fs.closeSync(old.host));
      fds.set(to, f);
      fds.delete(from);
    },
    fd_seek(fd, offset, whence, newOffset) {
      const f = fdOf(fd, offset === 0n && whence === (unstable ? 0 : 1) ? R.TELL : R.SEEK);
      if (f.kind === 'dir') fail(E.BADF);
      if (f.kind !== 'file') fail(E.SPIPE);
      const w = unstable ? [1, 2, 0][whence] : whence;   // unstable: CUR, END, SET
      let base;
      if (w === 0) base = 0;
      else if (w === 1) base = f.pos;
      else if (w === 2) base = hostCall(() => fs.fstatSync(f.host).size);
      else fail(E.INVAL);
      const pos = BigInt(base) + offset;
      if (pos < 0n) fail(E.INVAL);
      f.pos = Number(pos);
      u64(newOffset, pos);
    },
    fd_tell(fd, p) {
      const f = fdOf(fd, R.TELL);
      if (f.kind !== 'file') fail(f.kind === 'dir' ? E.BADF : E.SPIPE);
      u64(p, f.pos);
    },
    path_create_directory(fd, p, n) {
      const path = resolve(fd, p, n, R.PATH_CREATE_DIRECTORY);
      hostCall(() => fs.mkdirSync(path));
    },
    path_filestat_get(fd, flags, p, n, buf) {
      const path = resolve(fd, p, n, R.PATH_FILESTAT_GET);
      writeFilestat(buf, hostCall(() => (flags & LOOKUP_SYMLINK_FOLLOW ? fs.statSync(path) : fs.lstatSync(path))));
    },
    path_filestat_set_times(fd, flags, p, n, atim, mtim, fst) {
      const path = resolve(fd, p, n, R.PATH_FILESTAT_SET_TIMES);
      hostCall(() => {
        const st = flags & LOOKUP_SYMLINK_FOLLOW ? fs.statSync(path) : fs.lstatSync(path);
        const [a, m] = times(st, atim, mtim, fst);
        if (flags & LOOKUP_SYMLINK_FOLLOW) fs.utimesSync(path, a, m);
        else fs.lutimesSync(path, a, m);
      });
    },
    path_link(oldFd, oldFlags, op, on, newFd, np, nn) {
      const from = resolve(oldFd, op, on, R.PATH_LINK_SOURCE), to = resolve(newFd, np, nn, R.PATH_LINK_TARGET);
      hostCall(() => fs.linkSync(from, to));
    },
    path_open(dirfd, dirflags, p, n, oflags, rightsBase, rightsInheriting, fdflags, out) {
      let need = R.PATH_OPEN;
      if (oflags & OFLAG_CREAT) need |= R.PATH_CREATE_FILE;
      if (oflags & OFLAG_TRUNC) need |= R.PATH_FILESTAT_SET_SIZE;
      const dir = dirOf(dirfd, need);
      if (((rightsBase | rightsInheriting) & dir.inherit) !== (rightsBase | rightsInheriting)) fail(E.NOTCAPABLE);
      const path = resolve(dirfd, p, n);
      const st = (() => {
        try {
          return fs.statSync(path);
        } catch {
          return null;
        }
      })();
      if (oflags & OFLAG_DIRECTORY && st && !st.isDirectory()) fail(E.NOTDIR);
      if (st && st.isDirectory()) {
        if (oflags & (OFLAG_CREAT | OFLAG_EXCL)) fail(oflags & OFLAG_EXCL ? E.EXIST : E.ISDIR);
        if (oflags & OFLAG_TRUNC) fail(E.ISDIR);
        u32(out, newFd({ kind: 'dir', path, type: FT.DIR, base: rightsBase & RIGHTS_DIR, inherit: rightsInheriting & (RIGHTS_DIR | RIGHTS_FILE) }));
        return;
      }
      if (oflags & OFLAG_DIRECTORY) fail(E.NOENT);
      // uvwasi's choice of read and write from the rights asked for
      const read = (rightsBase & (R.READ | R.READDIR)) !== 0n;
      const write = (rightsBase & (R.DATASYNC | R.WRITE | R.ALLOCATE | R.FILESTAT_SET_SIZE)) !== 0n;
      let flags = write ? (read ? fs.constants.O_RDWR : fs.constants.O_WRONLY) : fs.constants.O_RDONLY;
      if (oflags & OFLAG_CREAT) flags |= fs.constants.O_CREAT;
      if (oflags & OFLAG_EXCL) flags |= fs.constants.O_EXCL;
      if (oflags & OFLAG_TRUNC) flags |= fs.constants.O_TRUNC;
      const host = hostCall(() => fs.openSync(path, flags, 0o666));
      let base = rightsBase & RIGHTS_FILE;
      if (!write) base &= ~R.WRITE;
      if (!read) base &= ~R.READ;
      u32(out, newFd({ kind: 'file', host, path, type: FT.FILE, pos: 0, append: !!(fdflags & FDFLAG_APPEND), base, inherit: 0n }));
    },
    path_readlink(fd, p, n, buf, len, used) {
      const path = resolve(fd, p, n, R.PATH_READLINK);
      const b = Buffer.from(hostCall(() => fs.readlinkSync(path)));
      const k = Math.min(b.length, len);
      bytes(buf, k).set(b.subarray(0, k));
      u32(used, k);
    },
    path_remove_directory(fd, p, n) {
      const path = resolve(fd, p, n, R.PATH_REMOVE_DIRECTORY);
      hostCall(() => fs.rmdirSync(path));
    },
    path_rename(fd, op, on, newFd, np, nn) {
      const from = resolve(fd, op, on, R.PATH_RENAME_SOURCE), to = resolve(newFd, np, nn, R.PATH_RENAME_TARGET);
      hostCall(() => fs.renameSync(from, to));
    },
    path_symlink(op, on, fd, np, nn) {
      const target = text(op, on);
      if (target.startsWith('/')) fail(E.NOTCAPABLE);
      const to = resolve(fd, np, nn, R.PATH_SYMLINK);
      hostCall(() => fs.symlinkSync(target, to));
    },
    path_unlink_file(fd, p, n) {
      const path = resolve(fd, p, n, R.PATH_UNLINK_FILE);
      hostCall(() => {
        if (fs.lstatSync(path).isDirectory()) fail(E.ISDIR);
        fs.unlinkSync(path);
      });
    },
    poll_oneoff(inp, outp, n, nevents) {
      const v = dv();
      let wait = Infinity;
      const events = [];
      for (let i = 0; i < n; i++) {
        const s = inp + 48 * i;
        const userdata = v.getBigUint64(s, true);
        const tag = v.getUint8(s + 8);
        if (tag === 0) {
          const id = v.getUint32(s + 16, true);
          let timeout = v.getBigUint64(s + 24, true);
          const abs = v.getUint16(s + 40, true) & 1;
          if (abs) {
            const now = id === 0 ? BigInt(Date.now()) * 1000000n : process.hrtime.bigint();
            timeout = timeout > now ? timeout - now : 0n;
          }
          wait = Math.min(wait, Number(timeout) / 1e6);
          events.push({ userdata, type: 0, timeout: Number(timeout) / 1e6 });
        } else {
          events.push({ userdata, type: tag, now: true });
        }
      }
      const ready = events.filter((e) => e.now);
      if (!ready.length && wait > 0 && wait !== Infinity)
        Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, wait);
      const fired = ready.length ? ready : events.filter((e) => e.type === 0 && e.timeout <= wait);
      fired.forEach((e, i) => {
        const o = outp + 32 * i;
        v.setBigUint64(o, e.userdata, true);
        v.setUint16(o + 8, 0, true);
        v.setUint8(o + 10, e.type);
        v.setBigUint64(o + 16, 0n, true);
        v.setUint16(o + 24, 0, true);
      });
      u32(nevents, fired.length);
    },
    proc_exit(code) {
      process.exit(code);
    },
    proc_raise(sig) {
      process.kill(process.pid, sig);
    },
    random_get(p, n) {
      require('crypto').randomFillSync(bytes(p, n));
    },
    sched_yield() {},
    sock_accept() { fail(E.NOTSUP); },
    sock_recv() { fail(E.NOTSUP); },
    sock_send() { fail(E.NOTSUP); },
    sock_shutdown() { fail(E.NOTSUP); },
  };

  // each call answers an errno; the names and lengths are Node's
  const wrap = {};
  for (const name of Object.keys(api)) {
    const f = api[name];
    const call = {
      [name](...a) {
        try {
          f(...a);
          return E.SUCCESS;
        } catch (e) {
          if (e instanceof WasiError) return e.errno;
          if (e instanceof RangeError) return E.FAULT;   // a DataView past the memory's end
          throw e;
        }
      },
    }[name];
    Object.defineProperty(call, 'length', { value: f.length });
    wrap[name] = call.bind(null);
  }
  wrap._setMemory = (m) => {
    if (!(m instanceof WebAssembly.Memory))
      throw internal.codeError(TypeError, 'ERR_INVALID_ARG_TYPE', '"instance.exports.memory" property must be a WebAssembly.Memory object');
    memory = m;
  };
  return wrap;
}

function wasiReturnOnProcExit(rval) {
  this[kExitCode] = rval;
  throw kExitCode;
}

class WASI {
  constructor(options = {}) {
    validateObject(options, 'options');
    validateString(options.version, 'options.version');
    let unstable;
    switch (options.version) {
      case 'unstable': unstable = true; this[kBindingName] = 'wasi_unstable'; break;
      case 'preview1': unstable = false; this[kBindingName] = 'wasi_snapshot_preview1'; break;
      default: throw new ERR_INVALID_ARG_VALUE('options.version', options.version, 'unsupported WASI version');
    }
    if (options.args !== undefined) validateArray(options.args, 'options.args');
    const args = (options.args || []).map(String);
    const env = [];
    if (options.env !== undefined) {
      validateObject(options.env, 'options.env');
      for (const [key, value] of Object.entries(options.env)) {
        if (value !== undefined) env.push(`${key}=${value}`);
      }
    }
    const preopens = [];
    if (options.preopens !== undefined) {
      validateObject(options.preopens, 'options.preopens');
      for (const [key, value] of Object.entries(options.preopens)) preopens.push(String(key), String(value));
    }
    const { stdin = 0, stdout = 1, stderr = 2 } = options;
    validateInt32(stdin, 'options.stdin', 0);
    validateInt32(stdout, 'options.stdout', 0);
    validateInt32(stderr, 'options.stderr', 0);
    const wrap = wasiApi(args, env, preopens, [stdin, stdout, stderr], unstable);
    let returnOnExit = true;
    if (options.returnOnExit !== undefined) {
      validateBoolean(options.returnOnExit, 'options.returnOnExit');
      returnOnExit = options.returnOnExit;
    }
    if (returnOnExit) wrap.proc_exit = wasiReturnOnProcExit.bind(this);
    this[kSetMemory] = wrap._setMemory;
    delete wrap._setMemory;
    this.wasiImport = wrap;
    this[kStarted] = false;
    this[kExitCode] = 0;
    this[kInstance] = undefined;
  }

  finalizeBindings(instance, { memory = instance?.exports?.memory } = {}) {
    if (this[kStarted]) throw new ERR_WASI_ALREADY_STARTED();
    validateObject(instance, 'instance');
    validateObject(instance.exports, 'instance.exports');
    this[kSetMemory](memory);
    this[kInstance] = instance;
    this[kStarted] = true;
  }

  start(instance) {
    this.finalizeBindings(instance);
    const { _start, _initialize } = this[kInstance].exports;
    validateFunction(_start, 'instance.exports._start');
    validateUndefined(_initialize, 'instance.exports._initialize');
    try {
      _start();
    } catch (err) {
      if (err !== kExitCode) throw err;
    }
    return this[kExitCode];
  }

  initialize(instance) {
    this.finalizeBindings(instance);
    const { _start, _initialize } = this[kInstance].exports;
    validateUndefined(_start, 'instance.exports._start');
    if (_initialize !== undefined) {
      validateFunction(_initialize, 'instance.exports._initialize');
      _initialize();
    }
  }

  getImportObject() {
    return { [this[kBindingName]]: this.wasiImport };
  }
}

module.exports = { WASI };
