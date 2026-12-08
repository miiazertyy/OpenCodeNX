// WebSocket: the WHATWG client Node 22 has as a global. Ported from undici's
// lib/web/websocket (MIT License, Copyright (c) Matteo Collina and Undici
// contributors); its frame parser was influenced by ws (MIT License,
// Copyright (c) 2011 Einar Otto Stangvik, (c) 2013 Arnout Kazemier and
// contributors, (c) 2016 Luigi Pinca and contributors).
//
// The opening handshake goes out through http.request() or https.request()
// and the frames over the socket its 'upgrade' hands back, which is the
// console's TCP or TLS. Messages compressed with permessage-deflate are
// inflated with zlib, as undici does; what this side sends is never
// compressed.
'use strict';

const { Event, EventTarget, DOMException } = internal.load('internal_event_target');
const { MessageEvent } = internal.load('internal_worker_messaging');
const { uncloneable } = internal.load('internal_clone');
const { Blob, isBlob } = require('internal/blob');
const { Buffer } = require('buffer');

const uid = '258EAFA5-E914-47DA-95CA-C5AB0DC85B11';
const states = { CONNECTING: 0, OPEN: 1, CLOSING: 2, CLOSED: 3 };
const sentCloseFrameState = { NOT_SENT: 0, PROCESSING: 1, SENT: 2 };
const opcodes = { CONTINUATION: 0x0, TEXT: 0x1, BINARY: 0x2, CLOSE: 0x8, PING: 0x9, PONG: 0xA };
const parserStates = { INFO: 0, PAYLOADLENGTH_16: 2, PAYLOADLENGTH_64: 3, READ_DATA: 4 };
const sendHints = { string: 1, typedArray: 2, arrayBuffer: 3, blob: 4 };
const emptyBuffer = Buffer.allocUnsafe(0);
const staticPropertyDescriptors = { enumerable: true, writable: false, configurable: false };
const kEnumerableProperty = { enumerable: true };

let dc;
function channel(name) { dc ??= require('diagnostics_channel'); return dc.channel(`undici:websocket:${name}`); }
const channels = {
  get open() { return channel('open'); },
  get close() { return channel('close'); },
  get socketError() { return channel('socket_error'); },
  get ping() { return channel('ping'); },
  get pong() { return channel('pong'); },
};

let crypto;
function lazyCrypto() { return crypto ??= require('crypto'); }

// ── WebIDL, as undici converts arguments ─────────────────────────────────────

function exception(header, message) { return new TypeError(`${header}: ${message}`); }

function argumentLengthCheck({ length }, min, ctx) {
  if (length < min) {
    throw exception(ctx, `${min} argument${min !== 1 ? 's' : ''} required, but${length ? ' only' : ''} ${length} found.`);
  }
}

function illegalInvocation() {
  const err = new TypeError('Illegal invocation');
  err.code = 'ERR_INVALID_THIS';
  return err;
}

function isObject(V) { return V !== null && (typeof V === 'object' || typeof V === 'function'); }

function toDOMString(V, prefix, argument) {
  if (typeof V === 'symbol') throw exception(prefix, `${argument} is a symbol, which cannot be converted to a DOMString.`);
  return String(V);
}

function toUSVString(V) { return `${V}`.toWellFormed(); }

function toSequence(V, prefix, argument) {
  if (!isObject(V)) throw exception(prefix, `${argument} (${stringify(V)}) is not iterable.`);
  const method = V?.[Symbol.iterator]?.();
  if (method === undefined || typeof method.next !== 'function') throw exception(prefix, `${argument} is not iterable.`);
  const seq = [];
  let index = 0;
  for (;;) {
    const { done, value } = method.next();
    if (done) break;
    seq.push(toDOMString(value, prefix, `${argument}[${index++}]`));
  }
  return seq;
}

function stringify(V) {
  switch (typeof V) {
    case 'symbol': return `Symbol(${V.description})`;
    case 'string': return `"${V}"`;
    case 'object': case 'function': if (V !== null) return require('internal/util/inspect').inspect(V);
    // fall through
    default: return `${V}`;
  }
}

function toStringOrSequence(V, prefix, argument) {
  if (isObject(V) && Symbol.iterator in V) return toSequence(V, prefix, argument);
  return toDOMString(V, prefix, argument);
}

// 'DOMString or sequence<DOMString> or WebSocketInit'
function toProtocolsOrInit(V, prefix, argument) {
  if (isObject(V) && !(Symbol.iterator in V)) {
    const dict = {};
    let protocols = V.protocols;
    if (protocols !== null) protocols ??= [];
    dict.protocols = toStringOrSequence(protocols, prefix, `${argument}.protocols`);
    dict.dispatcher = V.dispatcher;
    if (V.headers !== undefined) dict.headers = V.headers;
    return dict;
  }
  return { protocols: toStringOrSequence(V, prefix, argument) };
}

// 'unsigned short' with [Clamp], rounding as undici rounds.
function toClampedUnsignedShort(V) {
  let x = Number(V);
  if (x === 0) x = 0;
  if (!Number.isNaN(x)) {
    x = Math.min(Math.max(x, 0), 65535);
    return Math.floor(x) % 2 === 0 ? Math.floor(x) : Math.ceil(x);
  }
  return 0;
}

// ── Events ───────────────────────────────────────────────────────────────────

class CloseEvent extends Event {
  #eventInit;
  constructor(type, eventInitDict = {}) {
    const prefix = 'CloseEvent constructor';
    argumentLengthCheck(arguments, 1, prefix);
    type = toDOMString(type, prefix, 'type');
    const init = eventInitDict ?? {};
    super(type, init);
    this.#eventInit = {
      wasClean: Boolean(init.wasClean),
      code: init.code === undefined ? 0 : toClampedUnsignedShort(init.code),
      reason: init.reason === undefined ? '' : toUSVString(init.reason),
    };
    uncloneable.add(this);
  }
  get wasClean() { if (!(this instanceof CloseEvent)) throw illegalInvocation(); return this.#eventInit.wasClean; }
  get code() { if (!(this instanceof CloseEvent)) throw illegalInvocation(); return this.#eventInit.code; }
  get reason() { if (!(this instanceof CloseEvent)) throw illegalInvocation(); return this.#eventInit.reason; }
}

class ErrorEvent extends Event {
  #eventInit;
  constructor(type, eventInitDict) {
    const prefix = 'ErrorEvent constructor';
    argumentLengthCheck(arguments, 1, prefix);
    super(type, eventInitDict);
    uncloneable.add(this);
    const init = eventInitDict ?? {};
    this.#eventInit = {
      message: init.message === undefined ? '' : toDOMString(init.message, prefix, 'eventInitDict.message'),
      filename: init.filename === undefined ? '' : toUSVString(init.filename),
      lineno: init.lineno === undefined ? 0 : Number(init.lineno) >>> 0,
      colno: init.colno === undefined ? 0 : Number(init.colno) >>> 0,
      error: init.error,
    };
  }
  get message() { if (!(this instanceof ErrorEvent)) throw illegalInvocation(); return this.#eventInit.message; }
  get filename() { if (!(this instanceof ErrorEvent)) throw illegalInvocation(); return this.#eventInit.filename; }
  get lineno() { if (!(this instanceof ErrorEvent)) throw illegalInvocation(); return this.#eventInit.lineno; }
  get colno() { if (!(this instanceof ErrorEvent)) throw illegalInvocation(); return this.#eventInit.colno; }
  get error() { if (!(this instanceof ErrorEvent)) throw illegalInvocation(); return this.#eventInit.error; }
}

Object.defineProperties(CloseEvent.prototype, {
  [Symbol.toStringTag]: { value: 'CloseEvent', configurable: true },
  reason: kEnumerableProperty, code: kEnumerableProperty, wasClean: kEnumerableProperty,
});
Object.defineProperties(ErrorEvent.prototype, {
  [Symbol.toStringTag]: { value: 'ErrorEvent', configurable: true },
  message: kEnumerableProperty, filename: kEnumerableProperty, lineno: kEnumerableProperty,
  colno: kEnumerableProperty, error: kEnumerableProperty,
});

function fireEvent(e, target, eventFactory = (type, init) => new Event(type, init), eventInitDict = {}) {
  target.dispatchEvent(eventFactory(e, eventInitDict));
}

// ── Helpers on a socket's WebSocket ──────────────────────────────────────────

// What the module keeps for each WebSocket, where undici keeps symbols.
const kState = Symbol('kState');

const fatalDecoder = new TextDecoder('utf-8', { fatal: true });
function utf8Decode(buffer) { return fatalDecoder.decode(buffer); }

function isValidSubprotocol(protocol) {
  if (protocol.length === 0) return false;
  for (let i = 0; i < protocol.length; ++i) {
    const code = protocol.charCodeAt(i);
    if (code < 0x21 || code > 0x7E || code === 0x22 || code === 0x28 || code === 0x29 || code === 0x2C ||
        code === 0x2F || code === 0x3A || code === 0x3B || code === 0x3C || code === 0x3D || code === 0x3E ||
        code === 0x3F || code === 0x40 || code === 0x5B || code === 0x5C || code === 0x5D || code === 0x7B ||
        code === 0x7D) {
      return false;
    }
  }
  return true;
}

function isValidStatusCode(code) {
  if (code >= 1000 && code < 1015) return code !== 1004 && code !== 1005 && code !== 1006;
  return code >= 3000 && code <= 4999;
}

function isControlFrame(opcode) { return opcode === opcodes.CLOSE || opcode === opcodes.PING || opcode === opcodes.PONG; }
function isContinuationFrame(opcode) { return opcode === opcodes.CONTINUATION; }
function isTextBinaryFrame(opcode) { return opcode === opcodes.TEXT || opcode === opcodes.BINARY; }
function isValidOpcode(opcode) { return isTextBinaryFrame(opcode) || isContinuationFrame(opcode) || isControlFrame(opcode); }

function removeHTTPWhitespace(str, leading, trailing) {
  let lead = 0, trail = str.length - 1;
  const ws = (c) => c === 0x9 || c === 0xA || c === 0xD || c === 0x20;
  if (leading) while (lead < str.length && ws(str.charCodeAt(lead))) lead++;
  if (trailing) while (trail > 0 && ws(str.charCodeAt(trail))) trail--;
  return lead === 0 && trail === str.length - 1 ? str : str.slice(lead, trail + 1);
}

function parseExtensions(extensions) {
  let position = 0;
  const extensionList = new Map();
  while (position < extensions.length) {
    let end = extensions.indexOf(';', position);
    if (end === -1) end = extensions.length;
    const pair = extensions.slice(position, end);
    position = end;
    const [name, value = ''] = pair.split('=');
    extensionList.set(removeHTTPWhitespace(name, true, false), removeHTTPWhitespace(value, false, true));
    position++;
  }
  return extensionList;
}

function isValidClientWindowBits(value) {
  if (value.length === 0) return false;
  for (let i = 0; i < value.length; i++) {
    const byte = value.charCodeAt(i);
    if (byte < 0x30 || byte > 0x39) return false;
  }
  const num = Number.parseInt(value, 10);
  return num >= 8 && num <= 15;
}

function toArrayBuffer(buffer) {
  if (buffer.byteLength === buffer.buffer.byteLength) return buffer.buffer;
  return buffer.buffer.slice(buffer.byteOffset, buffer.byteOffset + buffer.byteLength);
}

function websocketMessageReceived(ws, type, data) {
  const state = ws[kState];
  if (state.readyState !== states.OPEN) return;
  let dataForEvent;
  if (type === opcodes.TEXT) {
    try {
      dataForEvent = utf8Decode(data);
    } catch {
      failWebsocketConnection(ws, 'Received invalid UTF-8 in text frame.');
      return;
    }
  } else if (type === opcodes.BINARY) {
    dataForEvent = state.binaryType === 'blob' ? new Blob([data]) : toArrayBuffer(data);
  }
  fireEvent('message', ws, (t, init) => new MessageEvent(t, init), { origin: state.url.origin, data: dataForEvent });
}

function failWebsocketConnection(ws, reason) {
  const state = ws[kState];
  state.controller.abort();
  if (state.socket && !state.socket.destroyed) state.socket.destroy();
  if (reason) {
    fireEvent('error', ws, (type, init) => new ErrorEvent(type, init), { error: new Error(reason), message: reason });
  }
}

function failWebsocketConnectionWithCode(ws, code, reason) {
  closeWebSocketConnection(ws, code, reason, Buffer.byteLength(reason));
  failWebsocketConnection(ws, reason);
}

// ── Frames ───────────────────────────────────────────────────────────────────

const BUFFER_SIZE = 16386;
let maskPool = null;
let maskIdx = BUFFER_SIZE;

function generateMask() {
  if (maskIdx === BUFFER_SIZE) {
    maskIdx = 0;
    lazyCrypto().randomFillSync((maskPool ??= Buffer.allocUnsafe(BUFFER_SIZE)), 0, BUFFER_SIZE);
  }
  return [maskPool[maskIdx++], maskPool[maskIdx++], maskPool[maskIdx++], maskPool[maskIdx++]];
}

// A frame from the client: final, masked, never compressed.
/*! ws. MIT License. Einar Otto Stangvik <einaros@gmail.com> */
function createFrame(opcode, frameData) {
  const maskKey = generateMask();
  const bodyLength = frameData?.byteLength ?? 0;
  let payloadLength = bodyLength;
  let offset = 6;
  if (bodyLength > 65535) {
    offset += 8;
    payloadLength = 127;
  } else if (bodyLength > 125) {
    offset += 2;
    payloadLength = 126;
  }
  const buffer = Buffer.allocUnsafe(bodyLength + offset);
  buffer[0] = 0x80 | opcode;
  buffer[1] = payloadLength | 0x80;
  buffer[offset - 4] = maskKey[0];
  buffer[offset - 3] = maskKey[1];
  buffer[offset - 2] = maskKey[2];
  buffer[offset - 1] = maskKey[3];
  if (payloadLength === 126) {
    buffer.writeUInt16BE(bodyLength, 2);
  } else if (payloadLength === 127) {
    buffer[2] = buffer[3] = 0;
    buffer.writeUIntBE(bodyLength, 4, 6);
  }
  for (let i = 0; i < bodyLength; ++i) buffer[offset + i] = frameData[i] ^ maskKey[i & 3];
  return buffer;
}

function toBuffer(data, hint) {
  switch (hint) {
    case sendHints.string: return Buffer.from(data);
    case sendHints.arrayBuffer: case sendHints.blob: return Buffer.from(data);
    case sendHints.typedArray: return Buffer.from(data.buffer, data.byteOffset, data.byteLength);
  }
}

function createDataFrame(data, hint) {
  return createFrame(hint === sendHints.string ? opcodes.TEXT : opcodes.BINARY, toBuffer(data, hint));
}

// Frames go out in the order send() was called; a Blob's bytes are read first.
class SendQueue {
  #queue = [];
  #running = false;
  #socket;

  constructor(socket) { this.#socket = socket; }

  add(item, cb, hint) {
    if (hint !== sendHints.blob) {
      const frame = createDataFrame(item, hint);
      if (!this.#running) {
        this.#socket.write(frame, cb);
      } else {
        this.#queue.push({ promise: null, callback: cb, frame });
      }
      return;
    }
    const node = {
      promise: item.arrayBuffer().then((ab) => {
        node.promise = null;
        node.frame = createDataFrame(ab, hint);
      }),
      callback: cb,
      frame: null,
    };
    this.#queue.push(node);
    if (!this.#running) this.#run();
  }

  async #run() {
    this.#running = true;
    const queue = this.#queue;
    while (queue.length) {
      const node = queue.shift();
      if (node.promise !== null) await node.promise;
      this.#socket.write(node.frame, node.callback);
      node.callback = node.frame = null;
    }
    this.#running = false;
  }
}

// ── permessage-deflate (receiving only) ──────────────────────────────────────

const tail = Buffer.from([0x00, 0x00, 0xff, 0xff]);

class PerMessageDeflate {
  #inflate = null;
  #chunks = [];
  #length = 0;
  #options = {};

  constructor(extensions) {
    this.#options.serverNoContextTakeover = extensions.has('server_no_context_takeover');
    this.#options.serverMaxWindowBits = extensions.get('server_max_window_bits');
  }

  decompress(chunk, fin, callback) {
    if (!this.#inflate) {
      const zlib = require('zlib');
      let windowBits = zlib.Z_DEFAULT_WINDOWBITS;
      if (this.#options.serverMaxWindowBits) {
        if (!isValidClientWindowBits(this.#options.serverMaxWindowBits)) {
          callback(new Error('Invalid server_max_window_bits'));
          return;
        }
        windowBits = Number.parseInt(this.#options.serverMaxWindowBits);
      }
      try {
        this.#inflate = zlib.createInflateRaw({ windowBits });
      } catch (err) {
        callback(err);
        return;
      }
      this.#chunks = [];
      this.#length = 0;
      this.#inflate.on('data', (data) => {
        this.#length += data.length;
        this.#chunks.push(data);
      });
      this.#inflate.on('error', (err) => {
        this.#inflate = null;
        callback(err);
      });
    }
    this.#inflate.write(chunk);
    if (fin) this.#inflate.write(tail);
    this.#inflate.flush(() => {
      if (!this.#inflate) return;
      const full = Buffer.concat(this.#chunks, this.#length);
      this.#chunks = [];
      this.#length = 0;
      callback(null, full);
    });
  }
}

// ── The frames a server sends ────────────────────────────────────────────────

class ByteParser {
  #buffers = [];
  #fragmentsBytes = 0;
  #byteOffset = 0;
  #loop = false;
  #waiting = false;     // an inflate is running: bytes wait in #buffers
  #state = parserStates.INFO;
  #info = {};
  #fragments = [];
  #extensions;

  constructor(ws, extensions) {
    this.ws = ws;
    this.#extensions = extensions == null ? new Map() : extensions;
    if (this.#extensions.has('permessage-deflate')) {
      this.#extensions.set('permessage-deflate', new PerMessageDeflate(extensions));
    }
  }

  write(chunk) {
    this.#buffers.push(chunk);
    this.#byteOffset += chunk.length;
    if (this.#waiting) return;
    this.#loop = true;
    this.run();
  }

  run() {
    while (this.#loop) {
      if (this.#state === parserStates.INFO) {
        if (this.#byteOffset < 2) return;
        const buffer = this.consume(2);
        const fin = (buffer[0] & 0x80) !== 0;
        const opcode = buffer[0] & 0x0F;
        const masked = (buffer[1] & 0x80) === 0x80;
        const fragmented = !fin && opcode !== opcodes.CONTINUATION;
        const payloadLength = buffer[1] & 0x7F;
        const rsv1 = buffer[0] & 0x40;
        const rsv2 = buffer[0] & 0x20;
        const rsv3 = buffer[0] & 0x10;

        if (!isValidOpcode(opcode)) {
          failWebsocketConnection(this.ws, 'Invalid opcode received');
          return;
        }
        if (masked) {
          failWebsocketConnection(this.ws, 'Frame cannot be masked');
          return;
        }
        if (rsv1 !== 0 && !this.#extensions.has('permessage-deflate')) {
          failWebsocketConnection(this.ws, 'Expected RSV1 to be clear.');
          return;
        }
        if (rsv2 !== 0 || rsv3 !== 0) {
          failWebsocketConnection(this.ws, 'RSV1, RSV2, RSV3 must be clear');
          return;
        }
        if (fragmented && !isTextBinaryFrame(opcode)) {
          failWebsocketConnection(this.ws, 'Invalid frame type was fragmented.');
          return;
        }
        if (isTextBinaryFrame(opcode) && this.#fragments.length > 0) {
          failWebsocketConnection(this.ws, 'Expected continuation frame');
          return;
        }
        if (this.#info.fragmented && fragmented) {
          failWebsocketConnection(this.ws, 'Fragmented frame exceeded 125 bytes.');
          return;
        }
        if ((payloadLength > 125 || fragmented) && isControlFrame(opcode)) {
          failWebsocketConnection(this.ws, 'Control frame either too large or fragmented');
          return;
        }
        if (isContinuationFrame(opcode) && this.#fragments.length === 0 && !this.#info.compressed) {
          failWebsocketConnection(this.ws, 'Unexpected continuation frame');
          return;
        }

        if (payloadLength <= 125) {
          this.#info.payloadLength = payloadLength;
          this.#state = parserStates.READ_DATA;
        } else if (payloadLength === 126) {
          this.#state = parserStates.PAYLOADLENGTH_16;
        } else if (payloadLength === 127) {
          this.#state = parserStates.PAYLOADLENGTH_64;
        }
        if (isTextBinaryFrame(opcode)) {
          this.#info.binaryType = opcode;
          this.#info.compressed = rsv1 !== 0;
        }
        this.#info.opcode = opcode;
        this.#info.masked = masked;
        this.#info.fin = fin;
        this.#info.fragmented = fragmented;
      } else if (this.#state === parserStates.PAYLOADLENGTH_16) {
        if (this.#byteOffset < 2) return;
        const buffer = this.consume(2);
        this.#info.payloadLength = buffer.readUInt16BE(0);
        this.#state = parserStates.READ_DATA;
      } else if (this.#state === parserStates.PAYLOADLENGTH_64) {
        if (this.#byteOffset < 8) return;
        const buffer = this.consume(8);
        const upper = buffer.readUInt32BE(0);
        const lower = buffer.readUInt32BE(4);
        if (upper !== 0 || lower > 2 ** 31 - 1) {
          failWebsocketConnection(this.ws, 'Received payload length > 2^31 bytes.');
          return;
        }
        this.#info.payloadLength = lower;
        this.#state = parserStates.READ_DATA;
      } else if (this.#state === parserStates.READ_DATA) {
        if (this.#byteOffset < this.#info.payloadLength) return;
        const body = this.consume(this.#info.payloadLength);

        if (isControlFrame(this.#info.opcode)) {
          this.#loop = this.parseControlFrame(body);
          this.#state = parserStates.INFO;
        } else if (!this.#info.compressed) {
          this.writeFragments(body);
          if (!this.#info.fragmented && this.#info.fin) {
            websocketMessageReceived(this.ws, this.#info.binaryType, this.consumeFragments());
          }
          this.#state = parserStates.INFO;
        } else {
          this.#waiting = true;
          this.#extensions.get('permessage-deflate').decompress(body, this.#info.fin, (error, data) => {
            this.#waiting = false;
            if (error) {
              failWebsocketConnectionWithCode(this.ws, 1007, error.message);
              return;
            }
            this.writeFragments(data);
            if (this.#info.fin) websocketMessageReceived(this.ws, this.#info.binaryType, this.consumeFragments());
            this.#loop = true;
            this.#state = parserStates.INFO;
            this.run();
          });
          this.#loop = false;
          break;
        }
      }
    }
  }

  consume(n) {
    if (n > this.#byteOffset) throw new Error('Called consume() before buffers satiated.');
    if (n === 0) return emptyBuffer;
    if (this.#buffers[0].length === n) {
      this.#byteOffset -= this.#buffers[0].length;
      return this.#buffers.shift();
    }
    const buffer = Buffer.allocUnsafe(n);
    let offset = 0;
    while (offset !== n) {
      const next = this.#buffers[0];
      const { length } = next;
      if (length + offset === n) {
        buffer.set(this.#buffers.shift(), offset);
        break;
      } else if (length + offset > n) {
        buffer.set(next.subarray(0, n - offset), offset);
        this.#buffers[0] = next.subarray(n - offset);
        break;
      } else {
        buffer.set(this.#buffers.shift(), offset);
        offset += next.length;
      }
    }
    this.#byteOffset -= n;
    return buffer;
  }

  writeFragments(fragment) {
    this.#fragmentsBytes += fragment.length;
    this.#fragments.push(fragment);
  }

  consumeFragments() {
    const fragments = this.#fragments;
    if (fragments.length === 1) {
      this.#fragmentsBytes = 0;
      return fragments.shift();
    }
    const output = Buffer.concat(fragments, this.#fragmentsBytes);
    this.#fragments = [];
    this.#fragmentsBytes = 0;
    return output;
  }

  parseCloseBody(data) {
    let code;
    if (data.length >= 2) code = data.readUInt16BE(0);
    if (code !== undefined && !isValidStatusCode(code)) return { code: 1002, reason: 'Invalid status code', error: true };
    let reason = data.subarray(2);
    if (reason[0] === 0xEF && reason[1] === 0xBB && reason[2] === 0xBF) reason = reason.subarray(3);
    try {
      reason = utf8Decode(reason);
    } catch {
      return { code: 1007, reason: 'Invalid UTF-8', error: true };
    }
    return { code, reason, error: false };
  }

  parseControlFrame(body) {
    const { opcode, payloadLength } = this.#info;
    const state = this.ws[kState];
    if (opcode === opcodes.CLOSE) {
      if (payloadLength === 1) {
        failWebsocketConnection(this.ws, 'Received close frame with a 1-byte body.');
        return false;
      }
      this.#info.closeInfo = this.parseCloseBody(body);
      if (this.#info.closeInfo.error) {
        const { code, reason } = this.#info.closeInfo;
        closeWebSocketConnection(this.ws, code, reason, reason.length);
        failWebsocketConnection(this.ws, reason);
        return false;
      }
      if (state.sentClose !== sentCloseFrameState.SENT) {
        let closeBody = emptyBuffer;
        if (this.#info.closeInfo.code) {
          closeBody = Buffer.allocUnsafe(2);
          closeBody.writeUInt16BE(this.#info.closeInfo.code, 0);
        }
        state.socket.write(createFrame(opcodes.CLOSE, closeBody), (err) => {
          if (!err) state.sentClose = sentCloseFrameState.SENT;
        });
      }
      state.readyState = states.CLOSING;
      state.receivedClose = true;
      return false;
    } else if (opcode === opcodes.PING) {
      if (!state.receivedClose) {
        state.socket.write(createFrame(opcodes.PONG, body));
        if (channels.ping.hasSubscribers) channels.ping.publish({ payload: body });
      }
    } else if (opcode === opcodes.PONG) {
      if (channels.pong.hasSubscribers) channels.pong.publish({ payload: body });
    }
    return true;
  }

  get closingInfo() { return this.#info.closeInfo; }
}

// ── The connection ───────────────────────────────────────────────────────────

function establishWebSocketConnection(url, protocols, ws, onEstablish, options) {
  const secure = url.protocol === 'wss:';
  const keyValue = lazyCrypto().randomBytes(16).toString('base64');
  const headers = [['host', url.host]];
  const user = [];
  if (options.headers !== undefined && options.headers !== null) {
    for (const [name, value] of new Headers(options.headers)) user.push([name, value]);
  }
  const has = (name) => user.some(([n]) => n === name);
  headers.push(['connection', 'upgrade'], ['upgrade', 'websocket']);
  for (const h of user) {
    if (h[0] !== 'host' && h[0] !== 'connection' && h[0] !== 'upgrade') headers.push(h);
  }
  headers.push(['sec-websocket-key', keyValue], ['sec-websocket-version', '13']);
  if (protocols.length) headers.push(['sec-websocket-protocol', protocols.join(', ')]);
  headers.push(['sec-websocket-extensions', 'permessage-deflate; client_max_window_bits']);
  for (const [name, value] of [['accept', '*/*'], ['accept-language', '*'], ['sec-fetch-mode', 'websocket'],
    ['user-agent', 'node'], ['pragma', 'no-cache'], ['cache-control', 'no-cache'], ['accept-encoding', 'gzip, deflate']]) {
    if (!has(name)) headers.push([name, value]);
  }

  // Aborting drops the request; one that never got its answer then fails
  // with a network error, as undici's fetch does.
  const controller = { req: null, abort() { const r = this.req; this.req = null; r?.destroy(); } };
  let answered = false;
  const req = (secure ? require('https') : require('http')).request({
    host: url.hostname.startsWith('[') ? url.hostname.slice(1, -1) : url.hostname,
    port: url.port || (secure ? 443 : 80),
    path: `${url.pathname}${url.search}`,
    method: 'GET',
    headers: headers.flat(),
    agent: false,
    servername: secure && !require('net').isIP(url.hostname.replace(/^\[|\]$/g, '')) ? url.hostname : undefined,
  });
  controller.req = req;
  const fail = (reason) => failWebsocketConnection(ws, reason);
  req.on('error', () => {
    if (answered) return;
    answered = true;
    fail('Received network error or non-101 status code.');
  });
  req.on('response', (res) => {
    answered = true;
    res.resume();
    fail('Received network error or non-101 status code.');
  });
  req.on('upgrade', (response, socket, head) => {
    answered = true;
    const state = ws[kState];
    if (controller.req === null) {
      socket.destroy();
      fail('Received network error or non-101 status code.');
      return;
    }
    controller.req = null;
    state.socket = socket;
    const get = (name) => {
      const v = response.headers[name];
      return v === undefined ? null : Array.isArray(v) ? v.join(', ') : v;
    };
    if (response.statusCode !== 101) return fail('Received network error or non-101 status code.');
    if (protocols.length !== 0 && !get('sec-websocket-protocol')) return fail('Server did not respond with sent protocols.');
    if (get('upgrade')?.toLowerCase() !== 'websocket') return fail('Server did not set Upgrade header to "websocket".');
    if (get('connection')?.toLowerCase() !== 'upgrade') return fail('Server did not set Connection header to "upgrade".');
    const digest = lazyCrypto().createHash('sha1').update(keyValue + uid).digest('base64');
    if (get('sec-websocket-accept') !== digest) return fail('Incorrect hash received in Sec-WebSocket-Accept header.');
    const secExtension = get('sec-websocket-extensions');
    let extensions;
    if (secExtension !== null) {
      extensions = parseExtensions(secExtension);
      if (!extensions.has('permessage-deflate')) return fail('Sec-WebSocket-Extensions header does not match.');
    }
    const secProtocol = get('sec-websocket-protocol');
    if (secProtocol !== null) {
      const requested = protocols.map((p) => p.trim());
      if (!requested.includes(secProtocol)) return fail('Protocol was not set in the opening handshake.');
    }

    socket.ws = ws;
    socket.setNoDelay?.(true);
    socket.on('data', onSocketData);
    socket.on('close', onSocketClose);
    socket.on('error', onSocketError);
    if (channels.open.hasSubscribers) {
      channels.open.publish({ address: socket.address(), protocol: secProtocol, extensions: secExtension });
    }
    onEstablish({ socket, get }, extensions);
    if (head && head.length) onSocketData.call(socket, head);
  });
  req.end();
  return controller;
}

function closeWebSocketConnection(ws, code, reason, reasonByteLength) {
  const state = ws[kState];
  if (state.readyState === states.CLOSING || state.readyState === states.CLOSED) {
    // nothing to do
  } else if (state.readyState !== states.OPEN) {
    failWebsocketConnection(ws, 'Connection was closed before it was established.');
    state.readyState = states.CLOSING;
  } else if (state.sentClose === sentCloseFrameState.NOT_SENT) {
    state.sentClose = sentCloseFrameState.PROCESSING;
    let frameData;
    if (code !== undefined && reason === undefined) {
      frameData = Buffer.allocUnsafe(2);
      frameData.writeUInt16BE(code, 0);
    } else if (code !== undefined && reason !== undefined) {
      frameData = Buffer.allocUnsafe(2 + reasonByteLength);
      frameData.writeUInt16BE(code, 0);
      frameData.write(reason, 2, 'utf-8');
    } else {
      frameData = emptyBuffer;
    }
    state.socket.write(createFrame(opcodes.CLOSE, frameData));
    state.sentClose = sentCloseFrameState.SENT;
    state.readyState = states.CLOSING;
  } else {
    state.readyState = states.CLOSING;
  }
}

function onSocketData(chunk) {
  this.ws[kState].parser.write(chunk);
}

function onSocketClose() {
  const { ws } = this;
  const state = ws[kState];
  this.off('data', onSocketData);
  this.off('close', onSocketClose);
  this.off('error', onSocketError);
  const wasClean = state.sentClose === sentCloseFrameState.SENT && state.receivedClose;
  let code = 1005;
  let reason = '';
  const result = state.parser.closingInfo;
  if (result && !result.error) {
    code = result.code ?? 1005;
    reason = result.reason;
  } else if (!state.receivedClose) {
    code = 1006;
  }
  state.readyState = states.CLOSED;
  fireEvent('close', ws, (type, init) => new CloseEvent(type, init), { wasClean, code, reason });
  if (channels.close.hasSubscribers) channels.close.publish({ websocket: ws, code, reason });
}

function onSocketError(error) {
  const { ws } = this;
  ws[kState].readyState = states.CLOSING;
  if (channels.socketError.hasSubscribers) channels.socketError.publish(error);
  this.destroy();
}

// ── WebSocket ────────────────────────────────────────────────────────────────

function brandCheck(V) { if (!(V instanceof WebSocket)) throw illegalInvocation(); }

// Node's bundle names the class _WebSocket, which is what its errors say.
class _WebSocket extends EventTarget {
  #events = { open: null, error: null, close: null, message: null };
  #bufferedAmount = 0;
  #protocol = '';
  #extensions = '';
  #sendQueue;

  constructor(url, protocols = []) {
    super();
    uncloneable.add(this);
    const prefix = 'WebSocket constructor';
    argumentLengthCheck(arguments, 1, prefix);
    const options = toProtocolsOrInit(protocols, prefix, 'options');
    url = toUSVString(url);
    protocols = options.protocols;

    let urlRecord;
    try {
      urlRecord = new URL(url);
    } catch (e) {
      throw new DOMException(e, 'SyntaxError');
    }
    if (urlRecord.protocol === 'http:') urlRecord.protocol = 'ws:';
    else if (urlRecord.protocol === 'https:') urlRecord.protocol = 'wss:';
    if (urlRecord.protocol !== 'ws:' && urlRecord.protocol !== 'wss:') {
      throw new DOMException(`Expected a ws: or wss: protocol, got ${urlRecord.protocol}`, 'SyntaxError');
    }
    if (urlRecord.hash || urlRecord.href.endsWith('#')) throw new DOMException('Got fragment', 'SyntaxError');
    if (typeof protocols === 'string') protocols = [protocols];
    if (protocols.length !== new Set(protocols.map((p) => p.toLowerCase())).size) {
      throw new DOMException('Invalid Sec-WebSocket-Protocol value', 'SyntaxError');
    }
    if (protocols.length > 0 && !protocols.every((p) => isValidSubprotocol(p))) {
      throw new DOMException('Invalid Sec-WebSocket-Protocol value', 'SyntaxError');
    }

    Object.defineProperty(this, kState, {
      value: {
        url: new URL(urlRecord.href),
        readyState: states.CONNECTING,
        sentClose: sentCloseFrameState.NOT_SENT,
        receivedClose: false,
        binaryType: 'blob',
        controller: null,
        socket: null,
        parser: null,
        response: null,
      },
    });
    this[kState].controller = establishWebSocketConnection(urlRecord, protocols, this,
      (response, extensions) => this.#onConnectionEstablished(response, extensions), options);
  }

  close(code = undefined, reason = undefined) {
    brandCheck(this);
    if (code !== undefined) code = toClampedUnsignedShort(code);
    if (reason !== undefined) reason = toUSVString(reason);
    if (code !== undefined && code !== 1000 && (code < 3000 || code > 4999)) {
      throw new DOMException('invalid code', 'InvalidAccessError');
    }
    let reasonByteLength = 0;
    if (reason !== undefined) {
      reasonByteLength = Buffer.byteLength(reason);
      if (reasonByteLength > 123) {
        throw new DOMException(`Reason must be less than 123 bytes; received ${reasonByteLength}`, 'SyntaxError');
      }
    }
    closeWebSocketConnection(this, code, reason, reasonByteLength);
  }

  send(data) {
    brandCheck(this);
    const prefix = 'WebSocket.send';
    argumentLengthCheck(arguments, 1, prefix);
    if (!(isObject(data) && (isBlob(data) || ArrayBuffer.isView(data) || data instanceof ArrayBuffer))) {
      data = toUSVString(data);
    }
    const state = this[kState];
    if (state.readyState === states.CONNECTING) throw new DOMException('Sent before connected.', 'InvalidStateError');
    if (state.readyState !== states.OPEN) return;
    if (typeof data === 'string') {
      const length = Buffer.byteLength(data);
      this.#bufferedAmount += length;
      this.#sendQueue.add(data, () => { this.#bufferedAmount -= length; }, sendHints.string);
    } else if (data instanceof ArrayBuffer) {
      const length = data.byteLength;
      this.#bufferedAmount += length;
      this.#sendQueue.add(data, () => { this.#bufferedAmount -= length; }, sendHints.arrayBuffer);
    } else if (ArrayBuffer.isView(data)) {
      const length = data.byteLength;
      this.#bufferedAmount += length;
      this.#sendQueue.add(data, () => { this.#bufferedAmount -= length; }, sendHints.typedArray);
    } else {
      const length = data.size;
      this.#bufferedAmount += length;
      this.#sendQueue.add(data, () => { this.#bufferedAmount -= length; }, sendHints.blob);
    }
  }

  get readyState() { brandCheck(this); return this[kState].readyState; }
  get bufferedAmount() { brandCheck(this); return this.#bufferedAmount; }
  get url() { brandCheck(this); return this[kState].url.href; }
  get extensions() { brandCheck(this); return this.#extensions; }
  get protocol() { brandCheck(this); return this.#protocol; }

  get onopen() { brandCheck(this); return this.#events.open; }
  set onopen(fn) { brandCheck(this); this.#setHandler('open', fn); }
  get onerror() { brandCheck(this); return this.#events.error; }
  set onerror(fn) { brandCheck(this); this.#setHandler('error', fn); }
  get onclose() { brandCheck(this); return this.#events.close; }
  set onclose(fn) { brandCheck(this); this.#setHandler('close', fn); }
  get onmessage() { brandCheck(this); return this.#events.message; }
  set onmessage(fn) { brandCheck(this); this.#setHandler('message', fn); }

  get binaryType() { brandCheck(this); return this[kState].binaryType; }
  set binaryType(type) {
    brandCheck(this);
    this[kState].binaryType = type !== 'blob' && type !== 'arraybuffer' ? 'blob' : type;
  }

  #setHandler(name, fn) {
    if (this.#events[name]) this.removeEventListener(name, this.#events[name]);
    if (typeof fn === 'function') {
      this.#events[name] = fn;
      this.addEventListener(name, fn);
    } else {
      this.#events[name] = null;
    }
  }

  #onConnectionEstablished(response, parsedExtensions) {
    const state = this[kState];
    state.response = response;
    state.parser = new ByteParser(this, parsedExtensions);
    this.#sendQueue = new SendQueue(response.socket);
    state.readyState = states.OPEN;
    const extensions = response.get('sec-websocket-extensions');
    if (extensions !== null) this.#extensions = extensions;
    const protocol = response.get('sec-websocket-protocol');
    if (protocol !== null) this.#protocol = protocol;
    fireEvent('open', this);
  }
}

const WebSocket = _WebSocket;
Object.defineProperty(WebSocket, 'name', { value: 'WebSocket' });

for (const [name, value] of Object.entries(states)) {
  WebSocket[name] = WebSocket.prototype[name] = value;
}

Object.defineProperties(WebSocket.prototype, {
  CONNECTING: staticPropertyDescriptors, OPEN: staticPropertyDescriptors,
  CLOSING: staticPropertyDescriptors, CLOSED: staticPropertyDescriptors,
  url: kEnumerableProperty, readyState: kEnumerableProperty, bufferedAmount: kEnumerableProperty,
  onopen: kEnumerableProperty, onerror: kEnumerableProperty, onclose: kEnumerableProperty,
  close: kEnumerableProperty, onmessage: kEnumerableProperty, binaryType: kEnumerableProperty,
  send: kEnumerableProperty, extensions: kEnumerableProperty, protocol: kEnumerableProperty,
  [Symbol.toStringTag]: { value: 'WebSocket', writable: false, enumerable: false, configurable: true },
});
Object.defineProperties(WebSocket, {
  CONNECTING: staticPropertyDescriptors, OPEN: staticPropertyDescriptors,
  CLOSING: staticPropertyDescriptors, CLOSED: staticPropertyDescriptors,
});

module.exports = { WebSocket, CloseEvent, ErrorEvent };
