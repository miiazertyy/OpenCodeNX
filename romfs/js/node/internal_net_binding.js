// The natives under Node's lib/net.js, lib/dns.js and lib/internal/blocklist.js
// (its C++ bindings tcp_wrap, pipe_wrap, stream_wrap, uv, cares_wrap and
// block_list), on nx's sockets (nxsh_js.cpp: tcp*, sock*, tls*, dns*, netPoll).
'use strict';

const nx = internal.nx;
const { setImmediate } = internal.timers;

let Buffer;
function lazyBuffer() {
  Buffer ??= require('buffer').Buffer;
  return Buffer;
}

// ── uv ──

const errorMap = require('util').getSystemErrorMap();
const uv = {
  errname(err) { return require('util').getSystemErrorName(err); },
  getErrorMap() { return errorMap; },
  getErrorMessage(err) { return require('util').getSystemErrorMessage(err); },
};
for (const [err, [name]] of errorMap) uv[`UV_${name}`] = err;
const UV_EOF = -4095;
const UV_ECANCELED = -125;

// ── stream_wrap ──

const streamBaseState = new Int32Array(5);
const kReadBytesOrError = 0;
const kArrayBufferOffset = 1;
const kBytesWritten = 2;
const kLastWriteWasAsync = 3;

class WriteWrap { getAsyncId() { return -1; } }
class ShutdownWrap { getAsyncId() { return -1; } }
class LibuvStreamWrap {}

// ── The sockets: events from the loop's turn ──

const handles = new Map();   // native id → handle
const EV_CONN = 1;
const EV_CONNECT = 2;
const EV_DRAIN = 3;
const EV_SHUTDOWN = 4;
const EV_READ = 5;
const EV_SECURE = 6;
const EV_MESSAGE = 7;

function dispatch(ev) {
  const h = handles.get(ev[0]);
  if (!h) return;
  // A socket's callbacks run in the async context it was made in.
  internal.setFrame(h._frame);
  switch (ev[1]) {
    case EV_CONN: h._onConnection(ev[2], ev[3]); break;
    case EV_CONNECT: h._onConnect(ev[2]); break;
    case EV_DRAIN: h._onDrain(ev[2]); break;
    case EV_SHUTDOWN: h._onShutdown(ev[2]); break;
    case EV_READ: h._onRead(ev[2], ev[3]); break;
    case EV_SECURE: h._onSecure(ev[2], ev[3], ev[4], ev[5]); break;
    case EV_MESSAGE: h._onMessage(ev[2], ev[3], ev[4]); break;
  }
}

const previousPoll = internal.onPoll;
internal.onPoll = () => {
  if (previousPoll) previousPoll();
  if (!handles.size) return;
  const evs = nx.netPoll();
  for (let i = 0; i < evs.length; i++) {
    const ev = evs[i];
    internal.enqueue(() => dispatch(ev));
  }
};

let asyncIds = 1000;

function toBytes(data, encoding) {
  if (typeof data === 'string') return lazyBuffer().from(data, encoding);
  return data;
}

// A TCP handle as libuv keeps one: it holds the loop open while it listens,
// reads, connects, or has writes or a shutdown under way, and is ref'd.
class TCP {
  constructor(type, id) {
    this._id = id === undefined ? nx.tcpNew() : id;
    this._type = type;
    this._frame = internal.getFrame();
    handles.set(this._id, this);
    this.reading = false;
    this.onread = null;
    this.onconnection = null;
    this._readOn = false;
    this._listening = false;
    this._ref = true;
    this._alive = false;
    this._closed = false;
    this._connectReq = null;
    this._writeReqs = [];
    this._shutdownReq = null;
    this._secure = null;
    this._userBuf = null;
    this.bytesRead = 0;
    this.bytesWritten = 0;
    this._asyncId = asyncIds++;
  }

  _update() {
    const alive = !this._closed && this._ref && (this._listening || this._readOn || this._connectReq !== null ||
      this._writeReqs.length > 0 || this._shutdownReq !== null || this._secure !== null);
    if (alive !== this._alive) {
      this._alive = alive;
      if (alive) internal.ref();
      else internal.unref();
    }
  }

  get isStreamBase() { return true; }
  getAsyncId() { return this._asyncId; }
  // async_wrap's Providers numbers, as Node's: TCPSERVERWRAP 39, TCPWRAP 40.
  getProviderType() { return this._type === 1 ? 39 : 40; }
  get fd() { return -1; }

  open() { return uv.UV_EBADF; }
  setBlocking() { return 0; }
  fchmod() { return uv.UV_EINVAL; }
  setSimultaneousAccepts() {}
  useUserBuffer(buf) { this._userBuf = buf; }

  bind(address, port, flags) { return nx.tcpBind(this._id, address, port, 4, flags | 0); }
  bind6(address, port, flags) { return nx.tcpBind(this._id, address, port, 6, flags | 0); }

  listen(backlog) {
    const err = nx.tcpListen(this._id, backlog);
    if (err === 0) {
      this._listening = true;
      this._update();
    }
    return err;
  }

  _onConnection(status, id) {
    if (status < 0) {
      if (this.onconnection) this.onconnection(status);
      return;
    }
    const client = new TCP(0, id);
    if (this.onconnection) this.onconnection(0, client);
    else client.close();
  }

  connect(req, address, port) { return this._connect(req, address, port, 4); }
  connect6(req, address, port) { return this._connect(req, address, port, 6); }
  _connect(req, address, port, family) {
    const err = nx.tcpConnect(this._id, address, port, family);
    if (err) return err;
    this._connectReq = req;
    this._update();
    return 0;
  }
  _onConnect(status) {
    const req = this._connectReq;
    this._connectReq = null;
    this._update();
    if (req && typeof req.oncomplete === 'function') req.oncomplete(status, this, req, true, true);
  }

  readStart() {
    if (this._closed) return uv.UV_EBADF;
    this._readOn = true;
    nx.sockRead(this._id, true);
    this._update();
    return 0;
  }
  readStop() {
    this._readOn = false;
    if (!this._closed) nx.sockRead(this._id, false);
    this._update();
    return 0;
  }
  _onRead(nread, arrayBuffer) {
    if (nread < 0) {
      this._readOn = false;
      this._update();
    } else {
      this.bytesRead += nread;
    }
    if (typeof this.onread !== 'function') return;
    if (nread > 0 && this._userBuf) {
      // Into the buffer the stream gave (net's onread option), a piece at a time.
      const src = new Uint8Array(arrayBuffer);
      for (let off = 0; off < src.length && !this._closed;) {
        const n = Math.min(this._userBuf.length, src.length - off);
        this._userBuf.set(src.subarray(off, off + n));
        off += n;
        streamBaseState[kReadBytesOrError] = n;
        streamBaseState[kArrayBufferOffset] = 0;
        this.onread(undefined);
      }
      return;
    }
    streamBaseState[kReadBytesOrError] = nread;
    streamBaseState[kArrayBufferOffset] = 0;
    this.onread(nread > 0 ? arrayBuffer : undefined);
  }

  _write(req, bytes) {
    streamBaseState[kBytesWritten] = bytes.length;
    streamBaseState[kLastWriteWasAsync] = 0;
    if (this._closed) return uv.UV_EBADF;
    const left = nx.sockWrite(this._id, bytes);
    if (left < 0) return left;
    this.bytesWritten += bytes.length;
    if (left === 0 && this._writeReqs.length === 0) return 0;
    streamBaseState[kLastWriteWasAsync] = 1;
    this._writeReqs.push(req);
    this._update();
    return 0;
  }
  writeBuffer(req, data) { return this._write(req, data); }
  writeUtf8String(req, s) { return this._write(req, toBytes(s, 'utf8')); }
  writeLatin1String(req, s) { return this._write(req, toBytes(s, 'latin1')); }
  writeAsciiString(req, s) { return this._write(req, toBytes(s, 'ascii')); }
  writeUcs2String(req, s) { return this._write(req, toBytes(s, 'utf16le')); }
  writev(req, chunks, allBuffers) {
    const parts = [];
    if (allBuffers) {
      for (let i = 0; i < chunks.length; i++) parts.push(chunks[i]);
    } else {
      for (let i = 0; i < chunks.length; i += 2) parts.push(toBytes(chunks[i], chunks[i + 1]));
    }
    return this._write(req, lazyBuffer().concat(parts));
  }
  _onDrain(status) {
    const reqs = this._writeReqs;
    this._writeReqs = [];
    this._update();
    for (const req of reqs) req.oncomplete(status);
  }

  shutdown(req) {
    if (this._closed) return uv.UV_ENOTCONN;
    const err = nx.sockShutdown(this._id);
    if (err) return err;
    this._shutdownReq = req;
    this._update();
    return 0;
  }
  _onShutdown(status) {
    const req = this._shutdownReq;
    this._shutdownReq = null;
    this._update();
    if (req) req.oncomplete(status);
  }

  getsockname(out) { return this._name(out, false); }
  getpeername(out) { return this._name(out, true); }
  _name(out, peer) {
    if (this._closed) return uv.UV_EBADF;
    const r = nx.sockName(this._id, peer);
    if (typeof r === 'number') return r;
    out.address = r[0];
    out.family = r[2];
    out.port = r[1];
    return 0;
  }

  setNoDelay(enable) { return this._closed ? 0 : nx.sockOpt(this._id, 0, !!enable, 0); }
  setKeepAlive(enable, delay) { return this._closed ? 0 : nx.sockOpt(this._id, 1, !!enable, delay | 0); }

  ref() { this._ref = true; this._update(); }
  unref() { this._ref = false; this._update(); }
  hasRef() { return this._ref && !this._closed; }

  // TLS on this connection (node:tls): bytes written meanwhile wait for it.
  _startTLS(opts, callback) {
    const err = nx.tlsStart(this._id, opts.servername || '', !!opts.verify,
                             opts.verifyHost !== false, opts.ca, opts.cert, opts.key);
    if (err) return err;
    this._secure = callback;
    this._update();
    return 0;
  }
  _onSecure(status, code, message, hostChecked) {
    const cb = this._secure;
    this._secure = null;
    this._update();
    if (cb) cb(status, code, message, hostChecked);
  }
  _tlsInfo() { return nx.tlsInfo(this._id); }

  close(callback) { this._close(false, callback); }
  reset(callback) {
    this._close(true, callback);
    return 0;
  }
  _close(rst, callback) {
    if (this._closed) return;
    this._closed = true;
    nx.sockClose(this._id, rst);
    handles.delete(this._id);
    this._update();
    // What was under way ends as libuv ends it: canceled.
    const connect = this._connectReq;
    const writes = this._writeReqs;
    const shutdown = this._shutdownReq;
    this._connectReq = null;
    this._writeReqs = [];
    this._shutdownReq = null;
    this._secure = null;
    setImmediate(() => {
      if (connect && typeof connect.oncomplete === 'function') connect.oncomplete(UV_ECANCELED, this, connect, false, false);
      for (const req of writes) req.oncomplete(UV_ECANCELED);
      if (shutdown) shutdown.oncomplete(UV_ECANCELED);
      if (typeof callback === 'function') callback.call(this);
    });
  }
}

class TCPConnectWrap { getAsyncId() { return -1; } }

const tcp_wrap = {
  TCP,
  TCPConnectWrap,
  constants: { SOCKET: 0, SERVER: 1, UV_TCP_IPV6ONLY: 1 },
};

// ── js_stream: a stream handle whose reads, writes and shutdowns are JS's ──
// (Node's src/js_stream.cc with StreamBase's methods): the owner, a
// JSStreamSocket, sets onreadstart, onreadstop, onshutdown, onwrite and
// isClosing, and gives its reads with readBuffer() and emitEOF().
class JSStream {
  constructor() {
    this.onread = null;
    this.reading = false;
    this._userBuf = null;
    this.bytesRead = 0;
    this.bytesWritten = 0;
    this._asyncId = asyncIds++;
  }

  get isStreamBase() { return true; }
  getAsyncId() { return this._asyncId; }
  getProviderType() { return 19; }   // JSSTREAM
  get fd() { return -1; }
  useUserBuffer(buf) { this._userBuf = buf; }

  readStart() { return this.onreadstart() | 0; }
  readStop() { return this.onreadstop() | 0; }
  shutdown(req) { return this.onshutdown(req) | 0; }

  // A write is never done at once: the owner finishes it with finishWrite().
  _write(req, bufs) {
    let total = 0;
    for (let i = 0; i < bufs.length; i++) total += bufs[i].length;
    this.bytesWritten += total;
    const B = lazyBuffer();
    const copies = [];
    for (let i = 0; i < bufs.length; i++) copies.push(B.from(bufs[i]));
    const err = this.onwrite(req, copies) | 0;
    streamBaseState[kBytesWritten] = total;
    streamBaseState[kLastWriteWasAsync] = err === 0 ? 1 : 0;
    return err;
  }
  writeBuffer(req, data) { return this._write(req, [data]); }
  writeUtf8String(req, s) { return this._write(req, [toBytes(s, 'utf8')]); }
  writeLatin1String(req, s) { return this._write(req, [toBytes(s, 'latin1')]); }
  writeAsciiString(req, s) { return this._write(req, [toBytes(s, 'ascii')]); }
  writeUcs2String(req, s) { return this._write(req, [toBytes(s, 'utf16le')]); }
  writev(req, chunks, allBuffers) {
    const parts = [];
    if (allBuffers) {
      for (let i = 0; i < chunks.length; i++) parts.push(chunks[i]);
    } else {
      for (let i = 0; i < chunks.length; i += 2) parts.push(toBytes(chunks[i], chunks[i + 1]));
    }
    return this._write(req, parts);
  }

  finishWrite(req, status) { this._done(req, status); }
  finishShutdown(req, status) { this._done(req, status); }
  _done(req, status) {
    if (typeof req.oncomplete === 'function') req.oncomplete(status, this, undefined);
  }

  // The owner's data, read into memory of the reader's (all of it at once,
  // or the stream's own buffer a piece at a time).
  readBuffer(chunk) {
    const src = new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
    let off = 0;
    while (off < src.length) {
      if (this._userBuf) {
        const n = Math.min(this._userBuf.length, src.length - off);
        this._userBuf.set(src.subarray(off, off + n));
        off += n;
        this._emitRead(n, undefined);
      } else {
        const ab = src.slice(off).buffer;
        const n = ab.byteLength;
        off += n;
        this._emitRead(n, ab);
      }
    }
  }
  emitEOF() { this._emitRead(UV_EOF, undefined); }
  _emitRead(nread, arrayBuffer) {
    if (nread > 0) this.bytesRead += nread;
    streamBaseState[kReadBytesOrError] = nread;
    streamBaseState[kArrayBufferOffset] = 0;
    if (typeof this.onread === 'function') this.onread(arrayBuffer);
  }
}

// No Unix sockets or named pipes here: a pipe says so when used.
class Pipe {
  constructor(type) { this._type = type; this.reading = false; this._asyncId = asyncIds++; }
  getAsyncId() { return this._asyncId; }
  bind() { return uv.UV_EAFNOSUPPORT; }
  listen() { return uv.UV_EAFNOSUPPORT; }
  connect() { return uv.UV_EAFNOSUPPORT; }
  open() { return uv.UV_EBADF; }
  setPendingInstances() {}
  fchmod() { return uv.UV_EINVAL; }
  readStart() { return uv.UV_EBADF; }
  readStop() { return 0; }
  ref() {}
  unref() {}
  hasRef() { return false; }
  close(cb) { if (typeof cb === 'function') setImmediate(() => cb.call(this)); }
}
class PipeConnectWrap { getAsyncId() { return -1; } }

const pipe_wrap = {
  Pipe,
  PipeConnectWrap,
  constants: { SOCKET: 0, SERVER: 1, IPC: 2, UV_READABLE: 1, UV_WRITABLE: 2 },
};

// ── IP addresses ──

function parseIPv4(s) {
  const m = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(s);
  if (!m) return null;
  const b = m.slice(1).map(Number);
  if (b.some((x) => x > 255) || m.slice(1).some((x) => x.length > 1 && x[0] === '0')) return null;
  return b;
}

// 16 bytes, or null.
function parseIPv6(s) {
  if (typeof s !== 'string') return null;
  const pct = s.indexOf('%');
  if (pct >= 0) s = s.slice(0, pct);
  let tail = [];
  const lastColon = s.lastIndexOf(':');
  if (s.indexOf('.', lastColon) >= 0) {
    const v4 = parseIPv4(s.slice(lastColon + 1));
    if (!v4) return null;
    tail = v4;
    s = s.slice(0, lastColon + 1) + '0:0';
  }
  const halves = s.split('::');
  if (halves.length > 2) return null;
  const words = (h) => (h === '' ? [] : h.split(':'));
  const head = words(halves[0]);
  const rest = halves.length === 2 ? words(halves[1]) : [];
  const groups = halves.length === 2 ? head.length + rest.length : head.length;
  if (halves.length === 2 ? groups > 7 : groups !== 8) return null;
  const all = [...head, ...new Array(8 - groups).fill('0'), ...rest];
  const out = [];
  for (const w of all) {
    if (!/^[0-9a-fA-F]{1,4}$/.test(w)) return null;
    const v = parseInt(w, 16);
    out.push(v >> 8, v & 255);
  }
  if (tail.length) out.splice(12, 4, ...tail);
  return out;
}

function formatIPv6(b) {
  const w = [];
  for (let i = 0; i < 16; i += 2) w.push((b[i] << 8) | b[i + 1]);
  if (w.slice(0, 5).every((x) => x === 0) && w[5] === 0xffff) return `::ffff:${b.slice(12).join('.')}`;
  let best = -1;
  let bestLen = 1;
  for (let i = 0; i < 8;) {
    if (w[i] !== 0) { i++; continue; }
    let j = i;
    while (j < 8 && w[j] === 0) j++;
    if (j - i > bestLen) { best = i; bestLen = j - i; }
    i = j;
  }
  const hex = w.map((x) => x.toString(16));
  if (best < 0) return hex.join(':');
  return `${hex.slice(0, best).join(':')}::${hex.slice(best + bestLen).join(':')}`;
}

// ── cares_wrap ──

class GetAddrInfoReqWrap {}
class GetNameInfoReqWrap {}
class QueryReqWrap {}

function getaddrinfo(req, hostname, family, hints, order) {
  internal.enqueue(() => {
    const r = nx.dnsLookup(hostname, family, hints);
    if (typeof r === 'number') {
      req.oncomplete(r);
      return;
    }
    let list = r;
    if (order === 1) list = [...r.filter((e) => e[1] === 4), ...r.filter((e) => e[1] === 6)];
    else if (order === 2) list = [...r.filter((e) => e[1] === 6), ...r.filter((e) => e[1] === 4)];
    const seen = new Set();
    const addresses = [];
    for (const e of list) {
      if (!seen.has(e[0])) {
        seen.add(e[0]);
        addresses.push(e[0]);
      }
    }
    if (!addresses.length) req.oncomplete(uv.UV_EAI_NODATA);
    else req.oncomplete(0, addresses);
  });
  return 0;
}

function getnameinfo(req, host, port) {
  internal.enqueue(() => {
    const r = nx.dnsLookupService(host, port);
    if (typeof r === 'number') req.oncomplete(r);
    else req.oncomplete(0, r[0], r[1]);
  });
  return 0;
}

// A resolver: one c-ares channel (internal/dns_client asks the servers).
let dnsClient;
const lazyDnsClient = () => (dnsClient ??= require('internal/dns_client'));
class ChannelWrap {
  constructor(timeout, tries, maxTimeout) {
    this._channel = new (lazyDnsClient().Channel)(timeout, tries, maxTimeout);
  }
  getServers() { return this._channel.getServers(); }
  setServers(servers) { return this._channel.setServers(servers); }
  setLocalAddress(ipv4, ipv6) { this._channel.setLocalAddress(ipv4, ipv6); }
  cancel() { this._channel.cancel(); }
  getHostByAddr(req, address) { return lazyDnsClient().reverse(this._channel, req, address); }
}
for (const method of ['queryAny', 'queryA', 'queryAaaa', 'queryCaa', 'queryCname', 'queryMx', 'queryNs', 'queryTlsa',
  'queryTxt', 'querySrv', 'queryPtr', 'queryNaptr', 'querySoa']) {
  ChannelWrap.prototype[method] = function(req, name) {
    const client = lazyDnsClient();
    return client.runQuery(this._channel, req, name, client.queryTypes[method]);
  };
}

const caresMessages = {
  ENODATA: 'DNS server returned answer with no data', EFORMERR: 'DNS server claims query was misformatted',
  ESERVFAIL: 'DNS server returned general failure', ENOTFOUND: 'Domain name not found',
  ENOTIMP: 'DNS server does not implement requested operation', EREFUSED: 'DNS server refused query',
  EBADQUERY: 'Misformatted DNS query', EBADNAME: 'Misformatted domain name', EBADFAMILY: 'Unsupported address family',
  EBADRESP: 'Misformatted DNS reply', ECONNREFUSED: 'Could not contact DNS servers', ETIMEOUT: 'Timeout while contacting DNS servers',
  EOF: 'End of file', EFILE: 'Error reading file', ENOMEM: 'Out of memory', EDESTRUCTION: 'Channel is being destroyed',
  EBADSTR: 'Misformatted string', EBADFLAGS: 'Illegal flags specified', ENONAME: 'Given hostname is not numeric',
  EBADHINTS: 'Illegal hints flags specified', ENOTINITIALIZED: 'c-ares library initialization not yet performed',
  ELOADIPHLPAPI: 'Error loading iphlpapi.dll', EADDRGETNETWORKPARAMS: 'Could not find GetNetworkParams function',
  ECANCELLED: 'DNS query cancelled',
};

const cares_wrap = {
  GetAddrInfoReqWrap,
  GetNameInfoReqWrap,
  QueryReqWrap,
  ChannelWrap,
  getaddrinfo,
  getnameinfo,
  // A c-ares status (or its name) as ares_strerror() words it.
  strerror(code) {
    if (code === -1000) return 'There are pending queries.';
    if (typeof code === 'number') {
      if (code === 0) return 'Successful completion';
      code = Object.keys(caresMessages)[code - 1];
    }
    return caresMessages[code] || 'unknown';
  },
  convertIpv6StringToBuffer(s) {
    const b = parseIPv6(s);
    return b ? lazyBuffer().from(b) : null;
  },
  canonicalizeIP(ip) {
    if (typeof ip !== 'string') return undefined;
    const v4 = parseIPv4(ip);
    if (v4) return v4.join('.');
    const v6 = parseIPv6(ip);
    return v6 ? formatIPv6(v6) : undefined;
  },
  AI_ADDRCONFIG: 1024,
  AI_ALL: 256,
  AI_V4MAPPED: 2048,
  DNS_ORDER_VERBATIM: 0,
  DNS_ORDER_IPV4_FIRST: 1,
  DNS_ORDER_IPV6_FIRST: 2,
};

// ── block_list ──

const AF_INET = 2;
const AF_INET6 = 10;

class SocketAddressHandle {
  constructor(address, port, family, flowlabel) {
    const bytes = family === AF_INET ? parseIPv4(address) : parseIPv6(address);
    if (!bytes) throw new (require('internal/errors').codes.ERR_INVALID_ADDRESS)();
    this._family = family;
    this._bytes = family === AF_INET ? [0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, ...bytes] : bytes;
    this._address = family === AF_INET ? bytes.join('.') : formatIPv6(bytes);
    this._port = port;
    this._flowlabel = flowlabel;
  }
  detail(out) {
    out.address = this._address;
    out.port = this._port;
    out.family = this._family;
    out.flowlabel = this._flowlabel;
    return out;
  }
  flowlabel() { return this._flowlabel; }
}

function toBig(bytes) {
  let v = 0n;
  for (const b of bytes) v = (v << 8n) | BigInt(b);
  return v;
}

class BlockListHandle {
  constructor() { this._rules = []; }
  addAddress(a) { this._rules.unshift({ kind: 'address', a }); }
  addRange(start, end) {
    if (toBig(start._bytes) > toBig(end._bytes)) return false;
    this._rules.unshift({ kind: 'range', a: start, b: end });
    return true;
  }
  addSubnet(network, prefix) { this._rules.unshift({ kind: 'subnet', a: network, prefix }); }
  check(address) {
    const v = toBig(address._bytes);
    for (const r of this._rules) {
      if (r.kind === 'address') {
        if (toBig(r.a._bytes) === v) return true;
      } else if (r.kind === 'range') {
        if (v >= toBig(r.a._bytes) && v <= toBig(r.b._bytes)) return true;
      } else {
        const bits = r.a._family === AF_INET ? 96 + r.prefix : r.prefix;
        const shift = BigInt(128 - bits);
        if ((v >> shift) === (toBig(r.a._bytes) >> shift)) return true;
      }
    }
    return false;
  }
  getRules() {
    const fam = (a) => (a._family === AF_INET ? 'IPv4' : 'IPv6');
    return this._rules.map((r) => {
      if (r.kind === 'address') return `Address: ${fam(r.a)} ${r.a._address}`;
      if (r.kind === 'range') return `Range: ${fam(r.a)} ${r.a._address}-${r.b._address}`;
      return `Subnet: ${fam(r.a)} ${r.a._address}/${r.prefix}`;
    });
  }
}

// ── udp_wrap: datagram sockets, as libuv's uv_udp_t ──

class SendWrap { getAsyncId() { return -1; } }

// A UDP handle keeps the loop open while it receives and is ref'd.
class UDP {
  constructor() {
    this._id = nx.udpNew();
    this._frame = internal.getFrame();
    handles.set(this._id, this);
    this._family = 4;
    this._ref = true;
    this._alive = false;
    this._closed = false;
    this._reading = false;
    this._asyncId = asyncIds++;
    this.onmessage = null;
    this.onerror = null;
  }

  _update() {
    const alive = !this._closed && this._ref && this._reading;
    if (alive !== this._alive) {
      this._alive = alive;
      if (alive) internal.ref();
      else internal.unref();
    }
  }

  getAsyncId() { return this._asyncId; }
  getProviderType() { return 43; }   // UDPWRAP
  get fd() { return -1; }
  open() { return uv.UV_EINVAL; }

  bind(address, port, flags) { return this._closed ? uv.UV_EBADF : nx.udpBind(this._id, address, port, 4, flags | 0); }
  bind6(address, port, flags) { return this._closed ? uv.UV_EBADF : nx.udpBind(this._id, address, port, 6, flags | 0); }
  connect(address, port) { return this._closed ? uv.UV_EBADF : nx.udpConnect(this._id, address, port, 4); }
  connect6(address, port) { return this._closed ? uv.UV_EBADF : nx.udpConnect(this._id, address, port, 6); }
  disconnect() { return this._closed ? uv.UV_EBADF : nx.udpConnect(this._id); }

  // send(req, list, count, port, address, hasCallback) to an address, or
  // send(req, list, count, hasCallback) on a connected socket: the bytes
  // sent + 1 (done now), or an error.
  send(req, list, count, port, address) { return this._send(4, list, count, port, address); }
  send6(req, list, count, port, address) { return this._send(6, list, count, port, address); }
  _send(family, list, count, port, address) {
    if (this._closed) return uv.UV_EBADF;
    const B = lazyBuffer();
    const parts = [];
    for (let i = 0; i < count; i++) parts.push(typeof list[i] === 'string' ? B.from(list[i]) : list[i]);
    const data = parts.length === 1 ? parts[0] : B.concat(parts);
    if (typeof port !== 'number') return nx.udpSend(this._id, data, '', 0, family);
    return nx.udpSend(this._id, data, address, port, family);
  }

  recvStart() {
    if (this._closed) return uv.UV_EBADF;
    nx.sockRead(this._id, true);
    this._reading = true;
    this._update();
    return 0;
  }
  recvStop() {
    if (this._closed) return uv.UV_EBADF;
    nx.sockRead(this._id, false);
    this._reading = false;
    this._update();
    return 0;
  }
  _onMessage(nread, arrayBuffer, addr) {
    if (this._closed || typeof this.onmessage !== 'function') return;
    if (nread < 0) {
      this.onmessage(nread, this);
      return;
    }
    const buf = lazyBuffer().from(arrayBuffer, 0, nread);
    this.onmessage(nread, this, buf, { address: addr[0], family: addr[2], port: addr[1] });
  }

  getsockname(out) { return this._name(out, false); }
  getpeername(out) { return this._name(out, true); }
  _name(out, peer) {
    if (this._closed) return uv.UV_EBADF;
    const r = nx.sockName(this._id, peer);
    if (typeof r === 'number') return r;
    out.address = r[0];
    out.family = r[2];
    out.port = r[1];
    return 0;
  }

  setBroadcast(on) { return nx.udpOpt(this._id, 1, on ? 1 : 0); }
  setTTL(ttl) { return nx.udpOpt(this._id, 2, ttl); }
  setMulticastTTL(ttl) { return nx.udpOpt(this._id, 3, ttl); }
  setMulticastLoopback(on) { return nx.udpOpt(this._id, 4, on ? 1 : 0); }
  setMulticastInterface(iface) { return nx.udpOpt(this._id, 5, 0, `${iface}`); }
  addMembership(group, iface) { return nx.udpOpt(this._id, 6, 0, `${group}`, iface === undefined ? '' : `${iface}`); }
  dropMembership(group, iface) { return nx.udpOpt(this._id, 7, 0, `${group}`, iface === undefined ? '' : `${iface}`); }
  addSourceSpecificMembership(source, group, iface) {
    return nx.udpOpt(this._id, 8, 0, `${source}`, `${group}`, iface === undefined ? '' : `${iface}`);
  }
  dropSourceSpecificMembership(source, group, iface) {
    return nx.udpOpt(this._id, 9, 0, `${source}`, `${group}`, iface === undefined ? '' : `${iface}`);
  }
  // The receive or send buffer's size (size 0 reads it); undefined with ctx
  // told why, as Node's.
  bufferSize(size, recv, ctx) {
    const r = this._closed ? uv.UV_EBADF : nx.udpOpt(this._id, recv ? 10 : 11, size);
    if (r < 0) {
      ctx.errno = r;
      ctx.code = uv.errname(r);
      ctx.message = uv.getErrorMessage(r);
      ctx.syscall = recv ? 'uv_recv_buffer_size' : 'uv_send_buffer_size';
      return undefined;
    }
    return r;
  }
  getSendQueueSize() { return 0; }
  getSendQueueCount() { return 0; }

  ref() { this._ref = true; this._update(); }
  unref() { this._ref = false; this._update(); }
  hasRef() { return this._ref && !this._closed; }

  close(callback) {
    if (this._closed) return;
    this._closed = true;
    nx.sockClose(this._id, false);
    handles.delete(this._id);
    this._update();
    if (typeof callback === 'function') setImmediate(() => callback.call(this));
  }
}

const udp_wrap = {
  UDP,
  SendWrap,
  constants: { UV_UDP_IPV6ONLY: 1, UV_UDP_REUSEADDR: 4, UV_UDP_REUSEPORT: 64 },
};

const block_list = {
  BlockList: BlockListHandle,
  SocketAddress: SocketAddressHandle,
  AF_INET,
  AF_INET6,
};

module.exports = {
  uv,
  stream_wrap: {
    WriteWrap,
    ShutdownWrap,
    LibuvStreamWrap,
    kReadBytesOrError,
    kArrayBufferOffset,
    kBytesWritten,
    kLastWriteWasAsync,
    streamBaseState,
  },
  tcp_wrap,
  pipe_wrap,
  udp_wrap,
  js_stream: { JSStream },
  cares_wrap,
  block_list,
  UV_EOF,
};
