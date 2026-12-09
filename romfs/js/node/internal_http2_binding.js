// node:internal/http2_binding — what Node's internalBinding('http2') gives
// lib/internal/http2/core.js: Node's src/node_http2.cc (MIT) in JS, on the
// nghttp2 sessions of nxsh_http2.cpp (nx.h2Session). Streams, their write
// queues, pings, settings, the scopes that schedule writes and the calls
// into core.js's callbacks follow node_http2.cc step by step.
'use strict';

const nx = internal.nx;
const { setImmediate } = internal.timers;
const { stream_wrap: { streamBaseState, WriteWrap }, uv } = require('internal/net_binding');

let Buffer;
function lazyBuffer() {
  Buffer ??= require('buffer').Buffer;
  return Buffer;
}

const kReadBytesOrError = 0;
const kArrayBufferOffset = 1;
const kBytesWritten = 2;
const kLastWriteWasAsync = 3;
const UV_EOF = uv.UV_EOF;
const UV_EPIPE = uv.UV_EPIPE;
const UV_ECANCELED = uv.UV_ECANCELED;

// ── nghttp2's numbers ──

const NGHTTP2_DATA = 0;
const NGHTTP2_HEADERS = 1;
const NGHTTP2_PRIORITY = 2;
const NGHTTP2_SETTINGS = 4;
const NGHTTP2_PUSH_PROMISE = 5;
const NGHTTP2_PING = 6;
const NGHTTP2_GOAWAY = 7;
const NGHTTP2_ALTSVC = 10;
const NGHTTP2_ORIGIN = 12;
const NGHTTP2_FLAG_END_STREAM = 1;
const NGHTTP2_FLAG_ACK = 1;
const NGHTTP2_NV_FLAG_NO_INDEX = 1;
const NGHTTP2_HCAT_HEADERS = 3;
const NGHTTP2_CANCEL = 8;
const NGHTTP2_REFUSED_STREAM = 7;
const NGHTTP2_ENHANCE_YOUR_CALM = 11;
const NGHTTP2_ERR_PROTO = -505;
const NGHTTP2_ERR_STREAM_CLOSED = -510;
const NGHTTP2_ERR_STREAM_CLOSING = -511;
const NGHTTP2_ERR_DEFERRED = -508;
const NGHTTP2_ERR_FLOW_CONTROL = -524;
const NGHTTP2_ERR_PAUSE = -526;
const NGHTTP2_ERR_SESSION_CLOSING = -530;
const NGHTTP2_ERR_SETTINGS_EXPECTED = -536;
const NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE = -521;
const NGHTTP2_ERR_CALLBACK_FAILURE = -902;
const STREAM_OPTION_EMPTY_PAYLOAD = 1;
const STREAM_OPTION_GET_TRAILERS = 2;

// What node_http2.cc's TranslateNghttp2ErrorCode makes of a library error.
function translateError(err) {
  switch (err) {
    case NGHTTP2_ERR_STREAM_CLOSED: return 5;
    case -523: return 9;   // HEADER_COMP: COMPRESSION_ERROR
    case -522: return 6;   // FRAME_SIZE_ERROR
    case NGHTTP2_ERR_FLOW_CONTROL: return 3;
    case -533: return NGHTTP2_REFUSED_STREAM;
    case NGHTTP2_ERR_PROTO:
    case -531:             // HTTP_HEADER
    case -532:             // HTTP_MESSAGING
      return 1;
    default: return 2;
  }
}

// ── the shared buffers ──

const IDX_SETTINGS_COUNT = 7;
const MAX_ADDITIONAL_SETTINGS = 10;
const sessionState = new Float64Array(9);
const streamState = new Float64Array(6);
const streamStats = new Float64Array(6);
const sessionStats = new Float64Array(9);
const optionsBuffer = new Uint32Array(14);
const settingsBuffer = new Uint32Array(IDX_SETTINGS_COUNT + 1 + 1 + 2 * MAX_ADDITIONAL_SETTINGS);

// IDX_SETTINGS_* to the settings' ids, and their defaults.
const settingsIds = [1, 2, 4, 5, 3, 6, 8];
const settingsDefaults = [4096, 1, 65535, 16384, 0xffffffff, 65535, 0];

const IDX_OPTIONS_MAX_DEFLATE_DYNAMIC_TABLE_SIZE = 0;
const IDX_OPTIONS_MAX_RESERVED_REMOTE_STREAMS = 1;
const IDX_OPTIONS_MAX_SEND_HEADER_BLOCK_LENGTH = 2;
const IDX_OPTIONS_PEER_MAX_CONCURRENT_STREAMS = 3;
const IDX_OPTIONS_PADDING_STRATEGY = 4;
const IDX_OPTIONS_MAX_HEADER_LIST_PAIRS = 5;
const IDX_OPTIONS_MAX_OUTSTANDING_PINGS = 6;
const IDX_OPTIONS_MAX_OUTSTANDING_SETTINGS = 7;
const IDX_OPTIONS_MAX_SESSION_MEMORY = 8;
const IDX_OPTIONS_MAX_SETTINGS = 9;
const IDX_OPTIONS_STREAM_RESET_RATE = 10;
const IDX_OPTIONS_STREAM_RESET_BURST = 11;
const IDX_OPTIONS_STRICT_HTTP_FIELD_WHITESPACE_VALIDATION = 12;
const IDX_OPTIONS_FLAGS = 13;

// SessionJSFields: bitfield, two listener counts, then two uint32s.
const kBitfield = 0;
const kSessionPriorityListenerCount = 1;
const kSessionFrameErrorListenerCount = 2;
const kSessionMaxInvalidFrames = 4;
const kSessionMaxRejectedStreams = 8;
const kSessionUint8FieldCount = 12;
const kSessionHasRemoteSettingsListeners = 0;
const kSessionRemoteSettingsIsUpToDate = 1;
const kSessionHasPingListeners = 2;
const kSessionHasAltsvcListeners = 3;

const kDefaultMaxSessionMemory = 10000000;
const DEFAULT_MAX_HEADER_LIST_PAIRS = 128;
const MAX_MAX_HEADER_LIST_SIZE = 16777215;
// What node_http2.cc counts for the objects it keeps, against maxSessionMemory.
const kStreamSize = 280;
const kPingSize = 80;
const kSettingsSize = 200;

// The settings Http2Settings::Init takes from settingsBuffer: [id, value, ...].
function settingsEntries() {
  const flags = settingsBuffer[IDX_SETTINGS_COUNT];
  const out = [];
  for (let i = 0; i < IDX_SETTINGS_COUNT; i++) {
    if (flags & (1 << i)) out.push(settingsIds[i], settingsBuffer[i]);
  }
  const extra = settingsBuffer[IDX_SETTINGS_COUNT + 1];
  for (let i = 0; i < extra; i++) {
    out.push(settingsBuffer[IDX_SETTINGS_COUNT + 2 + i * 2], settingsBuffer[IDX_SETTINGS_COUNT + 3 + i * 2]);
  }
  return out;
}

function hrtime() { return process.hrtime.bigint(); }
const msSince = (start) => Number(hrtime() - start) / 1e6;

let callbacks = null;   // setCallbackFunctions: core.js's functions
const cb = (name) => callbacks[name];

// Node's callback scopes. A call into JS (MakeCallback) is a scope; when it
// ends and no other is open, the ticks and microtasks queued run, there and
// then. Reads and write completions come from the loop with none open, so
// each core.js callback they lead to gets its ticks run before nghttp2 goes
// on, as in Node.
let scopeDepth = 0;
let loopEntries = 0;
function fromLoop(fn) {
  if (scopeDepth > 0) return fn();
  loopEntries++;
  try {
    return fn();
  } finally {
    loopEntries--;
  }
}
// A throw with no JS below (an entry from the loop) is an uncaught exception
// there and then, as V8's message listener makes it in Node; the binding
// goes on. With JS below, it goes up to that JS.
function mc(fn, thisArg, ...args) {
  if (typeof fn !== 'function') return undefined;
  const outermost = scopeDepth === 0 && loopEntries > 0;
  scopeDepth++;
  let ret;
  try {
    ret = Reflect.apply(fn, thisArg, args);
  } catch (err) {
    if (!outermost) throw err;
    internal.fatal(err, 'uncaughtException');
    return undefined;
  } finally {
    scopeDepth--;
  }
  if (outermost) {
    for (;;) {
      try {
        do {
          internal.drainTicks();
          nx.runMicrotasks();
        } while (internal.hasTicks());
        break;
      } catch (err) {
        internal.fatal(err, 'uncaughtException');
      }
    }
  }
  return ret;
}

// ── Http2Session ──

class Http2Session {
  constructor(type) {
    this._type = type;
    const flags = optionsBuffer[IDX_OPTIONS_FLAGS];
    const has = (i) => (flags & (1 << i)) !== 0;
    const val = (i) => (has(i) ? optionsBuffer[i] : -1);
    const opts = [
      val(IDX_OPTIONS_PEER_MAX_CONCURRENT_STREAMS), val(IDX_OPTIONS_PADDING_STRATEGY),
      val(IDX_OPTIONS_MAX_DEFLATE_DYNAMIC_TABLE_SIZE), val(IDX_OPTIONS_MAX_RESERVED_REMOTE_STREAMS),
      val(IDX_OPTIONS_MAX_SEND_HEADER_BLOCK_LENGTH), val(IDX_OPTIONS_MAX_SETTINGS),
      val(IDX_OPTIONS_STRICT_HTTP_FIELD_WHITESPACE_VALIDATION),
      has(IDX_OPTIONS_STREAM_RESET_RATE) ? val(IDX_OPTIONS_STREAM_RESET_BURST) : -1,
      has(IDX_OPTIONS_STREAM_RESET_BURST) ? val(IDX_OPTIONS_STREAM_RESET_RATE) : -1,
    ];
    this._maxSessionMemory = has(IDX_OPTIONS_MAX_SESSION_MEMORY) ?
      optionsBuffer[IDX_OPTIONS_MAX_SESSION_MEMORY] * 1000000 : kDefaultMaxSessionMemory;
    const pairs = has(IDX_OPTIONS_MAX_HEADER_LIST_PAIRS) ?
      optionsBuffer[IDX_OPTIONS_MAX_HEADER_LIST_PAIRS] : DEFAULT_MAX_HEADER_LIST_PAIRS;
    this._maxHeaderPairs = Math.max(pairs, type === 0 ? 4 : 1);
    this._maxPings = has(IDX_OPTIONS_MAX_OUTSTANDING_PINGS) ? optionsBuffer[IDX_OPTIONS_MAX_OUTSTANDING_PINGS] : 10;
    this._maxSettings = has(IDX_OPTIONS_MAX_OUTSTANDING_SETTINGS) ?
      optionsBuffer[IDX_OPTIONS_MAX_OUTSTANDING_SETTINGS] : 10;

    this.fields = new Uint8Array(kSessionUint8FieldCount);
    this._fieldsView = new DataView(this.fields.buffer);
    this._fieldsView.setUint32(kSessionMaxInvalidFrames, 1000, true);
    this._fieldsView.setUint32(kSessionMaxRejectedStreams, 100, true);

    this._streams = new Map();
    this._memory = 0;
    this._pings = [];
    this._settingsQ = [];
    this._pendingRst = [];
    this._outgoingReqs = [];
    this._outgoingLength = 0;
    this._stream = null;          // the socket handle consumed
    this._prevOnread = null;
    this._buf = null;             // bytes read and not yet given to nghttp2
    this._inScope = false;
    this._writeScheduled = false;
    this._closing = false;
    this._destroyed = false;
    this._sending = false;
    this._writeInProgress = false;
    this._readingStopped = false;
    this._receivePaused = false;
    this._receiving = false;
    this._closePending = false;
    this._pendingCloseCode = 0;
    this._pendingCloseSocketClosed = false;
    this._gracefulClose = false;
    this._goawayInitiated = false;
    this._internalGoawaySent = false;
    this._customRecvError = null;
    this._invalidFrames = 0;
    this._rejectedStreams = 0;
    this._chunksSent = 0;
    this._localCustom = [];       // [id, value] pairs
    this._remoteCustom = [];
    this._asyncId = -1;
    this.chunksSentSinceLastWrite = 0;
    this.ondone = undefined;
    this.ongracefulclosecomplete = undefined;

    // Settings ids above the standard ones that the peer may send.
    const extra = settingsBuffer[IDX_SETTINGS_COUNT + 1];
    for (let i = 0; i < extra; i++) {
      this._remoteCustom.push([(settingsBuffer[IDX_SETTINGS_COUNT + 2 + i * 2] & 0xffff) | 0x10000, 0]);
    }

    const self = this;
    this._h = nx.h2Session(type, opts, {
      beginHeaders(id, cat) { return self._onBeginHeaders(id, cat); },
      header(id, name, value, flags) { return self._onHeader(id, name, value, flags); },
      frame(f) { return self._onFrame(f); },
      invalidFrame(id, type, err, fatal) { return self._onInvalidFrame(err, fatal); },
      frameNotSent(streamId, type, err, frameId) { return self._onFrameNotSent(streamId, type, err, frameId); },
      frameSent(type) { return self._onFrameSent(type); },
      streamClose(id, code) { return self._onStreamClose(id, code); },
      data(id, flags, bytes) { return self._onData(id, bytes); },
      error(code) { return self._onNghttpError(code); },
      read(id, room) { return self._onRead(id, room); },
    });
  }

  get _maxInvalidFrames() { return this._fieldsView.getUint32(kSessionMaxInvalidFrames, true); }
  get _maxRejectedStreams() { return this._fieldsView.getUint32(kSessionMaxRejectedStreams, true); }

  getAsyncId() { return this._asyncId; }
  getProviderType() { return 13; }   // HTTP2SESSION

  // Http2Scope: the outermost one schedules a write when it ends.
  _enter() {
    if (this._inScope || this._writeScheduled) return false;
    this._inScope = true;
    return true;
  }
  _exit(entered) {
    if (!entered) return;
    this._inScope = false;
    if (!this._writeScheduled) this._maybeScheduleWrite();
  }

  _hasMemory(n) { return this._memory + this._h.memory() + n <= this._maxSessionMemory; }

  // ── reading ──

  consume(handle) {
    this._stream = handle;
    this._prevOnread = handle.onread;
    handle.onread = (arrayBuffer) => {
      const nread = streamBaseState[kReadBytesOrError];
      if (nread <= 0) {
        if (nread < 0 && typeof this._prevOnread === 'function') this._prevOnread.call(handle, arrayBuffer);
        return;
      }
      const bytes = new Uint8Array(arrayBuffer, streamBaseState[kArrayBufferOffset], nread);
      fromLoop(() => this._onStreamRead(bytes));
    };
  }

  receive(data) {
    const bytes = new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
    this._onStreamRead(bytes.slice());
  }

  _onStreamRead(bytes) {
    const entered = this._enter();
    try {
      sessionStats[7] += bytes.length;
      if (this._buf !== null && this._buf.length > 0) {
        const all = new Uint8Array(this._buf.length + bytes.length);
        all.set(this._buf);
        all.set(bytes, this._buf.length);
        bytes = all;
      }
      this._buf = bytes;
      this._consumeData();
      this._maybeStopReading();
    } finally {
      this._exit(entered);
    }
  }

  _consumeData() {
    const buf = this._buf;
    this._receivePaused = false;
    this._customRecvError = null;
    this._receiving = true;
    let ret;
    try {
      ret = this._h.recv(buf);
    } finally {
      this._receiving = false;
    }
    if (this._receivePaused) {
      this._buf = buf.subarray(ret);
    } else {
      this._buf = null;
    }
    this._maybeFinishPendingClose();
    if (this._closePending && !this._destroyed) {
      this._closePending = false;
      this._finishClose(this._pendingCloseCode, this._pendingCloseSocketClosed);
    }
    if (ret >= 0 && !this._destroyed) this._sendPendingData();
    if (ret < 0) mc(cb('error'), this, ret, this._customRecvError);
  }

  _maybeStopReading() {
    if (this._readingStopped || this._closing || this._stream === null) return;
    if (!this._h.wantRead() || this._writeInProgress) {
      this._readingStopped = true;
      this._stream.readStop();
    }
  }

  // ── nghttp2's callbacks ──

  _onBeginHeaders(id, cat) {
    const stream = this._streams.get(id);
    if (stream === undefined) {
      if (!this._canAddStream()) {
        if (this._rejectedStreams++ > this._maxRejectedStreams) return NGHTTP2_ERR_CALLBACK_FAILURE;
        this._h.rstStream(id, NGHTTP2_ENHANCE_YOUR_CALM);
        return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
      }
      this._rejectedStreams = 0;
      new Http2Stream(this, id, cat, 0);
    } else if (!stream._destroyed) {
      stream._startHeaders(cat);
    }
    return 0;
  }

  _canAddStream() {
    const max = this._h.localSettings()[4];
    return this._streams.size < max && this._hasMemory(kStreamSize);
  }

  _onHeader(id, name, value, flags) {
    const stream = this._streams.get(id);
    if (stream === undefined) return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
    if (!stream._destroyed && !stream._addHeader(name, value, flags)) {
      stream._submitRstStream(NGHTTP2_ENHANCE_YOUR_CALM);
      return NGHTTP2_ERR_TEMPORAL_CALLBACK_FAILURE;
    }
    return 0;
  }

  _onFrame(f) {
    sessionStats[2]++;
    switch (f.type) {
      case NGHTTP2_DATA: return this._handleData(f);
      case NGHTTP2_PUSH_PROMISE:
      case NGHTTP2_HEADERS: this._handleHeaders(f); break;
      case NGHTTP2_SETTINGS: this._handleSettings(f); break;
      case NGHTTP2_PRIORITY: this._handlePriority(f); break;
      case NGHTTP2_GOAWAY: this._handleGoaway(f); break;
      case NGHTTP2_PING: this._handlePing(f); break;
      case NGHTTP2_ALTSVC: this._handleAltsvc(f); break;
      case NGHTTP2_ORIGIN: mc(cb('origin'), this, f.origins); break;
    }
    return 0;
  }

  _handleData(f) {
    const stream = this._streams.get(f.id);
    if (stream !== undefined && !stream._destroyed && (f.flags & NGHTTP2_FLAG_END_STREAM)) {
      stream._emitRead(UV_EOF);
    } else if (f.length === 0) {
      if (this._invalidFrames++ > this._maxInvalidFrames) {
        this._customRecvError = 'ERR_HTTP2_TOO_MANY_INVALID_FRAMES';
        return 1;
      }
    }
    return 0;
  }

  _handleHeaders(f) {
    const stream = this._streams.get(f.id);
    if (stream === undefined || stream._destroyed) return;
    const headers = stream._headers;
    const sensitive = [];
    for (let i = 0; i < stream._headerFlags.length; i++) {
      if (stream._headerFlags[i] & NGHTTP2_NV_FLAG_NO_INDEX) sensitive.push(headers[i * 2]);
    }
    stream._headers = [];
    stream._headerFlags = [];
    stream._retainedLength += stream._headersLength;
    stream._headersLength = 0;
    mc(cb('headers'), this, stream, f.id, stream._cat, f.flags, headers, sensitive);
  }

  _handlePriority(f) {
    if (this.fields[kSessionPriorityListenerCount] === 0) return;
    mc(cb('priority'), this, f.id, f.parent, f.weight, f.exclusive);
  }

  _handleGoaway(f) {
    const data = f.opaqueData === undefined ? undefined :
      lazyBuffer().from(f.opaqueData.buffer, f.opaqueData.byteOffset, f.opaqueData.length);
    mc(cb('goaway_data'), this, f.errorCode, f.lastStreamId, data);
  }

  _handleAltsvc(f) {
    if (!(this.fields[kBitfield] & (1 << kSessionHasAltsvcListeners))) return;
    mc(cb('altsvc'), this, f.id, f.origin, f.value);
  }

  _handlePing(f) {
    if (f.flags & NGHTTP2_FLAG_ACK) {
      const ping = this._popPing();
      if (ping === undefined) {
        mc(cb('error'), this, NGHTTP2_ERR_PROTO);
        return;
      }
      ping._done(true, f.payload);
      return;
    }
    if (!(this.fields[kBitfield] & (1 << kSessionHasPingListeners))) return;
    mc(cb('ping'), this, lazyBuffer().from(f.payload.buffer, f.payload.byteOffset, 8));
  }

  _handleSettings(f) {
    if (!(f.flags & NGHTTP2_FLAG_ACK)) {
      this.fields[kBitfield] &= ~(1 << kSessionRemoteSettingsIsUpToDate);
      if (this._remoteCustom.length > 0) {
        const iv = f.settings;
        for (let i = 0; i < iv.length; i += 2) {
          if (iv[i] < IDX_SETTINGS_COUNT) continue;
          for (const entry of this._remoteCustom) {
            if ((entry[0] & 0xffff) === iv[i]) {
              entry[0] = iv[i];
              entry[1] = iv[i + 1];
              break;
            }
          }
        }
      }
      if (!(this.fields[kBitfield] & (1 << kSessionHasRemoteSettingsListeners))) return;
      mc(cb('settings'), this);
      return;
    }
    const settings = this._settingsQ.shift();
    if (settings !== undefined) {
      this._memory -= kSettingsSize;
      settings._done(true);
      return;
    }
    mc(cb('error'), this, NGHTTP2_ERR_PROTO);
  }

  _onInvalidFrame(err, fatal) {
    if (this._invalidFrames++ > this._maxInvalidFrames) {
      this._customRecvError = 'ERR_HTTP2_TOO_MANY_INVALID_FRAMES';
      return 1;
    }
    if (fatal || err === NGHTTP2_ERR_STREAM_CLOSED || err === NGHTTP2_ERR_FLOW_CONTROL || err === NGHTTP2_ERR_PROTO) {
      mc(cb('error'), this, err);
    }
    return 0;
  }

  _onFrameNotSent(streamId, type, err, frameId) {
    if (err === NGHTTP2_ERR_SESSION_CLOSING || err === NGHTTP2_ERR_STREAM_CLOSED ||
        err === NGHTTP2_ERR_STREAM_CLOSING) {
      const stream = this._streams.get(frameId);
      if (stream !== undefined && !stream._destroyed && stream._headers.length > 0) {
        stream._clearHeaders();
      }
      if (type !== NGHTTP2_GOAWAY) return 0;
    }
    mc(cb('frame_error'), this, streamId, type, translateError(err));
    return 0;
  }

  _onFrameSent(type) {
    sessionStats[3]++;
    if (type === NGHTTP2_GOAWAY && !this._closing && !this._destroyed && !this._gracefulClose &&
        !this._goawayInitiated) {
      this._internalGoawaySent = true;
    }
    return 0;
  }

  _onStreamClose(id, code) {
    const stream = this._streams.get(id);
    if (stream === undefined || stream._destroyed) return 0;
    stream._closed = true;
    stream._code = code;
    let answer;
    try {
      answer = mc(cb('stream_close'), stream, code);
    } catch (err) {
      stream.destroy();
      throw err;
    }
    if (answer === false) stream.destroy();
    return 0;
  }

  _onData(id, bytes) {
    const len = bytes.length;
    this._h.consumeConnection(len);
    const stream = this._streams.get(id);
    if (stream === undefined || stream._destroyed) return 0;
    streamStats[5] += len;
    stream._emitRead(len, bytes);
    if (!stream._destroyed) {
      if (stream._reading) this._h.consumeStream(id, len);
      else stream._consumedWhilePaused += len;
      if (this._outgoingLength > 4096 || stream._available > 4096) this._sendPendingData();
    }
    if (this._writeInProgress) {
      this._receivePaused = true;
      return NGHTTP2_ERR_PAUSE;
    }
    return 0;
  }

  _onNghttpError(code) {
    if (code === NGHTTP2_ERR_SETTINGS_EXPECTED) mc(cb('error'), this, NGHTTP2_ERR_PROTO);
    return 0;
  }

  // A DATA frame's payload, from the stream's write queue (Provider::Stream::OnRead).
  _onRead(id, room) {
    const stream = this._streams.get(id);
    if (stream === undefined) return [null, 0];
    const queue = stream._queue;
    while (queue.length > 0 && queue[0].bytes.length === 0) {
      const done = queue.shift();
      if (done.req) mc(done.req.oncomplete, done.req, 0);
    }
    let out = null;
    let amount = 0;
    if (queue.length > 0) {
      amount = Math.min(stream._available, room);
      if (amount > 0) {
        out = new Uint8Array(amount);
        let at = 0;
        while (at < amount) {
          const head = queue[0];
          const n = Math.min(head.bytes.length, amount - at);
          out.set(head.bytes.subarray(0, n), at);
          at += n;
          head.bytes = head.bytes.subarray(n);
          if (head.bytes.length > 0) break;
          queue.shift();
          if (head.req) {
            this._outgoingReqs.push(head.req);
            head.req._h2stream = stream;
          }
        }
        stream._available -= amount;
        this._memory -= amount;
      }
    }
    if (amount === 0 && stream._writable) {
      if (stream._available > 0 || !stream._writable) return this._onRead(id, room);
      return NGHTTP2_ERR_DEFERRED;
    }
    let flags = 0;
    if (stream._available === 0 && !stream._writable) {
      flags |= 1;
      if (stream._hasTrailers) {
        flags |= 2;
        stream._hasTrailers = false;
        mc(cb('stream_trailers'), stream);
      }
    }
    streamStats[4] += amount;
    return [out, flags];
  }

  // ── writing ──

  _maybeScheduleWrite() {
    if (this._h === null) return;
    if (this._h.wantWrite()) {
      this._writeScheduled = true;
      setImmediate(() => {
        if (!this._writeScheduled) return;
        this._sendPendingData();
      });
    }
  }

  // 0 when done, 1 when a send was already under way.
  _sendPendingData() {
    if (this._destroyed) return 0;
    this._writeScheduled = false;
    if (this._sending) return 1;
    this._sending = true;
    const out = this._h.send();
    if (this._stream === null) {
      this._clearOutgoing(UV_ECANCELED);
      return 0;
    }
    if (out === null || typeof out === 'number') {
      this._clearOutgoing(0);
      return 0;
    }
    sessionStats[6] += out.length;
    this._outgoingLength = out.length;
    this._chunksSent++;
    this._writeInProgress = true;
    const req = new WriteWrap();
    req.oncomplete = (status) => fromLoop(() => this._onStreamAfterWrite(status));
    req.handle = this._stream;
    const err = this._stream.writeBuffer(req, lazyBuffer().from(out.buffer, out.byteOffset, out.length));
    if (err !== 0 || !streamBaseState[kLastWriteWasAsync]) {
      this._writeInProgress = false;
      this._clearOutgoing(err);
      this._maybeNotifyGracefulCloseComplete();
    }
    this._maybeStopReading();
    if (this._internalGoawaySent || this._hasStreamsAbandoned()) {
      this._internalGoawaySent = false;
      if (!this._closing && !this._destroyed) mc(cb('error'), this, NGHTTP2_ERR_PROTO);
    }
    return 0;
  }

  _clearOutgoing(status) {
    this._sending = false;
    if (this._outgoingReqs.length > 0) {
      const reqs = this._outgoingReqs;
      this._outgoingReqs = [];
      this._outgoingLength = 0;
      for (const req of reqs) mc(req.oncomplete, req, 0);
    } else {
      this._outgoingLength = 0;
    }
    if (this._pendingRst.length > 0) {
      const ids = this._pendingRst;
      this._pendingRst = [];
      this._sendPendingData();
      for (const id of ids) {
        const stream = this._streams.get(id);
        if (stream !== undefined) stream._flushRstStream();
      }
    }
  }

  _onStreamAfterWrite(status) {
    this._maybeNotifyGracefulCloseComplete();
    this._writeInProgress = false;
    this._clearOutgoing(status);
    if (this._readingStopped && !this._writeInProgress && this._h.wantRead() && this._stream !== null) {
      this._readingStopped = false;
      this._stream.readStart();
    }
    if (this._destroyed) {
      mc(this.ondone, this);
      if (this._stream !== null) {
        this._readingStopped = false;
        this._stream.readStart();
      }
      return;
    }
    if (this._buf !== null && this._buf.length > 0) {
      const entered = this._enter();
      try {
        this._consumeData();
      } finally {
        this._exit(entered);
      }
    }
    if (!this._writeScheduled && !this._destroyed) this._maybeScheduleWrite();
  }

  _hasPendingData() { return this._h.wantWrite() || this._h.wantRead(); }

  _hasStreamsAbandoned() {
    if (this._hasPendingData()) return false;
    for (const stream of this._streams.values()) {
      if (!stream._closed && !stream._destroyed) return true;
    }
    return false;
  }

  _maybeNotifyGracefulCloseComplete() {
    if (!this._gracefulClose) return;
    if (!this._h.wantWrite() && !this._h.wantRead() && typeof this.ongracefulclosecomplete === 'function') {
      mc(this.ongracefulclosecomplete, this);
    }
  }

  // ── closing ──

  destroy(code, socketClosed) {
    if (this._closing) return;
    this._closing = true;
    if (this._receiving) {
      this._closePending = true;
      this._pendingCloseCode = code >>> 0;
      this._pendingCloseSocketClosed = socketClosed === true;
      return;
    }
    this._finishClose(code >>> 0, socketClosed === true);
  }

  _maybeFinishPendingClose() {
    if (!this._closePending || this._destroyed) return;
    this._closePending = false;
    this._finishClose(this._pendingCloseCode, this._pendingCloseSocketClosed);
  }

  _finishClose(code, socketClosed) {
    if (this._stream !== null) {
      this._readingStopped = true;
      this._stream.readStop();
    }
    if (!socketClosed) {
      this._h.terminate(code);
      this._sendPendingData();
    } else if (this._stream !== null) {
      this._stream.onread = this._prevOnread;
      this._stream = null;
    }
    this._destroyed = true;
    if (!this._writeInProgress || this._stream === null) {
      mc(this.ondone, this);
      if (this._stream !== null) {
        this._readingStopped = false;
        this._stream.readStart();
      }
    }
    let ping;
    while ((ping = this._popPing()) !== undefined) {
      const p = ping;
      p._session = null;
      setImmediate(() => p._done(false));
    }
  }

  // ── streams ──

  _addStream(stream) {
    this._streams.set(stream._id, stream);
    sessionStats[4]++;
    sessionStats[8] = Math.max(sessionStats[8], this._streams.size);
    this._memory += kStreamSize;
  }

  _removeStream(id) {
    const stream = this._streams.get(id);
    if (stream === undefined) return undefined;
    this._streams.delete(id);
    stream._headers = [];
    stream._headerFlags = [];
    this._memory -= stream._headersLength + stream._retainedLength + kStreamSize;
    stream._headersLength = 0;
    stream._retainedLength = 0;
    return stream;
  }

  request(headers, options, parent, weight, exclusive) {
    const entered = this._enter();
    try {
      const ret = this._h.request(headers[0], headers[1], !(options & STREAM_OPTION_EMPTY_PAYLOAD),
                                  parent, weight, exclusive);
      if (ret <= 0) return ret;
      return new Http2Stream(this, ret, NGHTTP2_HCAT_HEADERS, options | 0);
    } finally {
      this._exit(entered);
    }
  }

  // ── what core.js calls ──

  origin(origins, count) {
    const entered = this._enter();
    try {
      const list = count > 0 ? String(origins).split('\0').slice(0, count) : [];
      this._h.origin(list);
    } finally {
      this._exit(entered);
    }
  }

  altsvc(id, origin, value) {
    const entered = this._enter();
    try {
      this._h.altsvc(id | 0, String(origin), String(value));
    } finally {
      this._exit(entered);
    }
  }

  ping(payload, callback) {
    const ping = new Http2Ping(this, callback);
    if (this._pings.length === this._maxPings) {
      ping._done(false);
      return false;
    }
    this._memory += kPingSize;
    ping._send(payload);
    this._pings.push(ping);
    return true;
  }

  _popPing() {
    const ping = this._pings.shift();
    if (ping !== undefined) this._memory -= kPingSize;
    return ping;
  }

  settings(callback) {
    const settings = new Http2Settings(this, callback);
    if (this._settingsQ.length === this._maxSettings) {
      settings._done(false);
      return false;
    }
    this._memory += kSettingsSize;
    settings._send();
    this._settingsQ.push(settings);
    return true;
  }

  _updateLocalCustom(entries) {
    for (let i = 0; i < entries.length; i += 2) {
      if (entries[i] < IDX_SETTINGS_COUNT) continue;
      const found = this._localCustom.find((e) => e[0] === entries[i]);
      if (found) found[1] = entries[i + 1];
      else if (this._localCustom.length < MAX_ADDITIONAL_SETTINGS) this._localCustom.push([entries[i], entries[i + 1]]);
    }
  }

  goaway(code, lastStreamID, opaqueData) {
    if (this._destroyed) return;
    this._goawayInitiated = true;
    const entered = this._enter();
    try {
      this._h.goaway(code >>> 0, lastStreamID | 0, ArrayBuffer.isView(opaqueData) ? opaqueData : undefined);
    } finally {
      this._exit(entered);
    }
  }

  hasPendingData() { return this._hasPendingData(); }
  setNextStreamID(id) { return this._h.setNextStreamId(id | 0) >= 0; }
  setLocalWindowSize(size) { return this._h.setLocalWindowSize(size | 0); }
  setGracefulClose() { this._gracefulClose = true; }

  updateChunksSent() {
    this.chunksSentSinceLastWrite = this._chunksSent;
    return this._chunksSent;
  }

  refreshState() { sessionState.set(this._h.state()); }

  localSettings() { this._updateSettings(this._h.localSettings(), this._localCustom); }
  remoteSettings() { this._updateSettings(this._h.remoteSettings(), this._remoteCustom); }

  // Http2Settings::Update: the seven settings, then the custom ones.
  _updateSettings(values, custom) {
    for (let i = 0; i < IDX_SETTINGS_COUNT; i++) settingsBuffer[i] = values[i];
    let count = 0;
    for (const [id, value] of custom) {
      if (id & ~0xffff) continue;
      const key = id & 0xffff;
      let j = 0;
      for (; j < count; j++) {
        if ((settingsBuffer[IDX_SETTINGS_COUNT + 2 + j * 2] & 0xffff) === key) {
          settingsBuffer[IDX_SETTINGS_COUNT + 3 + j * 2] = value;
          break;
        }
      }
      if (j === count && count < MAX_ADDITIONAL_SETTINGS) {
        settingsBuffer[IDX_SETTINGS_COUNT + 2 + count * 2] = key;
        settingsBuffer[IDX_SETTINGS_COUNT + 3 + count * 2] = value;
        count++;
      }
    }
    settingsBuffer[IDX_SETTINGS_COUNT + 1] = count;
  }
}

// ── Http2Stream: a stream handle (StreamBase) of its own ──

class Http2Stream {
  constructor(session, id, cat, options) {
    this._session = session;
    this._id = id;
    this._cat = cat;
    this._headers = [];
    this._headerFlags = [];
    this._headersLength = 0;
    this._retainedLength = 0;
    this._queue = [];
    this._available = 0;
    this._writable = true;
    this._reading = false;
    this._destroyed = false;
    this._closed = false;
    this._hasTrailers = (options & STREAM_OPTION_GET_TRAILERS) !== 0;
    this._code = 0;
    this._consumedWhilePaused = 0;
    this._maxHeaderPairs = session._maxHeaderPairs || DEFAULT_MAX_HEADER_LIST_PAIRS;
    this._maxHeaderLength = Math.min(session._h.localSettings()[5], MAX_MAX_HEADER_LIST_SIZE);
    this.onread = undefined;
    this.bytesRead = 0;
    this.bytesWritten = 0;
    this._userBuf = null;
    session._addStream(this);
    if (options & STREAM_OPTION_EMPTY_PAYLOAD) this.shutdown();
  }

  get isStreamBase() { return true; }
  get fd() { return -1; }
  get _externalStream() { return undefined; }
  getAsyncId() { return -1; }
  getProviderType() { return 14; }   // HTTP2STREAM
  useUserBuffer(buf) { this._userBuf = buf; }

  id() { return this._id; }

  _startHeaders(cat) {
    this._session._memory -= this._headersLength;
    this._headersLength = 0;
    this._headers = [];
    this._headerFlags = [];
    this._cat = cat;
  }

  _clearHeaders() {
    this._session._memory -= this._headersLength;
    this._headersLength = 0;
    this._headers = [];
    this._headerFlags = [];
  }

  _addHeader(name, value, flags) {
    if (name.length === 0) return true;
    const length = name.length + value.length + 32;
    if (!this._session._hasMemory(length) || this._headerFlags.length === this._maxHeaderPairs ||
        this._headersLength + length > this._maxHeaderLength) {
      return false;
    }
    this._headers.push(name, value);
    this._headerFlags.push(flags);
    this._headersLength += length;
    this._session._memory += length;
    return true;
  }

  // What the stream read, to core.js (the JS stream listener's onread).
  _emitRead(nread, bytes) {
    if (nread > 0) this.bytesRead += nread;
    if (nread > 0 && this._userBuf) {
      for (let off = 0; off < bytes.length && !this._destroyed;) {
        const n = Math.min(this._userBuf.length, bytes.length - off);
        this._userBuf.set(bytes.subarray(off, off + n));
        off += n;
        streamBaseState[kReadBytesOrError] = n;
        streamBaseState[kArrayBufferOffset] = 0;
        mc(this.onread, this, undefined);
      }
      return;
    }
    streamBaseState[kReadBytesOrError] = nread;
    streamBaseState[kArrayBufferOffset] = nread > 0 ? bytes.byteOffset : 0;
    mc(this.onread, this, nread > 0 ? bytes.buffer : undefined);
  }

  readStart() {
    if (this._destroyed) return 0;
    const session = this._session;
    const entered = session._enter();
    try {
      this._reading = true;
      session._h.consumeStream(this._id, this._consumedWhilePaused);
      this._consumedWhilePaused = 0;
    } finally {
      session._exit(entered);
    }
    return 0;
  }

  readStop() {
    if (!this._reading) return 0;
    this._reading = false;
    return 0;
  }

  // 1: done at once (core.js's shutdownWritable finishes it).
  shutdown() {
    if (this._destroyed || this._session === null) return UV_EPIPE;
    const session = this._session;
    const entered = session._enter();
    try {
      this._writable = false;
      session._h.resumeData(this._id);
    } finally {
      session._exit(entered);
    }
    return 1;
  }

  _write(req, chunks) {
    let total = 0;
    for (const c of chunks) total += c.length;
    streamBaseState[kBytesWritten] = total;
    streamBaseState[kLastWriteWasAsync] = 1;
    if (!this._writable || this._destroyed) return UV_EOF;
    const session = this._session;
    const entered = session._enter();
    try {
      for (let i = 0; i < chunks.length; i++) {
        this._queue.push({ bytes: chunks[i], req: i === chunks.length - 1 ? req : null });
      }
      if (chunks.length === 0) this._queue.push({ bytes: new Uint8Array(0), req });
      this._available += total;
      session._memory += total;
      this.bytesWritten += total;
      session._h.resumeData(this._id);
    } finally {
      session._exit(entered);
    }
    return 0;
  }

  writeBuffer(req, data) { return this._write(req, [toBytes(data)]); }
  writeUtf8String(req, s) { return this._write(req, [toBytes(s, 'utf8')]); }
  writeLatin1String(req, s) { return this._write(req, [toBytes(s, 'latin1')]); }
  writeAsciiString(req, s) { return this._write(req, [toBytes(s, 'ascii')]); }
  writeUcs2String(req, s) { return this._write(req, [toBytes(s, 'utf16le')]); }
  writev(req, chunks, allBuffers) {
    const parts = [];
    if (allBuffers) {
      for (let i = 0; i < chunks.length; i++) parts.push(toBytes(chunks[i]));
    } else {
      for (let i = 0; i < chunks.length; i += 2) parts.push(toBytes(chunks[i], chunks[i + 1]));
    }
    return this._write(req, parts);
  }

  destroy() {
    if (this._destroyed) return;
    const session = this._session;
    this._destroyed = true;
    if (session === null) return;
    if (session._receiving) {
      setImmediate(() => this._completeDestroy());
      return;
    }
    if (session._pendingRst.includes(this._id)) this._flushRstStream();
    this._completeDestroy();
  }

  _completeDestroy() {
    const session = this._session;
    if (session === null) return;
    if (session._pendingRst.includes(this._id)) this._flushRstStream();
    const removed = session._removeStream(this._id);
    if (removed !== undefined) {
      setImmediate(() => {
        const queue = this._queue;
        this._queue = [];
        for (const w of queue) if (w.req) mc(w.req.oncomplete, w.req, UV_ECANCELED);
        if (!session._outgoingReqs.some((r) => r._h2stream === this)) this._session = null;
      });
    }
  }

  // Http2Stream::SubmitRstStream: now, or once what is being sent is out.
  _submitRstStream(code) {
    if (this._destroyed && this._session === null) return;
    const session = this._session;
    this._code = code;
    if (session._receiving && this._available === 0) {
      if (code === NGHTTP2_CANCEL) {
        session._pendingRst.push(this._id);
        return;
      }
      this._flushRstStream();
      return;
    }
    if (session._inScope && code === NGHTTP2_CANCEL) {
      session._pendingRst.push(this._id);
      return;
    }
    if (session._inScope && code === NGHTTP2_REFUSED_STREAM) {
      this._flushRstStream();
      return;
    }
    if (session._sendPendingData() !== 0) {
      session._pendingRst.push(this._id);
      return;
    }
    this._flushRstStream();
  }

  _flushRstStream() {
    const session = this._session;
    if (session === null) return;
    const i = session._pendingRst.indexOf(this._id);
    if (i !== -1) session._pendingRst.splice(i, 1);
    const entered = session._enter();
    try {
      session._h.rstStream(this._id, this._code >>> 0);
    } finally {
      session._exit(entered);
    }
  }

  rstStream(code) { this._submitRstStream(code >>> 0); }

  respond(headers, options) {
    const session = this._session;
    const entered = session._enter();
    try {
      if (options & STREAM_OPTION_GET_TRAILERS) this._hasTrailers = true;
      if (!this._writable) options |= STREAM_OPTION_EMPTY_PAYLOAD;
      return session._h.respond(this._id, headers[0], headers[1], !(options & STREAM_OPTION_EMPTY_PAYLOAD));
    } finally {
      session._exit(entered);
    }
  }

  info(headers) { return this._scoped(() => this._session._h.info(this._id, headers[0], headers[1])); }
  trailers(headers) { return this._scoped(() => this._session._h.trailers(this._id, headers[0], headers[1])); }

  priority(parent, weight, exclusive, silent) {
    return this._scoped(() => this._session._h.priority(this._id, parent | 0, weight | 0, !!exclusive, !!silent));
  }

  pushPromise(headers, options) {
    const session = this._session;
    return this._scoped(() => {
      const ret = session._h.pushPromise(this._id, headers[0], headers[1]);
      if (ret <= 0) return ret;
      return new Http2Stream(session, ret, NGHTTP2_HCAT_HEADERS, options | 0);
    });
  }

  refreshState() { streamState.set(this._session._h.streamState(this._id)); }

  _scoped(fn) {
    const session = this._session;
    const entered = session._enter();
    try {
      return fn();
    } finally {
      session._exit(entered);
    }
  }
}

function toBytes(data, encoding) {
  if (typeof data === 'string') return lazyBuffer().from(data, encoding);
  if (data instanceof Uint8Array) return data;
  if (ArrayBuffer.isView(data)) return new Uint8Array(data.buffer, data.byteOffset, data.byteLength);
  return new Uint8Array(data);
}

// ── pings and settings waiting for their ACK ──

class Http2Ping {
  constructor(session, callback) {
    this._session = session;
    this._callback = callback;
    this._start = hrtime();
  }
  getAsyncId() { return -1; }
  getProviderType() { return 15; }   // HTTP2PING

  _send(payload) {
    let data = payload;
    if (data === undefined || data === null || !ArrayBuffer.isView(data)) {
      data = new Uint8Array(8);
      new DataView(data.buffer).setBigUint64(0, BigInt.asUintN(64, this._start), true);
    }
    const session = this._session;
    const entered = session._enter();
    try {
      session._h.ping(data, false);
    } finally {
      session._exit(entered);
    }
  }

  _done(ack, payload) {
    const duration = msSince(this._start);
    sessionStats[1] = duration * 1e6;
    const buf = payload === undefined ? undefined : lazyBuffer().from(payload.buffer, payload.byteOffset, 8);
    mc(this._callback, this, ack, duration, buf);
  }
}

class Http2Settings {
  constructor(session, callback) {
    this._session = session;
    this._callback = callback;
    this._start = hrtime();
    this._entries = settingsEntries();
  }
  getAsyncId() { return -1; }
  getProviderType() { return 16; }   // HTTP2SETTINGS

  _send() {
    const session = this._session;
    const entered = session._enter();
    try {
      session._updateLocalCustom(this._entries);
      session._h.settings(this._entries);
    } finally {
      session._exit(entered);
    }
  }

  _done(ack) { mc(this._callback, this, ack, msSince(this._start)); }
}

// ── respondWithFD's file: the fs binding's FileHandle, and stream_pipe's StreamPipe ──

// A file read as a stream, from `offset`, `length` bytes (-1: to its end).
class FileHandle {
  constructor(fd, offset, length) {
    this.fd = fd;
    this._pos = offset >= 0 ? offset : -1;
    this._left = length >= 0 ? length : -1;
    this.onread = undefined;
  }
  getAsyncId() { return -1; }
  getProviderType() { return 4; }   // FILEHANDLE
  close() {
    const fd = this.fd;
    this.fd = -1;
    if (fd < 0) return Promise.resolve();
    return new Promise((resolve, reject) => require('fs').close(fd, (err) => (err ? reject(err) : resolve())));
  }
  releaseFD() {
    const fd = this.fd;
    this.fd = -1;
    return fd;
  }
}

// Bytes from a FileHandle into a stream handle, a write at a time, then the
// sink's writable side shut.
class StreamPipe {
  constructor(source, sink) {
    this.source = source;
    this.sink = sink;
    this.onunpipe = undefined;
    this._done = false;
  }
  start() { this._next(); }
  unpipe() { this._finish(); }
  isClosed() { return this._done; }

  _next() {
    if (this._done) return;
    const src = this.source;
    const want = src._left >= 0 ? Math.min(65536, src._left) : 65536;
    if (want === 0 || src.fd < 0) {
      this._eof();
      return;
    }
    const buf = lazyBuffer().allocUnsafe(want);
    require('fs').read(src.fd, buf, 0, want, src._pos >= 0 ? src._pos : null, (err, n) => {
      if (this._done) return;
      if (err) {
        this._readEnd(typeof err.errno === 'number' ? err.errno : uv.UV_EIO);
        this._finish();
        return;
      }
      if (n === 0) {
        this._eof();
        return;
      }
      if (src._pos >= 0) src._pos += n;
      if (src._left >= 0) src._left -= n;
      const req = new WriteWrap();
      req.oncomplete = (status) => {
        if (status < 0) this._finish();
        else this._next();
      };
      const ret = this.sink.writeBuffer(req, buf.subarray(0, n));
      if (ret !== 0) this._finish();
    });
  }

  _readEnd(nread) {
    streamBaseState[kReadBytesOrError] = nread;
    streamBaseState[kArrayBufferOffset] = 0;
    if (typeof this.source.onread === 'function') this.source.onread(undefined);
  }

  _eof() {
    this._readEnd(UV_EOF);
    if (!this._done) this.sink.shutdown({ oncomplete() {} });
    this._finish();
  }

  _finish() {
    if (this._done) return;
    this._done = true;
    setImmediate(() => {
      if (typeof this.onunpipe === 'function') this.onunpipe();
    });
  }
}

// ── the binding's functions ──

function nghttp2ErrorString(code) { return nx.h2Strerror(code | 0); }

function refreshDefaultSettings() {
  let flags = 0;
  for (let i = 0; i < IDX_SETTINGS_COUNT; i++) {
    settingsBuffer[i] = settingsDefaults[i];
    flags |= 1 << i;
  }
  settingsBuffer[IDX_SETTINGS_COUNT] = flags;
  settingsBuffer[IDX_SETTINGS_COUNT + 1] = 0;
}

function packSettings() {
  const ab = nx.h2PackSettings(settingsEntries());
  return ab === undefined ? undefined : lazyBuffer().from(ab);
}

function setCallbackFunctions(error, priority, settings, ping, headers, frameError, goawayData, altsvc, origin,
                              streamTrailers, streamClose) {
  callbacks = {
    error, priority, settings, ping, headers, frame_error: frameError, goaway_data: goawayData, altsvc, origin,
    stream_trailers: streamTrailers, stream_close: streamClose,
  };
}

const nameForErrorCode = [
  'NGHTTP2_NO_ERROR', 'NGHTTP2_PROTOCOL_ERROR', 'NGHTTP2_INTERNAL_ERROR', 'NGHTTP2_FLOW_CONTROL_ERROR',
  'NGHTTP2_SETTINGS_TIMEOUT', 'NGHTTP2_STREAM_CLOSED', 'NGHTTP2_FRAME_SIZE_ERROR', 'NGHTTP2_REFUSED_STREAM',
  'NGHTTP2_CANCEL', 'NGHTTP2_COMPRESSION_ERROR', 'NGHTTP2_CONNECT_ERROR', 'NGHTTP2_ENHANCE_YOUR_CALM',
  'NGHTTP2_INADEQUATE_SECURITY', 'NGHTTP2_HTTP_1_1_REQUIRED',
];

const constants = require('internal/http2_constants');

module.exports = {
  sessionState, streamState, settingsBuffer, optionsBuffer, streamStats, sessionStats,
  kBitfield, kSessionPriorityListenerCount, kSessionFrameErrorListenerCount, kSessionMaxInvalidFrames,
  kSessionMaxRejectedStreams, kSessionUint8FieldCount, kSessionHasRemoteSettingsListeners,
  kSessionRemoteSettingsIsUpToDate, kSessionHasPingListeners, kSessionHasAltsvcListeners,
  nghttp2ErrorString, refreshDefaultSettings, packSettings, setCallbackFunctions,
  Http2Stream, Http2Session, nameForErrorCode, constants,
  FileHandle, StreamPipe,
};
