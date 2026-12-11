// node:worker_threads. A Worker is a node run of its own on a thread of its
// own (src/core/nxsh_worker.cpp), with a copy of the shell; its messages
// and the ports between threads are internal/worker_messaging's. In a
// Worker, bootstrap.js has put what its parent sent in internal.worker.
'use strict';

const EventEmitter = require('events');
const path = require('path');
const { Readable } = require('stream');
const { Buffer } = require('buffer');
const messaging = internal.load('internal_worker_messaging');

const nx = internal.nx;
const { encode, decode, watch, remotes, kPull, kDrain } = messaging;
const self = internal.worker || null;
const SHARE_ENV = Symbol.for('nodejs.worker_threads.SHARE_ENV');
const environmentData = self ? new Map(self.init.environmentData) : new Map();

const codeError = internal.codeError;
const errorNames = new Set(['Error', 'EvalError', 'RangeError', 'ReferenceError', 'SyntaxError', 'TypeError', 'URIError']);

// A Worker's uncaught error, as its parent sees it: the same class (a
// built-in one), message, stack and own properties.
function rebuildError(p) {
  if (!p.error) return p.value;
  const Ctor = errorNames.has(p.name) ? globalThis[p.name] : Error;
  const e = Object.create(Ctor.prototype);
  Object.defineProperty(e, 'message', { value: p.message, writable: true, configurable: true, enumerable: false });
  Object.defineProperty(e, 'stack', { value: p.stack, writable: true, configurable: true, enumerable: false });
  if (p.name !== Ctor.name && p.name !== undefined) Object.defineProperty(e, 'name', { value: p.name, writable: true, configurable: true, enumerable: false });
  Object.assign(e, p.props);
  return e;
}

const kLimits = Symbol('kLimits');

class Worker extends EventEmitter {
  #tid = -1;
  #ctrl = 0;
  #port = null;
  #refed = false;
  #exited = false;
  #waiters = [];
  #options;
  #stdout;
  #stderr;

  constructor(filename, options = {}) {
    super();
    let code = null;
    let file = null;
    if (options === null || typeof options !== 'object') options = {};
    const { argv, execArgv, env, workerData, transferList, resourceLimits, name } = options;
    if (options.eval) {
      if (typeof filename !== 'string') {
        throw codeError(TypeError, 'ERR_INVALID_ARG_VALUE', `The property 'options.eval' must be false when 'filename' is not a string. Received ${internal.inspect(options.eval)}`);
      }
      code = filename;
    } else if (filename instanceof URL || (typeof filename === 'string' && /^(file|data):/i.test(filename))) {
      const url = new URL(filename);
      if (url.protocol === 'data:') {
        const comma = url.pathname.indexOf(',');
        const head = url.pathname.slice(0, comma);
        const body = url.pathname.slice(comma + 1);
        code = /;base64$/i.test(head) ? Buffer.from(decodeURIComponent(body), 'base64').toString() : decodeURIComponent(body);
      } else if (url.protocol === 'file:') {
        file = require('url').fileURLToPath(url);
      } else {
        throw codeError(TypeError, 'ERR_WORKER_UNSUPPORTED_PROTOCOL', `The worker script or module filename must be an absolute path or a relative path starting with './' or '../'. Received "${url.href}"`);
      }
    } else if (typeof filename === 'string') {
      if (!path.isAbsolute(filename) && !/^\.\.?[\\/]/.test(filename)) {
        throw codeError(TypeError, 'ERR_WORKER_PATH', `The worker script or module filename must be an absolute path or a relative path starting with './' or '../'. Received "${filename}"`);
      }
      file = path.resolve(filename);
    } else {
      throw internal.argTypeError('filename', ['string', 'an instance of URL'], filename);
    }
    if (argv !== undefined && !Array.isArray(argv)) throw internal.argTypeError('options.argv', 'Array', argv);
    if (execArgv !== undefined && !Array.isArray(execArgv)) throw internal.argTypeError('options.execArgv', 'Array', execArgv);
    if (env !== undefined && env !== null && env !== SHARE_ENV && typeof env !== 'object') {
      throw internal.argTypeError('options.env', ['object', 'undefined', 'null', 'worker_threads.SHARE_ENV'], env);
    }
    this.#options = options;
    const limits = {
      maxYoungGenerationSizeMb: -1, maxOldGenerationSizeMb: -1, codeRangeSizeMb: -1, stackSizeMb: 4,
    };
    if (resourceLimits && typeof resourceLimits === 'object') {
      for (const k of Object.keys(limits)) if (typeof resourceLimits[k] === 'number' && resourceLimits[k] > 0) limits[k] = resourceLimits[k];
    }
    this[kLimits] = limits;

    const envCopy = {};
    const from = env && env !== SHARE_ENV ? env : process.env;
    for (const k of Object.keys(from)) envCopy[k] = `${from[k]}`;
    const init = {
      code,
      filename: file,
      argv: (argv || []).map((a) => `${a}`),
      execArgv: execArgv ? execArgv.map((a) => `${a}`) : process.execArgv.slice(),
      env: envCopy,
      environmentData,
      workerData,
      resourceLimits: limits,
      name: typeof name === 'string' ? name : '',
      dataUrl: code !== null && !options.eval,
    };
    // the control port first: the loop takes what came by id, and a
    // Worker's output goes before the messages it sent after it
    const [ctrl, workerCtrl] = nx.portPair();
    const [port, workerPort] = nx.portPair();
    let w;
    try {
      w = encode(init, transferList);
    } catch (err) {
      for (const id of [port, workerPort, ctrl, workerCtrl]) nx.portClose(id);
      throw err;
    }
    nx.portPost(ctrl, 6, w.bytes, w.sabs, w.ports);
    nx.portSend(workerPort);
    nx.portSend(workerCtrl);
    this.#ctrl = ctrl;
    this.#port = messaging.MessagePort._fromRemote(port);
    this.#port.on('message', (data) => this.emit('message', data));
    this.#port.on('messageerror', (err) => this.emit('messageerror', err));
    this.#port.unref();
    this.#stdout = new Readable({ read() {} });
    this.#stderr = new Readable({ read() {} });
    watch(ctrl, { [kPull]: () => this.#pull() });
    this.#tid = nx.workerStart(workerCtrl, workerPort, process.cwd(), limits.stackSizeMb);
    internal.ref();
    this.#refed = true;
    Object.defineProperty(this, 'performance', {
      value: { eventLoopUtilization() { return { idle: 0, active: 0, utilization: 0 }; } },
      enumerable: true, configurable: true, writable: true,
    });
  }

  #pull() {
    for (;;) {
      const m = nx.portTake(this.#ctrl);
      if (m === undefined) return;
      if (m === null) {
        remotes.delete(this.#ctrl);
        internal.enqueue(() => this.#onExit(1));
        return;
      }
      internal.enqueue(() => this.#onControl(m[0], m[1], m[2], m[3]));
    }
  }

  #onControl(kind, bytes, sabs, ports) {
    if (this.#exited) return;
    switch (kind) {
      case 1:
      case 2: {
        const data = Buffer.from(bytes);
        const wanted = kind === 1 ? this.#options.stdout : this.#options.stderr;
        if (wanted) (kind === 1 ? this.#stdout : this.#stderr).push(data);
        else (kind === 1 ? process.stdout : process.stderr).write(data);
        break;
      }
      case 3:
        this.emit('error', rebuildError(decode(bytes, sabs, ports).data));
        break;
      case 4:
        this.#onExit(Number(Buffer.from(bytes).toString()));
        break;
      case 5:
        this.emit('online');
        break;
    }
  }

  // It ended: the messages it sent first, then 'exit'.
  #onExit(code) {
    if (this.#exited) return;
    this.#exited = true;
    this.#port[kDrain]();
    this.#port.close();
    if (this.#refed) {
      internal.unref();
      this.#refed = false;
    }
    this.#tid = -1;
    this[kLimits] = {};
    this.#stdout.push(null);
    this.#stderr.push(null);
    this.emit('exit', code);
    for (const w of this.#waiters.splice(0)) w(code);
  }

  postMessage(...args) {
    if (this.#exited) return;
    this.#port.postMessage(...args);
  }

  terminate(callback) {
    if (typeof callback === 'function') {
      process.emitWarning('Passing a callback to worker.terminate() is deprecated. It returns a Promise instead.', 'DeprecationWarning', 'DEP0132');
      if (this.#exited) process.nextTick(callback, null, 1);
      else this.once('exit', (code) => process.nextTick(callback, null, code));
    }
    if (this.#exited) return Promise.resolve();
    return new Promise((resolve) => {
      this.#waiters.push(resolve);
      nx.workerStop(this.#tid);
    });
  }

  ref() {
    if (!this.#exited && !this.#refed) {
      internal.ref();
      this.#refed = true;
    }
  }

  unref() {
    if (this.#refed) {
      internal.unref();
      this.#refed = false;
    }
  }

  get threadId() { return this.#tid; }
  get resourceLimits() { return this[kLimits]; }
  get stdin() { return null; }
  get stdout() { return this.#stdout; }
  get stderr() { return this.#stderr; }

  getHeapSnapshot() {
    return Promise.reject(codeError(Error, this.#exited ? 'ERR_WORKER_NOT_RUNNING' : 'ERR_FEATURE_UNAVAILABLE_ON_PLATFORM',
      this.#exited ? 'Worker instance not running' : "Heap snapshots are not available in OpenCodeNX's node"));
  }

  [Symbol.asyncDispose]() { return this.terminate(); }
}
Object.defineProperty(Worker.prototype, kLimits, { value: undefined, writable: true });

// In a Worker: the port to its parent.
let parentPort = null;
if (self) {
  parentPort = messaging.MessagePort._fromRemote(self.port);
}

// postMessageToThread: Node's 'workerMessage' between any two threads; here
// a thread reaches only itself, which Node refuses too.
async function postMessageToThread(threadId) {
  if (threadId === (self ? self.threadId : 0)) {
    throw codeError(Error, 'ERR_WORKER_MESSAGING_SAME_THREAD', 'Cannot sent a message to the same thread');
  }
  throw codeError(Error, 'ERR_WORKER_MESSAGING_FAILED', 'Cannot find the destination thread or listener');
}

module.exports = {
  isInternalThread: false,
  isMainThread: !self,
  MessagePort: messaging.MessagePort,
  MessageChannel: messaging.MessageChannel,
  markAsUncloneable: messaging.markAsUncloneable,
  markAsUntransferable: messaging.markAsUntransferable,
  isMarkedAsUntransferable: messaging.isMarkedAsUntransferable,
  moveMessagePortToContext: messaging.moveMessagePortToContext,
  receiveMessageOnPort: messaging.receiveMessageOnPort,
  resourceLimits: self ? self.init.resourceLimits : {},
  postMessageToThread,
  threadId: self ? self.threadId : 0,
  threadName: self ? self.init.name : '',
  SHARE_ENV,
  Worker,
  parentPort,
  workerData: self ? self.init.workerData : null,
  BroadcastChannel: messaging.BroadcastChannel,
  setEnvironmentData(key, value) {
    if (value === undefined) environmentData.delete(key);
    else environmentData.set(key, value);
  },
  getEnvironmentData(key) { return environmentData.get(key); },
};
