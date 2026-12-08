// The HTTP/1 parser under Node's lib/_http_common.js, _http_client.js and
// _http_server.js (its C++ binding http_parser, on llhttp): the same
// callbacks, the same message framing (Content-Length, chunked, read until
// EOF, upgrades), and llhttp's error codes and reasons.
'use strict';

const { getOptionValue } = require('internal/options');

let FastBuffer;
function fastBuffer(ab, off, len) {
  FastBuffer ??= require('internal/buffer').FastBuffer;
  return new FastBuffer(ab, off, len);
}

const methods = ['DELETE', 'GET', 'HEAD', 'POST', 'PUT', 'CONNECT', 'OPTIONS', 'TRACE', 'COPY', 'LOCK', 'MKCOL', 'MOVE',
  'PROPFIND', 'PROPPATCH', 'SEARCH', 'UNLOCK', 'BIND', 'REBIND', 'UNBIND', 'ACL', 'REPORT', 'MKACTIVITY', 'CHECKOUT',
  'MERGE', 'M-SEARCH', 'NOTIFY', 'SUBSCRIBE', 'UNSUBSCRIBE', 'PATCH', 'PURGE', 'MKCALENDAR', 'LINK', 'UNLINK', 'SOURCE',
  'QUERY'];
const allMethods = ['DELETE', 'GET', 'HEAD', 'POST', 'PUT', 'CONNECT', 'OPTIONS', 'TRACE', 'COPY', 'LOCK', 'MKCOL',
  'MOVE', 'PROPFIND', 'PROPPATCH', 'SEARCH', 'UNLOCK', 'BIND', 'REBIND', 'UNBIND', 'ACL', 'REPORT', 'MKACTIVITY',
  'CHECKOUT', 'MERGE', 'M-SEARCH', 'NOTIFY', 'SUBSCRIBE', 'UNSUBSCRIBE', 'PATCH', 'PURGE', 'MKCALENDAR', 'LINK',
  'UNLINK', 'SOURCE', 'PRI', 'DESCRIBE', 'ANNOUNCE', 'SETUP', 'PLAY', 'PAUSE', 'TEARDOWN', 'GET_PARAMETER',
  'SET_PARAMETER', 'REDIRECT', 'RECORD', 'FLUSH', 'QUERY'];
// HTTP/x.x requests take these (llhttp's methods; the rest are RTSP's).
const httpMethodIndex = new Map(methods.map((m) => [m, allMethods.indexOf(m)]));
httpMethodIndex.set('PRI', 34);
const methodPrefixes = new Set();
for (const m of httpMethodIndex.keys()) for (let i = 1; i <= m.length; i++) methodPrefixes.add(m.slice(0, i));

const kOnMessageBegin = 0;
const kOnHeaders = 1;
const kOnHeadersComplete = 2;
const kOnBody = 3;
const kOnMessageComplete = 4;
const kOnExecute = 5;
const kOnTimeout = 6;

const kLenientHeaders = 1;
const kLenientChunkedLength = 2;
const kLenientKeepAlive = 4;
const kLenientTransferEncoding = 8;
const kLenientVersion = 16;
const kLenientDataAfterClose = 32;
const kLenientOptionalLFAfterCR = 64;
const kLenientOptionalCRLFAfterChunk = 128;
const kLenientOptionalCRBeforeLF = 256;
const kLenientSpacesAfterChunkSize = 512;

const F_CONNECTION_KEEP_ALIVE = 0x1;
const F_CONNECTION_CLOSE = 0x2;
const F_CONNECTION_UPGRADE = 0x4;
const F_CHUNKED = 0x8;
const F_UPGRADE = 0x10;
const F_CONTENT_LENGTH = 0x20;
const F_SKIPBODY = 0x40;
const F_TRANSFER_ENCODING = 0x200;

// Header names and token characters (RFC 9110 tchar).
const TOKEN = new Uint8Array(256);
for (const c of "!#$%&'*+-.^_`|~") TOKEN[c.charCodeAt(0)] = 1;
for (let c = 0x30; c <= 0x39; c++) TOKEN[c] = 1;
for (let c = 0x41; c <= 0x5a; c++) TOKEN[c] = 1;
for (let c = 0x61; c <= 0x7a; c++) TOKEN[c] = 1;

class ParseError {
  constructor(code, reason, pos) {
    this.code = code;
    this.reason = reason;
    this.pos = pos;
  }
}

const S_START = 0;      // before a message: CR and LF are skipped
const S_HEAD = 1;       // the start line and headers, gathered
const S_BODY_LEN = 2;   // Content-Length bytes
const S_CHUNK_SIZE = 3;
const S_CHUNK_DATA = 4;
const S_CHUNK_DATA_END = 5;
const S_TRAILERS = 6;
const S_BODY_EOF = 7;   // everything until the connection closes
const S_CLOSED = 8;     // after a message that closes the connection
const S_UPGRADED = 9;   // the rest is another protocol

class HTTPParser {
  constructor() {
    this.type = 0;
    this._maxHeaderSize = 0;
    this._lenient = 0;
    this._connections = null;
    this._paused = false;
    this._executing = 0;
    this._pendingPause = null;
    this._current = null;
    this._lastMessageStart = 0;
    this._headersCompleted = false;
    this._resetMessage();
    this._state = S_START;
    this._failed = false;
  }

  _resetMessage() {
    this._head = '';
    this._simple = false;
    this._headCount = 0;
    this._flags = 0;
    this._contentLength = 0;
    this._remaining = 0;
    this._chunkLine = '';
    this._trailers = '';
    this.httpMajor = 0;
    this.httpMinor = 0;
    this.method = -1;
    this.statusCode = 0;
    this.upgrade = false;
  }

  initialize(type, resource, maxHeaderSize, lenient, connections) {
    this.type = type;
    this._maxHeaderSize = maxHeaderSize > 0 ? maxHeaderSize : getOptionValue('--max-http-header-size');
    this._lenient = lenient | 0;
    this._paused = false;
    this._pendingPause = null;
    this._resetMessage();
    this._state = S_START;
    this._failed = false;
    this._headersCompleted = false;
    this._lastMessageStart = 0;
    if (this._connections) this._connections._remove(this);
    this._connections = connections || null;
    if (this._connections) this._connections._add(this);
  }

  close() { this._detach(); }
  free() { this._detach(); }
  remove() { this._detach(); }
  _detach() {
    if (this._connections) this._connections._remove(this);
    this._connections = null;
  }
  consume() {}
  unconsume() {}
  getCurrentBuffer() { return this._current; }

  pause() {
    if (this._executing) this._pendingPause = true;
    else this._paused = true;
  }
  resume() {
    if (this._executing) this._pendingPause = false;
    else this._paused = false;
  }

  execute(data) {
    this._current = data;
    this._executing++;
    let ret;
    try {
      ret = this._run(data);
    } finally {
      this._executing--;
      if (this._pendingPause !== null) {
        this._paused = this._pendingPause;
        this._pendingPause = null;
      }
    }
    return ret;
  }

  finish() {
    this._executing++;
    try {
      if (this._state === S_BODY_EOF) {
        this._state = S_START;
        return this._messageComplete();
      }
      if (this._state === S_START || this._state === S_CLOSED || this._state === S_UPGRADED ||
          (this._state === S_HEAD && this._head === '')) return undefined;
      return this._error(new ParseError('HPE_INVALID_EOF_STATE', 'Invalid EOF state', 0), 0);
    } finally {
      this._executing--;
    }
  }

  _error(e, nread) {
    const err = new Error('Parse Error');
    err.bytesParsed = e.pos === undefined ? nread : e.pos;
    err.code = e.code;
    err.reason = e.reason;
    this._state = S_CLOSED;
    this._failed = true;
    return err;
  }

  _run(data) {
    const len = data.length;
    if (this._failed) return this._error(new ParseError('HPE_CLOSED_CONNECTION', 'Data after `Connection: close`', 0), 0);
    if (this._paused) {
      const err = new Error('Parse Error');
      err.bytesParsed = 0;
      err.code = 'HPE_PAUSED';
      err.reason = 'Paused by on_headers_complete';
      return err;
    }
    let p = 0;
    try {
      while (p < len) {
        switch (this._state) {
          case S_START: {
            const c = data[p];
            if (c === 13 || c === 10) {
              p++;
              break;
            }
            this._resetMessage();
            this._state = S_HEAD;
            this._messageBegin();
            break;
          }
          case S_HEAD: {
            const r = this._takeHead(data, p);
            if (r < 0) return len;   // waiting for the rest of the head
            p = r;
            const next = this._headersComplete(p);
            if (next === 'upgrade') return p;
            break;
          }
          case S_BODY_LEN: {
            const n = Math.min(this._remaining, len - p);
            this._body(data, p, n);
            p += n;
            this._remaining -= n;
            if (this._remaining === 0) this._endMessage();
            break;
          }
          case S_CHUNK_SIZE:
            p = this._chunkSize(data, p);
            break;
          case S_CHUNK_DATA: {
            const n = Math.min(this._remaining, len - p);
            this._body(data, p, n);
            p += n;
            this._remaining -= n;
            if (this._remaining === 0) this._state = S_CHUNK_DATA_END;
            break;
          }
          case S_CHUNK_DATA_END:
            p = this._chunkDataEnd(data, p);
            break;
          case S_TRAILERS:
            p = this._takeTrailers(data, p);
            break;
          case S_BODY_EOF:
            this._body(data, p, len - p);
            p = len;
            break;
          case S_CLOSED: {
            const c = data[p];
            if (c === 13 || c === 10 || (this._lenient & kLenientDataAfterClose)) {
              p++;
              break;
            }
            throw new ParseError('HPE_CLOSED_CONNECTION', 'Data after `Connection: close`', p);
          }
          case S_UPGRADED:
            return p;
        }
        if (this._paused && p < len) {
          const err = new Error('Parse Error');
          err.bytesParsed = p;
          err.code = 'HPE_PAUSED';
          err.reason = 'Paused by on_headers_complete';
          return err;
        }
      }
    } catch (e) {
      if (e instanceof ParseError) return this._error(e, p);
      throw e;
    }
    return len;
  }

  // ── The head ──

  // Gathers the start line and headers. The index after them, or -1 for more.
  _takeHead(data, p) {
    const len = data.length;
    let head = this._head;
    const start = p;
    for (; p < len; p++) {
      const c = data[p];
      head += String.fromCharCode(c);
      if (c === 10 && (head.endsWith('\r\n\r\n') || head.endsWith('\n\n') || head.endsWith('\n\r\n'))) {
        p++;
        break;
      }
      // HTTP/0.9: a request line with no version, and no headers.
      if (c === 10 && this.type === 1 && head.indexOf('\n') === head.length - 1 && head.split(' ').length === 2) {
        p++;
        this._simple = true;
        break;
      }
      // A start line that cannot become valid fails now, as llhttp does.
      if (head.indexOf('\n') < 0 && (head.length < 32 || head.length % 64 === 0)) this._checkStartPrefix(head, p);
    }
    this._head = head;
    if (!(head.endsWith('\n') && (this._simple || this._headDone(head)))) {
      if (head.length > this._maxHeaderSize + 1024) {
        throw new ParseError('HPE_HEADER_OVERFLOW', 'Header overflow', p - start);
      }
      return -1;
    }
    this._parseHead(head, p);
    return p;
  }

  _headDone(head) {
    return head.endsWith('\r\n\r\n') || head.endsWith('\n\n') || head.endsWith('\n\r\n');
  }

  _checkStartPrefix(line, p) {
    if (this.type === 2) {
      const want = 'HTTP/';
      const n = Math.min(line.length, want.length);
      if (line.slice(0, n) !== want.slice(0, n)) throw new ParseError('HPE_INVALID_CONSTANT', 'Expected HTTP/, RTSP/ or ICE/', p);
      return;
    }
    const sp = line.indexOf(' ');
    const m = sp < 0 ? line : line.slice(0, sp);
    if (!methodPrefixes.has(m) && !(m.length <= 4 && 'RTSP'.startsWith(m))) {
      for (const k of httpMethodIndex.keys()) {
        if (m.startsWith(k)) throw new ParseError('HPE_INVALID_METHOD', 'Expected space after method', p);
      }
      throw new ParseError('HPE_INVALID_METHOD', 'Invalid method encountered', p);
    }
  }

  // The lines of the head, each with whether it ended in a bare LF.
  _lines(head) {
    const parts = head.split('\n');
    parts.pop();
    return parts.map((t) => (t.endsWith('\r') ? { text: t.slice(0, -1), bareLF: false } : { text: t, bareLF: true }));
  }

  _parseHead(head, p) {
    const lines = this._lines(head);
    // A message begins with its start line; empty lines before it were skipped.
    const first = lines[0];
    if (this.type === 1) this._parseRequestLine(first, p);
    else this._parseStatusLine(first, p);
    this._headersList = [];
    let size = this._startSize;
    for (let i = 1; i < lines.length; i++) {
      const ln = lines[i];
      if (i === 1 && (ln.text[0] === ' ' || ln.text[0] === '\t')) {
        throw new ParseError('HPE_UNEXPECTED_SPACE', 'Unexpected space after start line', p);
      }
      if (ln.text === '') {
        if (ln.bareLF && !(this._lenient & kLenientOptionalCRBeforeLF)) {
          throw new ParseError('HPE_STRICT', 'Expected LF after headers', p);
        }
        break;
      }
      const h = this._parseHeaderLine(ln, p);
      size += h[0].length + h[1].length;
      if (size >= this._maxHeaderSize) throw new ParseError('HPE_HEADER_OVERFLOW', 'Header overflow', p);
      this._headersList.push(h[0], h[1]);
      this._noteHeader(h[0], h[1], p);
    }
    if (size >= this._maxHeaderSize) throw new ParseError('HPE_HEADER_OVERFLOW', 'Header overflow', p);
  }

  _parseVersion(s, i, p) {
    if (s.slice(i, i + 5) !== 'HTTP/') {
      if (s.slice(i, i + 5) === 'RTSP/' || s.slice(i, i + 4) === 'ICE/') {
        throw new ParseError('HPE_INVALID_CONSTANT', 'Invalid method for RTSP/x.x request', p);
      }
      throw new ParseError('HPE_INVALID_CONSTANT', 'Expected HTTP/, RTSP/ or ICE/', p);
    }
    i += 5;
    const maj = s.charCodeAt(i);
    if (!(maj >= 48 && maj <= 57)) throw new ParseError('HPE_INVALID_VERSION', 'Invalid major version', p);
    if (s[i + 1] !== '.') throw new ParseError('HPE_INVALID_VERSION', 'Expected dot', p);
    const min = s.charCodeAt(i + 2);
    if (!(min >= 48 && min <= 57)) throw new ParseError('HPE_INVALID_VERSION', 'Invalid minor version', p);
    this.httpMajor = maj - 48;
    this.httpMinor = min - 48;
    const ok = (this.httpMajor === 1 && (this.httpMinor === 0 || this.httpMinor === 1)) ||
      (this.httpMajor === 0 && this.httpMinor === 9) || (this.httpMajor === 2 && this.httpMinor === 0);
    if (!ok && !(this._lenient & kLenientVersion)) throw new ParseError('HPE_INVALID_VERSION', 'Invalid HTTP version', p);
    return i + 3;
  }

  _parseRequestLine(ln, p) {
    const s = ln.text;
    const sp = s.indexOf(' ');
    const m = sp < 0 ? s : s.slice(0, sp);
    if (!httpMethodIndex.has(m)) {
      if (methodPrefixes.has(m) && sp >= 0) throw new ParseError('HPE_INVALID_METHOD', 'Invalid method encountered', p);
      if ([...httpMethodIndex.keys()].some((k) => m.startsWith(k))) {
        throw new ParseError('HPE_INVALID_METHOD', 'Expected space after method', p);
      }
      throw new ParseError('HPE_INVALID_METHOD', 'Invalid method encountered', p);
    }
    this.method = httpMethodIndex.get(m);
    let i = sp + 1;
    while (s[i] === ' ') i++;
    const urlEnd = s.indexOf(' ', i);
    const url = urlEnd < 0 ? s.slice(i) : s.slice(i, urlEnd);
    if (url === '') throw new ParseError('HPE_INVALID_URL', 'Unexpected start char in url', p);
    for (let k = 0; k < url.length; k++) {
      const c = url.charCodeAt(k);
      if (c <= 0x20 || c === 0x7f) throw new ParseError('HPE_INVALID_URL', 'Invalid characters in url', p);
    }
    if (urlEnd < 0) {
      // HTTP/0.9: no version.
      this.httpMajor = 0;
      this.httpMinor = 9;
      this.url = url;
      this.statusMessage = undefined;
      this._startSize = url.length;
      return;
    }
    const end = this._parseVersion(s, urlEnd + 1, p);
    if (end !== s.length) throw new ParseError('HPE_INVALID_VERSION', 'Expected CRLF after version', p);
    if (ln.bareLF && !(this._lenient & kLenientOptionalCRBeforeLF)) {
      throw new ParseError('HPE_INVALID_VERSION', 'Expected CRLF after version', p);
    }
    if (m === 'PRI') {
      if (!(this.httpMajor === 2 && this.httpMinor === 0)) {
        throw new ParseError('HPE_INVALID_VERSION', 'Expected HTTP/2 Connection Preface', p);
      }
      throw new ParseError('HPE_PAUSED_H2_UPGRADE', 'Pause on PRI/Upgrade', p);
    }
    this.url = url;
    this.statusMessage = undefined;
    this._startSize = url.length;
  }

  _parseStatusLine(ln, p) {
    const s = ln.text;
    let i = this._parseVersion(s, 0, p);
    if (s[i] !== ' ') throw new ParseError('HPE_INVALID_VERSION', 'Expected space after version', p);
    i++;
    const code = s.slice(i, i + 3);
    if (!/^[0-9]{3}$/.test(code)) throw new ParseError('HPE_INVALID_STATUS', 'Invalid status code', p);
    i += 3;
    let message = '';
    if (i < s.length) {
      if (s[i] !== ' ') throw new ParseError('HPE_INVALID_STATUS', 'Invalid response status', p);
      message = s.slice(i + 1);
    }
    if (ln.bareLF && !(this._lenient & kLenientOptionalCRBeforeLF)) {
      throw new ParseError('HPE_CR_EXPECTED', 'Missing expected CR after response line', p);
    }
    this.statusCode = +code;
    this.statusMessage = message;
    this.url = undefined;
    this._startSize = message.length;
  }

  _parseHeaderLine(ln, p) {
    const s = ln.text;
    if (s[0] === ' ' || s[0] === '\t') {
      if (this._lenient & kLenientHeaders) return ['', s.trim()];
      throw new ParseError('HPE_INVALID_HEADER_TOKEN', 'Unexpected whitespace after header value', p);
    }
    const colon = s.indexOf(':');
    const nameEnd = colon < 0 ? s.length : colon;
    for (let k = 0; k < nameEnd; k++) {
      if (!TOKEN[s.charCodeAt(k)]) throw new ParseError('HPE_INVALID_HEADER_TOKEN', 'Invalid header token', p);
    }
    if (colon <= 0) throw new ParseError('HPE_INVALID_HEADER_TOKEN', 'Invalid header token', p);
    const name = s.slice(0, colon);
    let a = colon + 1;
    let b = s.length;
    while (a < b && (s[a] === ' ' || s[a] === '\t')) a++;
    while (b > a && (s[b - 1] === ' ' || s[b - 1] === '\t')) b--;
    const value = s.slice(a, b);
    if (!(this._lenient & kLenientHeaders)) {
      for (let k = 0; k < value.length; k++) {
        const c = value.charCodeAt(k);
        if ((c < 0x20 && c !== 9) || c === 0x7f) {
          if (c === 13) throw new ParseError('HPE_LF_EXPECTED', 'Missing expected LF after header value', p);
          throw new ParseError('HPE_INVALID_HEADER_TOKEN', 'Invalid header value char', p);
        }
      }
    }
    if (ln.bareLF && !(this._lenient & kLenientOptionalCRBeforeLF)) {
      throw new ParseError('HPE_CR_EXPECTED', 'Missing expected CR after header value', p);
    }
    return [name, value];
  }

  // The headers llhttp reads for framing.
  _noteHeader(name, value, p) {
    const n = name.toLowerCase();
    if (n === 'content-length') {
      if (this._flags & F_CONTENT_LENGTH) {
        throw new ParseError('HPE_UNEXPECTED_CONTENT_LENGTH', 'Duplicate Content-Length', p);
      }
      if (value === '') throw new ParseError('HPE_INVALID_CONTENT_LENGTH', 'Empty Content-Length', p);
      if (!/^[0-9]+$/.test(value)) throw new ParseError('HPE_INVALID_CONTENT_LENGTH', 'Invalid character in Content-Length', p);
      const v = Number(value);
      if (!(v <= Number.MAX_SAFE_INTEGER)) throw new ParseError('HPE_INVALID_CONTENT_LENGTH', 'Content-Length overflow', p);
      if ((this._flags & F_TRANSFER_ENCODING) && !(this._lenient & kLenientChunkedLength)) {
        throw new ParseError('HPE_INVALID_CONTENT_LENGTH', "Content-Length can't be present with Transfer-Encoding", p);
      }
      this._flags |= F_CONTENT_LENGTH;
      this._contentLength = v;
    } else if (n === 'transfer-encoding') {
      if ((this._flags & F_CONTENT_LENGTH) && !(this._lenient & kLenientChunkedLength)) {
        throw new ParseError('HPE_INVALID_TRANSFER_ENCODING', "Transfer-Encoding can't be present with Content-Length", p);
      }
      if (value === '') throw new ParseError('HPE_INVALID_TRANSFER_ENCODING', 'Empty Transfer-Encoding', p);
      this._flags |= F_TRANSFER_ENCODING;
      const codings = value.split(',').map((t) => t.trim().toLowerCase());
      if (codings[codings.length - 1] === 'chunked') {
        this._flags |= F_CHUNKED;
      } else {
        if ((this._flags & F_CHUNKED) && this.type === 1 && !(this._lenient & kLenientTransferEncoding)) {
          throw new ParseError('HPE_INVALID_TRANSFER_ENCODING', 'Invalid `Transfer-Encoding` header value', p);
        }
        this._flags &= ~F_CHUNKED;
      }
    } else if (n === 'connection') {
      for (const t of value.split(',')) {
        const tok = t.trim().toLowerCase();
        if (tok === 'close') this._flags |= F_CONNECTION_CLOSE;
        else if (tok === 'keep-alive') this._flags |= F_CONNECTION_KEEP_ALIVE;
        else if (tok === 'upgrade') this._flags |= F_CONNECTION_UPGRADE;
      }
    } else if (n === 'upgrade') {
      this._flags |= F_UPGRADE;
    }
  }

  _messageBegin() {
    this._lastMessageStart = process.hrtime.bigint();
    this._headersCompleted = false;
    if (this._connections) this._connections._active(this, true);
    const cb = this[kOnMessageBegin];
    if (typeof cb === 'function') cb.call(this);
  }

  _needsEOF() {
    if (this.type === 1) return false;
    const sc = this.statusCode;
    if (((sc / 100) | 0) === 1 || sc === 204 || sc === 304 || (this._flags & F_SKIPBODY)) return false;
    if ((this._flags & F_TRANSFER_ENCODING) && !(this._flags & F_CHUNKED)) return true;
    if (this._flags & (F_CHUNKED | F_CONTENT_LENGTH)) return false;
    return true;
  }

  _shouldKeepAlive() {
    if (this.httpMajor > 0 && this.httpMinor > 0) {
      if (this._flags & F_CONNECTION_CLOSE) return false;
    } else if (!(this._flags & F_CONNECTION_KEEP_ALIVE)) {
      return false;
    }
    return !this._needsEOF();
  }

  _headersComplete(p) {
    this._headersCompleted = true;
    if (this.type === 1) {
      this.upgrade = this.method === 5 ||
        ((this._flags & F_UPGRADE) !== 0 && (this._flags & F_CONNECTION_UPGRADE) !== 0);
    } else {
      this.upgrade = this.statusCode === 101 &&
        (this._flags & F_UPGRADE) !== 0 && (this._flags & F_CONNECTION_UPGRADE) !== 0;
    }
    const cb = this[kOnHeadersComplete];
    let ret = 0;
    if (typeof cb === 'function') {
      ret = cb.call(this, this.httpMajor, this.httpMinor, this._headersList,
        this.type === 1 ? this.method : undefined, this.type === 1 ? this.url : undefined,
        this.type === 2 ? this.statusCode : undefined, this.type === 2 ? this.statusMessage : undefined,
        this.upgrade, this._shouldKeepAlive());
    }
    this._headersList = null;
    if (ret === 1) this._flags |= F_SKIPBODY;
    else if (ret === 2) {
      this.upgrade = true;
      this._flags |= F_SKIPBODY;
    } else if (typeof ret === 'number' && ret < 0) {
      throw new ParseError('HPE_CB_HEADERS_COMPLETE', 'User callback error', p);
    }
    const hasBody = (this._flags & F_CHUNKED) !== 0 || this._contentLength > 0;
    if ((this.upgrade && (this.method === 5 || (this._flags & F_SKIPBODY) || !hasBody)) ||
        (this.type === 2 && this.statusCode === 101)) {
      // The rest is another protocol.
      this._messageComplete();
      this._state = S_UPGRADED;
      return 'upgrade';
    }
    if (this.type === 2 && this.statusCode === 100) return this._endMessage();
    const sc = this.statusCode;
    if ((this._flags & F_SKIPBODY) ||
        (this.type === 2 && (sc === 102 || sc === 103 || sc === 204 || sc === 304))) return this._endMessage();
    if (this._flags & F_CHUNKED) {
      this._state = S_CHUNK_SIZE;
      this._chunkLine = '';
      return;
    }
    if (this._flags & F_TRANSFER_ENCODING) {
      if (this.type === 1 && !(this._lenient & kLenientChunkedLength) && !(this._lenient & kLenientTransferEncoding)) {
        throw new ParseError('HPE_INVALID_TRANSFER_ENCODING', 'Request has invalid `Transfer-Encoding`', p);
      }
      this._state = S_BODY_EOF;
      return;
    }
    if (!(this._flags & F_CONTENT_LENGTH)) {
      if (!this._needsEOF()) return this._endMessage();
      this._state = S_BODY_EOF;
      return;
    }
    if (this._contentLength === 0) return this._endMessage();
    this._remaining = this._contentLength;
    this._state = S_BODY_LEN;
  }

  _body(data, p, n) {
    if (n <= 0) return;
    const cb = this[kOnBody];
    if (typeof cb === 'function') cb.call(this, fastBuffer(data.buffer, data.byteOffset + p, n));
  }

  _chunkSize(data, p) {
    const len = data.length;
    for (; p < len; p++) {
      const c = data[p];
      this._chunkLine += String.fromCharCode(c);
      if (c === 10) {
        p++;
        break;
      }
      if (this._chunkLine.length > 1024) throw new ParseError('HPE_INVALID_CHUNK_SIZE', 'Chunk size overflow', p);
    }
    const line = this._chunkLine;
    if (!line.endsWith('\n')) {
      // Fail on a bad size digit as soon as it comes.
      const m = /^[0-9a-fA-F]*/.exec(line)[0];
      if (m.length === 0 && line.length > 0) throw new ParseError('HPE_INVALID_CHUNK_SIZE', 'Invalid character in chunk size', p);
      return p;
    }
    this._chunkLine = '';
    let body = line.slice(0, -1);
    if (body.endsWith('\r')) body = body.slice(0, -1);
    else if (!(this._lenient & kLenientOptionalCRBeforeLF)) {
      throw new ParseError('HPE_CR_EXPECTED', 'Missing expected CR after chunk size', p);
    }
    const hex = /^[0-9a-fA-F]+/.exec(body);
    if (!hex) throw new ParseError('HPE_INVALID_CHUNK_SIZE', 'Invalid character in chunk size', p);
    const rest = body.slice(hex[0].length);
    if (rest !== '') {
      const ext = (this._lenient & kLenientSpacesAfterChunkSize) ? rest.trimStart() : rest;
      if (ext[0] !== ';') throw new ParseError('HPE_INVALID_CHUNK_SIZE', 'Invalid character in chunk size', p);
    }
    if (hex[0].length > 16) throw new ParseError('HPE_INVALID_CHUNK_SIZE', 'Chunk size overflow', p);
    const size = parseInt(hex[0], 16);
    if (size === 0) {
      this._state = S_TRAILERS;
      this._trailers = '';
      return p;
    }
    this._remaining = size;
    this._state = S_CHUNK_DATA;
    return p;
  }

  _chunkDataEnd(data, p) {
    // CRLF after the chunk's data.
    this._chunkLine += String.fromCharCode(data[p]);
    p++;
    const s = this._chunkLine;
    if (s === '\r') return p;
    this._chunkLine = '';
    if (s === '\r\n' || (s === '\n' && (this._lenient & kLenientOptionalCRBeforeLF))) {
      this._state = S_CHUNK_SIZE;
      return p;
    }
    if (s[0] === '\r') throw new ParseError('HPE_STRICT', 'Expected LF after chunk data', p);
    throw new ParseError('HPE_CR_EXPECTED', 'Missing expected CR after chunk data', p);
  }

  _takeTrailers(data, p) {
    const len = data.length;
    let t = this._trailers;
    for (; p < len; p++) {
      t += String.fromCharCode(data[p]);
      if (data[p] === 10 && (t === '\r\n' || t.endsWith('\r\n\r\n') || t === '\n')) {
        p++;
        break;
      }
      if (t.length > this._maxHeaderSize) throw new ParseError('HPE_HEADER_OVERFLOW', 'Header overflow', p);
    }
    this._trailers = t;
    if (!(t === '\r\n' || t.endsWith('\r\n\r\n') || t === '\n')) return p;
    const list = [];
    if (t !== '\r\n' && t !== '\n') {
      for (const line of t.slice(0, -4).split('\r\n')) {
        const h = this._parseHeaderLine({ text: line, bareLF: false }, p);
        list.push(h[0], h[1]);
      }
    }
    this._trailers = '';
    if (list.length) {
      const cb = this[kOnHeaders];
      if (typeof cb === 'function') cb.call(this, list, '');
    }
    this._endMessage();
    return p;
  }

  _messageComplete() {
    if (this._connections) this._connections._active(this, false);
    this._lastMessageStart = 0;
    const cb = this[kOnMessageComplete];
    if (typeof cb === 'function') cb.call(this);
    return undefined;
  }

  _endMessage() {
    const keep = this._shouldKeepAlive();
    this._messageComplete();
    if (this._state === S_UPGRADED || this._state === S_CLOSED) return;
    this._state = keep || (this._lenient & kLenientKeepAlive) ? S_START : S_CLOSED;
  }
}

HTTPParser.REQUEST = 1;
HTTPParser.RESPONSE = 2;
HTTPParser.kOnMessageBegin = kOnMessageBegin;
HTTPParser.kOnHeaders = kOnHeaders;
HTTPParser.kOnHeadersComplete = kOnHeadersComplete;
HTTPParser.kOnBody = kOnBody;
HTTPParser.kOnMessageComplete = kOnMessageComplete;
HTTPParser.kOnExecute = kOnExecute;
HTTPParser.kOnTimeout = kOnTimeout;
HTTPParser.kLenientNone = 0;
HTTPParser.kLenientHeaders = kLenientHeaders;
HTTPParser.kLenientChunkedLength = kLenientChunkedLength;
HTTPParser.kLenientKeepAlive = kLenientKeepAlive;
HTTPParser.kLenientTransferEncoding = kLenientTransferEncoding;
HTTPParser.kLenientVersion = kLenientVersion;
HTTPParser.kLenientDataAfterClose = kLenientDataAfterClose;
HTTPParser.kLenientOptionalLFAfterCR = kLenientOptionalLFAfterCR;
HTTPParser.kLenientOptionalCRLFAfterChunk = kLenientOptionalCRLFAfterChunk;
HTTPParser.kLenientOptionalCRBeforeLF = kLenientOptionalCRBeforeLF;
HTTPParser.kLenientSpacesAfterChunkSize = kLenientSpacesAfterChunkSize;
HTTPParser.kLenientAll = 1023;

// The parsers of a server's connections, for its timeouts and
// closeAllConnections/closeIdleConnections.
class ConnectionsList {
  constructor() {
    this._all = new Set();
    this._activeSet = new Set();
  }
  _add(parser) { this._all.add(parser); }
  _remove(parser) {
    this._all.delete(parser);
    this._activeSet.delete(parser);
  }
  _active(parser, on) {
    if (!this._all.has(parser)) return;
    if (on) this._activeSet.add(parser);
    else this._activeSet.delete(parser);
  }
  all() { return [...this._all]; }
  idle() { return [...this._all].filter((p) => p._lastMessageStart === 0); }
  active() { return [...this._activeSet]; }
  expired(headersTimeout, requestTimeout) {
    const now = process.hrtime.bigint();
    const hdl = headersTimeout > 0 ? now - BigInt(headersTimeout) * 1000000n : 0n;
    const rdl = requestTimeout > 0 ? now - BigInt(requestTimeout) * 1000000n : 0n;
    if (hdl <= 0n && rdl <= 0n) return [];
    const out = [];
    for (const p of this._activeSet) {
      if ((!p._headersCompleted && hdl > 0n && p._lastMessageStart < hdl) ||
          (rdl > 0n && p._lastMessageStart < rdl)) {
        out.push(p);
        this._activeSet.delete(p);
      }
    }
    return out;
  }
}

module.exports = { methods, allMethods, HTTPParser, ConnectionsList };
