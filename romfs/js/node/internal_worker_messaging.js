// MessageChannel, MessagePort, BroadcastChannel and MessageEvent in one
// thread: a message is a structured clone, delivered from the loop as Node
// delivers it; `port.on('message', fn)` hands fn the data, as Node's
// NodeEventTarget does, and a started port keeps the process alive.
'use strict';

const { Event, EventTarget, NodeEventTarget, DOMException, kHybridDispatch, kCreateEvent } = internal.load('internal_event_target');
const kDeliver = Symbol('kDeliver');

const { cloneValue, kTransfer, kDetached, untransferable, uncloneable } = internal.load('internal_clone');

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

// The clone of a message and the ports it moves, as the other side sees them.
function cloneMessage(value, transfer) {
  if (transfer !== undefined && transfer !== null && typeof transfer === 'object' && typeof transfer[Symbol.iterator] !== 'function') {
    transfer = transfer.transfer;
  }
  if (transfer !== undefined && transfer !== null && typeof transfer[Symbol.iterator] !== 'function') {
    throw internal.argTypeError('transfer', 'an iterable', transfer);
  }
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

  postMessage(value, transfer) {
    if (arguments.length === 0) throw internal.codeError(TypeError, 'ERR_MISSING_ARGS', 'The "message" argument must be specified');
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

  #deliver({ data, ports }) {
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
      port.#other = this.#other;
      if (this.#other) this.#other.#other = port;
      this.#other = null;
      this.#detached = true;
      this.#closed = true;
      this.#updateRef();
    }];
  }

  // A delivery already queued on the loop finds the queue shorter.
  [kDeliver]() { return this.#queue.length ? this.#queue.shift() : undefined; }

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

  // A 'message' listener starts the port, on() and onmessage too.
  addEventListener(type, listener, options) {
    super.addEventListener(type, listener, options);
    if (`${type}` === 'message' && !this.#closed) this.start();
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
    this.ref();
  }

  get name() { return this.#name; }

  postMessage(message) {
    if (this.#closed) throw new DOMException('BroadcastChannel is closed.', 'InvalidStateError');
    const { data } = cloneMessage(message);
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
