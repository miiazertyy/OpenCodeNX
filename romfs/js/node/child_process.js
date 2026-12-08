// node:child_process on the console's shell: every command runs in nxsh
// (its builtins: ls, git, curl, node...), which takes the whole input and
// gives the whole output. The asynchronous forms run from the event loop.
'use strict';

const { Buffer } = require('buffer');
const EventEmitter = require('events');
const { Readable, Writable } = require('stream');
const {
  codes: {
    ERR_INVALID_ARG_TYPE, ERR_INVALID_ARG_VALUE, ERR_CHILD_PROCESS_STDIO_MAXBUFFER, ERR_IPC_CHANNEL_CLOSED,
    ERR_CHILD_PROCESS_IPC_REQUIRED,
  },
  genericNodeError,
} = require('internal/errors');
const { validateString, validateFunction, validateObject, validateArray } = require('internal/validators');

const nx = internal.nx;
let nextPid = 4000 + Math.floor(Math.random() * 1000);

function quote(s) {
  s = `${s}`;
  if (/^[A-Za-z0-9_\-+=.,/:@%^]+$/.test(s)) return s;
  return `'${s.replace(/'/g, `'\\''`)}'`;
}

// What to run: a shell line, with the environment and folder asked for.
function scriptFor(file, args, options) {
  let line = options.shell ? [file, ...args].join(' ') : [file, ...args].map(quote).join(' ');
  if (options.env && typeof options.env === 'object') {
    const cur = nx.env();
    const sets = [];
    for (const [k, v] of Object.entries(options.env)) {
      if (!/^[A-Za-z_][A-Za-z0-9_]*$/.test(k) || v === undefined) continue;
      if (cur[k] !== `${v}`) sets.push(`export ${k}=${quote(v)}`);
    }
    for (const k of Object.keys(cur)) if (!(k in options.env)) sets.push(`unset ${k}`);
    if (sets.length) line = `${sets.join('; ')}; ${line}`;
  }
  if (options.cwd !== undefined && options.cwd !== null) {
    let cwd = options.cwd;
    if (cwd && typeof cwd === 'object' && cwd.href) cwd = require('url').fileURLToPath(cwd);
    validateString(cwd, 'options.cwd');
    const st = nx.stat(cwd, true);
    if (!st || !st.isDir) {
      const err = new Error(`spawn ${file} ENOENT`);
      Object.assign(err, { errno: -2, code: 'ENOENT', syscall: `spawn ${file}`, path: file, spawnargs: args });
      throw err;
    }
    line = `cd ${quote(cwd)} && { ${line}\n}`;
  }
  return line;
}

function inputOf(options) {
  const input = options.input;
  if (input === undefined || input === null) return null;
  if (typeof input === 'string') return Buffer.from(input, options.encoding && options.encoding !== 'buffer' ? options.encoding : 'utf8');
  if (ArrayBuffer.isView(input)) return new Uint8Array(input.buffer, input.byteOffset, input.byteLength);
  throw new ERR_INVALID_ARG_TYPE('options.stdio[0]', ['Buffer', 'TypedArray', 'DataView', 'string'], input);
}

function stdioOf(options) {
  let stdio = options.stdio ?? 'pipe';
  if (typeof stdio === 'string') stdio = [stdio, stdio, stdio];
  return [stdio[0] ?? 'pipe', stdio[1] ?? 'pipe', stdio[2] ?? 'pipe'];
}

// A command the shell does not know: Node's ENOENT.
function notFound(r, file, options) {
  if (options.shell || r.status !== 127) return false;
  const text = Buffer.from(r.stderr).toString();
  return /command not found|not found/.test(text);
}

function run(script, input) {
  return nx.exec(script, input);
}

function normalizeSpawnArgs(file, args, options) {
  validateString(file, 'file');
  if (file.length === 0) throw new ERR_INVALID_ARG_VALUE('file', file, 'cannot be empty');
  if (Array.isArray(args)) args = args.slice();
  else if (args == null) args = [];
  else if (typeof args !== 'object') throw new ERR_INVALID_ARG_TYPE('args', 'object', args);
  else {
    options = args;
    args = [];
  }
  if (options === undefined) options = {};
  else validateObject(options, 'options');
  for (const a of args) {
    if (typeof a !== 'string') throw new ERR_INVALID_ARG_TYPE('args', 'Array', args);
    if (a.includes('\u0000')) throw new ERR_INVALID_ARG_VALUE('args[0]', a, 'must be a string without null bytes');
  }
  return { file, args, options: { ...options } };
}

// ── Synchronous ──

function spawnSync(file, args, options) {
  ({ file, args, options } = normalizeSpawnArgs(file, args, options));
  const stdio = stdioOf(options);
  const pid = nextPid++;
  let r;
  try {
    r = run(scriptFor(file, args, options), inputOf(options));
  } catch (e) {
    if (e && e.code === 'ENOENT') return { error: e, status: null, signal: null, output: null, pid: 0, stdout: null, stderr: null };
    throw e;
  }
  if (notFound(r, file, options)) {
    const err = new Error(`spawnSync ${file} ENOENT`);
    Object.assign(err, { errno: -2, code: 'ENOENT', syscall: `spawnSync ${file}`, path: file, spawnargs: args });
    return { error: err, status: null, signal: null, output: null, pid: 0, stdout: null, stderr: null };
  }
  let out = Buffer.from(r.stdout), err = Buffer.from(r.stderr);
  if (stdio[1] === 'inherit' || stdio[1] === 1) {
    nx.write(1, out);
    out = null;
  }
  if (stdio[2] === 'inherit' || stdio[2] === 2) {
    nx.write(2, err);
    err = null;
  }
  const maxBuffer = options.maxBuffer ?? 1024 * 1024;
  const result = { status: r.status, signal: null, output: [null, out, err], pid, stdout: out, stderr: err };
  if ((out && out.length > maxBuffer) || (err && err.length > maxBuffer)) {
    const e = new Error(`spawnSync ${file} ENOBUFS`);
    Object.assign(e, { errno: -105, code: 'ENOBUFS', syscall: `spawnSync ${file}`, path: file, spawnargs: args });
    result.error = e;
    if (out) result.stdout = result.output[1] = out.subarray(0, maxBuffer);
    if (err) result.stderr = result.output[2] = err.subarray(0, maxBuffer);
  }
  if (options.encoding && options.encoding !== 'buffer') {
    result.output = result.output.map((b) => (b ? b.toString(options.encoding) : b));
    result.stdout = result.output[1];
    result.stderr = result.output[2];
  }
  return result;
}

function checkExecSyncError(ret, args, cmd) {
  let err;
  if (ret.error) {
    err = ret.error;
    Object.assign(err, ret);
  } else if (ret.status !== 0) {
    let msg = 'Command failed: ';
    msg += cmd || args.join(' ');
    if (ret.stderr && ret.stderr.length > 0) msg += `\n${ret.stderr.toString()}`;
    err = genericNodeError(msg, ret);
  }
  return err;
}

function execSync(command, options) {
  validateString(command, 'command');
  options = { ...(options || {}), shell: true };
  const stdio = options.stdio;
  const inheritStderr = !stdio;
  const ret = spawnSync(command, [], options);
  if (inheritStderr && ret.stderr && ret.stderr.length) nx.write(2, ret.stderr);
  const err = checkExecSyncError(ret, [], command);
  if (err) throw err;
  return ret.stdout;
}

function execFileSync(file, args, options) {
  ({ file, args, options } = normalizeSpawnArgs(file, args, options));
  const inheritStderr = !options.stdio;
  const ret = spawnSync(file, args, options);
  if (inheritStderr && ret.stderr && ret.stderr.length) nx.write(2, ret.stderr);
  const errArgs = [options.argv0 || file, ...args];
  const err = checkExecSyncError(ret, errArgs);
  if (err) throw err;
  return ret.stdout;
}

// ── ChildProcess ──

class ChildProcess extends EventEmitter {
  constructor() {
    super();
    this._closesNeeded = 1;
    this._closesGot = 0;
    this.connected = false;
    this.signalCode = null;
    this.exitCode = null;
    this.killed = false;
    this.spawnfile = null;
    this._handle = null;
    this.spawnargs = [];
    this.pid = undefined;
    this.stdin = null;
    this.stdout = null;
    this.stderr = null;
    this.stdio = [null, null, null];
  }
  kill(sig = 'SIGTERM') {
    if (this.exitCode !== null || this.signalCode !== null) return false;
    this.killed = true;
    this._killSignal = sig;
    return true;
  }
  ref() { return this; }
  unref() { return this; }
  send() { throw new ERR_IPC_CHANNEL_CLOSED(); }
  disconnect() { throw new ERR_IPC_CHANNEL_CLOSED(); }
  [Symbol.dispose]() { if (!this.killed) this.kill(); }
}

function spawn(file, args, options) {
  ({ file, args, options } = normalizeSpawnArgs(file, args, options));
  const child = new ChildProcess();
  const stdio = stdioOf(options);
  child.spawnfile = options.shell ? '/bin/sh' : file;
  child.spawnargs = options.shell ? ['/bin/sh', '-c', [file, ...args].join(' ')] : [file, ...args];
  const chunks = [];
  if (stdio[0] === 'pipe' || stdio[0] === 'overlapped') {
    child.stdin = new Writable({
      write(chunk, enc, cb) {
        chunks.push(Buffer.from(chunk, enc));
        cb();
      },
    });
  }
  if (stdio[1] === 'pipe' || stdio[1] === 'overlapped') child.stdout = new Readable({ read() {} });
  if (stdio[2] === 'pipe' || stdio[2] === 'overlapped') child.stderr = new Readable({ read() {} });
  child.stdio = [child.stdin, child.stdout, child.stderr];
  let script;
  try {
    script = scriptFor(file, args, options);
  } catch (e) {
    process.nextTick(() => {
      child.emit('error', e);
      child.emit('close', -2, null);
    });
    return child;
  }
  child.pid = nextPid++;
  process.nextTick(() => child.emit('spawn'));
  internal.ref();
  // Runs once the input written so far is in: on the next turn of the loop.
  const start = () => {
    internal.unref();
    if (child.killed) {
      child.signalCode = child._killSignal || 'SIGTERM';
      finish(null, child.signalCode);
      return;
    }
    let input = chunks.length ? Buffer.concat(chunks) : null;
    if (stdio[0] === 'inherit' && !chunks.length) {
      const all = nx.stdin();
      input = all ? Buffer.from(all) : null;
    }
    let r;
    try {
      r = run(script, input);
    } catch (e) {
      child.emit('error', e);
      return;
    }
    if (notFound(r, file, options)) {
      child.pid = undefined;
      const err = new Error(`spawn ${file} ENOENT`);
      Object.assign(err, { errno: -2, code: 'ENOENT', syscall: `spawn ${file}`, path: file, spawnargs: args });
      child.emit('error', err);
      child.stdout?.push(null);
      child.stderr?.push(null);
      child.emit('close', -2, null);
      return;
    }
    const out = Buffer.from(r.stdout), err = Buffer.from(r.stderr);
    if (stdio[1] === 'inherit' || stdio[1] === 1) nx.write(1, out);
    else if (child.stdout && out.length) child.stdout.push(out);
    if (stdio[2] === 'inherit' || stdio[2] === 2) nx.write(2, err);
    else if (child.stderr && err.length) child.stderr.push(err);
    child.exitCode = r.status;
    finish(r.status, null);
  };
  const finish = (code, signal) => {
    child.emit('exit', code, signal);
    const streams = [child.stdout, child.stderr].filter(Boolean);
    let pending = streams.length;
    const done = () => {
      if (--pending <= 0) child.emit('close', code, signal);
    };
    if (!pending) {
      process.nextTick(() => child.emit('close', code, signal));
      return;
    }
    for (const s of streams) {
      s.once('close', done);
      s.push(null);
      // A stream nobody reads still ends: what is in it is let go.
      if (s.listenerCount('data') === 0 && s.listenerCount('readable') === 0) s.resume();
    }
  };
  internal.enqueue(() => internal.enqueue(start));
  return child;
}

function exec(command, options, callback) {
  if (typeof options === 'function') {
    callback = options;
    options = undefined;
  }
  validateString(command, 'command');
  options = { ...(options || {}), shell: true };
  return execFile(command, [], options, callback);
}

function execFile(file, args, options, callback) {
  if (typeof args === 'function') {
    callback = args;
    args = [];
    options = undefined;
  } else if (typeof options === 'function') {
    callback = options;
    options = undefined;
  }
  if (args != null && !Array.isArray(args) && typeof args === 'object') {
    options = args;
    args = [];
  }
  options = {
    encoding: 'utf8', timeout: 0, maxBuffer: 1024 * 1024, killSignal: 'SIGTERM', cwd: null, env: null, shell: false,
    ...(options || {}),
  };
  if (callback !== undefined) validateFunction(callback, 'callback');
  const child = spawn(file, args || [], { cwd: options.cwd, env: options.env, shell: options.shell, stdio: options.stdio });
  const out = [], err = [];
  let outLen = 0, errLen = 0, ex = null;
  const encoding = options.encoding;
  const cmd = options.shell ? file : [file, ...(args || [])].join(' ');
  child.stdout?.on('data', (c) => {
    outLen += c.length;
    if (outLen > options.maxBuffer) {
      ex ??= new ERR_CHILD_PROCESS_STDIO_MAXBUFFER('stdout');
      out.push(c.subarray(0, c.length - (outLen - options.maxBuffer)));
    } else out.push(c);
  });
  child.stderr?.on('data', (c) => {
    errLen += c.length;
    if (errLen > options.maxBuffer) {
      ex ??= new ERR_CHILD_PROCESS_STDIO_MAXBUFFER('stderr');
      err.push(c.subarray(0, c.length - (errLen - options.maxBuffer)));
    } else err.push(c);
  });
  let called = false;
  const exithandler = (code, signal) => {
    if (called) return;
    called = true;
    if (!callback) return;
    let stdout = Buffer.concat(out), stderr = Buffer.concat(err);
    if (encoding && encoding !== 'buffer' && Buffer.isEncoding(encoding)) {
      stdout = stdout.toString(encoding);
      stderr = stderr.toString(encoding);
    }
    if (!ex && code === 0 && signal === null) {
      callback(null, stdout, stderr);
      return;
    }
    if (!ex) {
      ex = genericNodeError(`Command failed: ${cmd}\n${stderr}`, { code: code < 0 ? code : code, killed: child.killed, signal });
    }
    ex.cmd = cmd;
    ex.stdout = stdout;
    ex.stderr = stderr;
    callback(ex, stdout, stderr);
  };
  child.once('close', exithandler);
  child.once('error', (e) => {
    ex = e;
    if (child.stdout) child.stdout.destroy();
    if (child.stderr) child.stderr.destroy();
    exithandler(e.errno ?? null, null);
  });
  return child;
}

function fork(modulePath, args, options) {
  if (typeof modulePath !== 'string' && !(modulePath && modulePath.href)) {
    throw new ERR_INVALID_ARG_TYPE('modulePath', ['string', 'URL'], modulePath);
  }
  if (args != null && !Array.isArray(args)) {
    options = args;
    args = [];
  }
  options = { ...(options || {}) };
  if (options.stdio && Array.isArray(options.stdio) && !options.stdio.includes('ipc')) {
    throw new ERR_CHILD_PROCESS_IPC_REQUIRED('options.stdio');
  }
  const execArgv = options.execArgv || process.execArgv;
  return spawn(options.execPath || process.execPath, [...execArgv, `${modulePath}`, ...(args || [])], {
    ...options, stdio: 'inherit',
  });
}

const promisifyCustom = Symbol.for('nodejs.util.promisify.custom');
function customPromiseExecFunction(orig) {
  return (...args) => {
    let resolve, reject;
    const promise = new Promise((res, rej) => {
      resolve = res;
      reject = rej;
    });
    promise.child = orig(...args, (err, stdout, stderr) => {
      if (err !== null) {
        err.stdout = stdout;
        err.stderr = stderr;
        reject(err);
      } else {
        resolve({ stdout, stderr });
      }
    });
    return promise;
  };
}
Object.defineProperty(exec, promisifyCustom, { enumerable: false, value: customPromiseExecFunction(exec) });
Object.defineProperty(execFile, promisifyCustom, { enumerable: false, value: customPromiseExecFunction(execFile) });

module.exports = {
  _forkChild() {},
  ChildProcess,
  exec,
  execFile,
  execFileSync,
  execSync,
  fork,
  spawn,
  spawnSync,
};
void validateArray;
