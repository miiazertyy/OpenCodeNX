// MessageChannel, MessagePort, BroadcastChannel and MessageEvent: a message
// is a structured clone, delivered from the loop as Node delivers it;
// `port.on('message', fn)` hands fn the data, as Node's NodeEventTarget
// does, and a started port keeps the process alive. Between two ports of one
// thread the clone is passed as it is. A port whose other end is in another
// thread (a Worker's, or one that was sent there) is remote: its messages go
// through nxsh_worker.cpp, written in V8's serialization, with the
// SharedArrayBuffers they share and the ports they move.
'use strict';

const nx = internal.nx;
const { Event, EventTarget, NodeEventTarget, DOMException, kHybridDispatch, kCreateEvent } = internal.load('internal_event_target');
const kDeliver = Symbol('kDeliver');
const kPull = Symbol('kPull');
const kDrain = Symbol('kDrain');
const kRemote = Symbol('kRemote');

const { cloneValue, kTransfer, kDetached, untransferable, uncloneable } = internal.load('internal_clone');
const { serdes: { Serializer, Deserializer }, kHostObject } = require('internal/v8_binding');
const { Buffer } = require('buffer');

// ── Messages between threads ──

// The handlers of the ports this thread owns in nxsh_worker.cpp, by id: a
// MessagePort, a BroadcastChannel or a Worker's control port, each with
// [kPull]() to take what came. The loop asks at each turn.
const remotes = new Map();
let polling = false;
function watch(id, handler) {
  remotes.set(id, handler);
  if (polling) return;
  polling = true;
  const previousPoll = internal.onPoll;
  internal.onPoll = () => {
    if (previousPoll) previousPoll();
    if (!remotes.size) return;
    for (const ready of nx.portReady()) {
      const h = remotes.get(ready);
      if (h) h[kPull]();
    }
  };
}

let BlobModule;
const blobs = () => BlobModule || (BlobModule = require('internal/blob'));

class WireSerializer extends Serializer {
  constructor(sabs, ports) {
    super();
    this.sabs = sabs;
    this.ports = ports;
  }
  [kHostObject](o) {
    return this.ports.has(o) || (o.constructor && (o.constructor.name === 'Blob' || o.constructor.name === 'File') && blobs().isBlob(o));
  }
  _writeHostObject(o) {
    if (this.ports.has(o)) {
      this.writeUint32(0);
      this.writeUint32(this.ports.get(o));
      return;
    }
    const { File } = blobs();
    const file = o instanceof File;
    this.writeUint32(file ? 2 : 1);
    this.writeValue({ type: o.type, bytes: o[blobs().kHandle], name: file ? o.name : undefined, lastModified: file ? o.lastModified : undefined });
  }
  _getSharedArrayBufferId(sab) {
    let i = this.sabs.indexOf(sab);
    if (i < 0) i = this.sabs.push(sab) - 1;
    return i;
  }
}
WireSerializer.prototype._getDataCloneError = function DataCloneError(message) {
  return new DOMException(message, 'DataCloneError');
};

class WireDeserializer extends Deserializer {
  constructor(bytes, ports) {
    super(bytes);
    this.ports = ports;
  }
  [kHostObject]() { return true; }   // takes SharedArrayBuffers
  _readHostObject() {
    const tag = this.readUint32();
    if (tag === 0) return this.ports[this.readUint32()];
    const { type, bytes, name, lastModified } = this.readValue();
    const { Blob, File } = blobs();
    return tag === 2 ? new File([bytes], name, { type, lastModified }) : new Blob([bytes], { type });
  }
}

// A value for another thread: { bytes, sabs, ports (ids) }. Ports in the
// message are moved: one with its other end here becomes remote first.
function encode(value, transfer, forMessage = true) {
  const moved = new Map();
  const data = cloneValue(value, transfer, forMessage, moved);
  const sabs = [];
  const portIndex = new Map();
  const ids = [];
  for (const port of moved.values()) {
    portIndex.set(port, ids.length);
    ids.push(MessagePort[kRemote](port));
  }
  const ser = new WireSerializer(sabs, portIndex);
  ser.writeHeader();
  ser.writeValue(data);
  return { bytes: ser.releaseBuffer(), sabs, ports: ids };
}

// What came: { data, ports }, the ports given (claimed) here.
function decode(bytes, sabs, portIds) {
  const ports = portIds.map((id) => MessagePort._fromRemote(id));
  const des = new WireDeserializer(Buffer.from(bytes), ports);
  sabs.forEach((sab, i) => { if (sab) des.transferArrayBuffer(i, sab); });
  des.readHeader();
  return { data: des.readValue(), ports };
}

class MessageEvent extends Event {
  #data; #origin; #lastEventId; #source; #ports;
  constructor(type, options = {}) {
    super(type, options);
    this.#data = options.data === undefined ? null : options.data;
    this.#origin = options.origin === undefined ? '' : `${options.origin}`;
    this.#lastEventId = options.lastEventId === undefined ? '' : `${options.lastEventId}`;
    this.#source = options.source === undefined ? null : options.source;
    this.#ports = Object.freeze([...(options.ports || [])]);
  }
  get data() { return this.#data; }
  get origin() { return this.#origin; }
  get lastEventId() { return this.#lastEventId; }
  get source() { return this.#source; }
  get ports() { return this.#ports; }
}
Object.defineProperty(MessageEvent.prototype, Symbol.toStringTag, { value: 'MessageEvent', configurable: true });

// postMessage's second argument: a transfer list, or { transfer }.
function transferList(transfer) {
  if (transfer !== undefined && transfer !== null && typeof transfer === 'object' && typeof transfer[Symbol.iterator] !== 'function') {
    transfer = transfer.transfer;
  }
  if (transfer !== undefined && transfer !== null && typeof transfer[Symbol.iterator] !== 'function') {
    throw internal.argTypeError('transfer', 'an iterable', transfer);
  }
  return transfer;
}

// The clone of a message and the ports it moves, as the other side sees them.
function cloneMessage(value, transfer) {
  transfer = transferList(transfer);
  const moved = new Map();
  const data = cloneValue(value, transfer, true, moved);
  return { data, ports: [...moved.values()] };
}

class MessagePort extends NodeEventTarget {
  #queue = [];
  #started = false;
  #closed = false;
  #refed = false;
  #wantRef = true;
  #scheduled = 0;   // deliveries queued on the loop
  #other = null;
  #remote = 0;      // its id in nxsh_worker.cpp, when its other end may be in another thread
  #detached = false;
  #handlers = { message: null, messageerror: null };

  static [Symbol.hasInstance](v) {
    return v !== null && typeof v === 'object' && kDeliver in v;
  }

  constructor(key) {
    if (key !== kDeliver) throw internal.codeError(TypeError, 'ERR_CONSTRUCT_CALL_INVALID', 'Constructor cannot be called');
    super();
  }

  static _entangle(a, b) {
    a.#other = b;
    b.#other = a;
  }

  // A remote port's other end, which took it to another thread.
  static [kRemote](port) {
    let id = port.#remote;
    if (id) {
      remotes.delete(id);
      // what it took and had not delivered goes back first, in order
      for (let i = port.#queue.length - 1; i >= 0; i--) {
        const m = port.#queue[i];
        if (m.error) continue;
        const w = encode(m.data, m.ports);
        nx.portUnshift(id, 0, w.bytes, w.sabs, w.ports);
      }
      nx.portSend(id);
    } else {
      // its other end is here: the two become remote ends of a new channel
      const [a, b] = nx.portPair();
      for (const m of port.#queue) {
        const w = encode(m.data, m.ports);
        nx.portPost(a, 0, w.bytes, w.sabs, w.ports);
      }
      const other = port.#other;
      if (other && !other.#closed) {
        other.#other = null;
        other.#remote = a;
        watch(a, other);
      } else {
        nx.portClose(a);
      }
      nx.portSend(b);
      id = b;
    }
    port.#queue = [];
    port.#remote = 0;
    port.#other = null;
    port.#detached = true;
    port.#closed = true;
    return id;
  }

  // A port that came from another thread.
  static _fromRemote(id) {
    const port = new MessagePort(kDeliver);
    port.#remote = id;
    nx.portClaim(id);
    watch(id, port);
    return port;
  }

  // What came for a remote port, into its queue; false once its other end
  // closed (and the port is gone).
  #take() {
    for (;;) {
      const m = nx.portTake(this.#remote);
      if (m === undefined) return true;
      if (m === null) {
        remotes.delete(this.#remote);
        this.#remote = 0;
        return false;
      }
      let msg;
      try {
        msg = decode(m[1], m[2], m[3]);
      } catch (error) {
        msg = { error };
      }
      this.#queue.push(msg);
    }
  }

  [kPull]() {
    if (!this.#remote) return;
    if (this.#take()) this.#schedule();
    else this.#peerClosed();
  }

  // Its other end closed: what came is delivered, then 'close' (a port not
  // started keeps it for receiveMessageOnPort).
  #peerClosed() {
    if (this.#closed) return;
    this.#closed = true;
    this.#updateRef();
    const started = this.#started;
    internal.enqueue(() => {
      if (started) while (this.#queue.length) this.#deliver(this.#queue.shift());
      this.dispatchEvent(new Event('close'));
    });
  }

  // Everything that came, delivered now (a Worker's port when it exits).
  [kDrain]() {
    if (this.#remote) this.#take();
    while (this.#queue.length) this.#deliver(this.#queue.shift());
  }

  postMessage(value, transfer) {
    if (arguments.length === 0) throw internal.codeError(TypeError, 'ERR_MISSING_ARGS', 'The "message" argument must be specified');
    if (this.#remote) {
      const w = encode(value, transferList(transfer));
      nx.portPost(this.#closed ? 0 : this.#remote, 0, w.bytes, w.sabs, w.ports);
      return;
    }
    const msg = cloneMessage(value, transfer);
    if (this.#closed || !this.#other || this.#other.#closed) return;
    this.#other.#queue.push(msg);
    this.#other.#schedule();
  }

  // Each message is delivered from the loop's I/O turn, as Node's port
  // delivers it, with ticks and promise jobs run between messages.
  #schedule() {
    if (!this.#started || this.#closed) return;
    for (; this.#scheduled < this.#queue.length; this.#scheduled++) {
      internal.enqueue(() => {
        this.#scheduled--;
        if (!this.#started || this.#closed || !this.#queue.length) return;
        this.#deliver(this.#queue.shift());
      });
    }
  }

  #deliver({ data, ports, error }) {
    if (error !== undefined) {
      this[kHybridDispatch](error, 'messageerror', new MessageEvent('messageerror', { data: error }));
      return;
    }
    this[kHybridDispatch](data, 'message', new MessageEvent('message', { data, ports }));
  }

  [kCreateEvent](data, type) {
    if (type !== 'message' && type !== 'messageerror') return super[kCreateEvent](data, type);
    return new MessageEvent(type, { data });
  }

  // Transferred: a new port takes this one's place, with what it has not
  // delivered yet; this one is left detached, its messages going nowhere.
  get [kDetached]() { return this.#detached; }
  [kTransfer]() {
    const port = new MessagePort(kDeliver);
    return [port, () => {
      port.#queue = this.#queue.splice(0);
      if (this.#remote) {
        port.#remote = this.#remote;
        this.#remote = 0;
        remotes.set(port.#remote, port);
      }
      port.#other = this.#other;
      if (this.#other) this.#other.#other = port;
      this.#other = null;
      this.#detached = true;
      this.#closed = true;
      this.#updateRef();
    }];
  }

  // A delivery already queued on the loop finds the queue shorter.
  [kDeliver]() {
    if (this.#remote && !this.#queue.length && !this.#take()) this.#peerClosed();
    return this.#queue.length ? this.#queue.shift() : undefined;
  }

  start() {
    if (this.#closed) return;
    this.#started = true;
    this.#updateRef();
    this.#schedule();
  }

  // The port closed here has its 'close' event on the loop's next I/O turn,
  // the other end one step after, as Node's do.
  close() {
    if (this.#closed) return;
    if (this.#remote) {
      this.#take();
      nx.portClose(this.#remote);
      remotes.delete(this.#remote);
      this.#remote = 0;
    }
    const other = this.#other;
    const pending = this.#queue.splice(0);
    this.#closed = true;
    this.#updateRef();
    if (other && !other.#closed) {
      other.#closed = true;
      other.#updateRef();
    }
    internal.enqueue(() => {
      if (this.#started) for (const msg of pending) this.#deliver(msg);
      this.dispatchEvent(new Event('close'));
      if (other) internal.timers.setImmediate(() => other.dispatchEvent(new Event('close'))).unref();
    });
  }

  #updateRef() {
    const should = this.#started && !this.#closed && this.#wantRef;
    if (should && !this.#refed) {
      internal.ref();
      this.#refed = true;
    } else if (!should && this.#refed) {
      internal.unref();
      this.#refed = false;
    }
  }

  ref() { this.#wantRef = true; this.#updateRef(); }
  unref() { this.#wantRef = false; this.#updateRef(); }
  hasRef() { return this.#refed; }

  get onmessage() { return this.#handlers.message; }
  set onmessage(fn) { this.#setHandler('message', fn); }
  get onmessageerror() { return this.#handlers.messageerror; }
  set onmessageerror(fn) { this.#setHandler('messageerror', fn); }

  #setHandler(type, fn) {
    if (this.#handlers[type]) this.removeEventListener(type, this.#handlers[type]);
    this.#handlers[type] = typeof fn === 'function' ? fn : null;
    if (this.#handlers[type]) this.addEventListener(type, this.#handlers[type]);
  }

  // A 'message' listener starts the port and refs it, on() and onmessage
  // too; once the last one is gone it no longer keeps the thread alive, as
  // Node's port (setupPortReferencing).
  addEventListener(type, listener, options) {
    const first = `${type}` === 'message' && this.listenerCount('message') === 0;
    super.addEventListener(type, listener, options);
    if (`${type}` !== 'message' || this.#closed) return;
    if (first && this.listenerCount('message') > 0) this.#wantRef = true;
    this.start();
  }

  removeEventListener(type, listener, options) {
    super.removeEventListener(type, listener, options);
    if (`${type}` === 'message' && this.listenerCount('message') === 0) {
      this.#wantRef = false;
      this.#updateRef();
    }
  }
}

class MessageChannel {
  constructor() {
    const port1 = new MessagePort(kDeliver);
    const port2 = new MessagePort(kDeliver);
    MessagePort._entangle(port1, port2);
    Object.defineProperty(this, 'port1', { value: port1, enumerable: true });
    Object.defineProperty(this, 'port2', { value: port2, enumerable: true });
  }
}

function receiveMessageOnPort(port) {
  if (!(port instanceof MessagePort)) throw internal.argTypeError('port', 'MessagePort', port);
  const msg = port[kDeliver]();
  return msg === undefined ? undefined : { message: msg.data };
}

const channels = new Map();   // name → Set of open BroadcastChannels
class BroadcastChannel extends EventTarget {
  #name;
  #id;              // its port in nxsh_worker.cpp, for the channels of other threads
  #closed = false;
  #refed = false;
  #onmessage = null;
  #onmessageerror = null;

  constructor(name) {
    if (arguments.length === 0) throw internal.codeError(TypeError, 'ERR_MISSING_ARGS', 'The "name" argument must be specified');
    super();
    this.#name = `${name}`;
    if (!channels.has(this.#name)) channels.set(this.#name, new Set());
    channels.get(this.#name).add(this);
    this.#id = nx.channelJoin(this.#name);
    watch(this.#id, this);
    this.ref();
  }

  [kPull]() {
    for (;;) {
      const m = nx.portTake(this.#id);
      if (!m) return;
      let msg;
      try {
        msg = decode(m[1], m[2], m[3]);
      } catch (error) {
        msg = { error };
      }
      internal.enqueue(() => {
        if (this.#closed) return;
        if (msg.error !== undefined) this.dispatchEvent(new MessageEvent('messageerror', { data: msg.error }));
        else this.dispatchEvent(new MessageEvent('message', { data: msg.data }));
      });
    }
  }

  get name() { return this.#name; }

  postMessage(message) {
    if (this.#closed) throw new DOMException('BroadcastChannel is closed.', 'InvalidStateError');
    const { data } = cloneMessage(message);
    const w = encode(data, undefined);
    nx.portPost(this.#id, 0, w.bytes, w.sabs, w.ports);
    for (const ch of channels.get(this.#name) || []) {
      if (ch === this) continue;
      internal.enqueue(() => {
        if (!ch.#closed) ch.dispatchEvent(new MessageEvent('message', { data: structuredClone(data) }));
      });
    }
  }

  close() {
    if (this.#closed) return;
    this.#closed = true;
    channels.get(this.#name).delete(this);
    nx.portClose(this.#id);
    remotes.delete(this.#id);
    this.unref();
  }

  ref() {
    if (!this.#refed && !this.#closed) { internal.ref(); this.#refed = true; }
    return this;
  }

  unref() {
    if (this.#refed) { internal.unref(); this.#refed = false; }
    return this;
  }

  get onmessage() { return this.#onmessage; }
  set onmessage(fn) {
    if (this.#onmessage) this.removeEventListener('message', this.#onmessage);
    this.#onmessage = typeof fn === 'function' ? fn : null;
    if (this.#onmessage) this.addEventListener('message', this.#onmessage);
  }

  get onmessageerror() { return this.#onmessageerror; }
  set onmessageerror(fn) {
    if (this.#onmessageerror) this.removeEventListener('messageerror', this.#onmessageerror);
    this.#onmessageerror = typeof fn === 'function' ? fn : null;
    if (this.#onmessageerror) this.addEventListener('messageerror', this.#onmessageerror);
  }
}
Object.defineProperty(BroadcastChannel.prototype, Symbol.toStringTag, { value: 'BroadcastChannel', configurable: true });

module.exports = {
  encode,
  decode,
  watch,
  remotes,
  kPull,
  kDrain,
  MessageChannel,
  MessagePort,
  MessageEvent,
  BroadcastChannel,
  receiveMessageOnPort,
  markAsUntransferable(obj) { if (obj !== null && (typeof obj === 'object' || typeof obj === 'function')) untransferable.add(obj); },
  isMarkedAsUntransferable(obj) { return obj !== null && typeof obj === 'object' && untransferable.has(obj); },
  markAsUncloneable(obj) { if (obj !== null && typeof obj === 'object') uncloneable.add(obj); },
  moveMessagePortToContext(port) { return port; },
};
