// The natives under Node's lib/tls.js and lib/internal/tls/*: its C++ bindings
// tls_wrap and crypto's SecureContext and certificate store, here on nx's
// sockets: the handshake and the encryption are curl's, on the socket the
// TCP handle already holds (nxsh_js.cpp: tlsStart, tlsInfo, caBundle).
'use strict';

const nx = internal.nx;
const { setImmediate } = internal.timers;
const { Buffer } = require('buffer');
const certs = require('internal/tls/cert');
const { stream_wrap: { streamBaseState } } = require('internal/net_binding');

const UV_EOF = -4095;
const kReadBytesOrError = 0;
const kArrayBufferOffset = 1;

const constants = {
  TLS1_VERSION: 769,
  TLS1_1_VERSION: 770,
  TLS1_2_VERSION: 771,
  TLS1_3_VERSION: 772,
  SSL_OP_CIPHER_SERVER_PREFERENCE: 4194304,
};

// ── The certificate store ──

let bundled;
function getBundledRootCertificates() {
  if (bundled === undefined) {
    const text = nx.caBundle() || '';
    bundled = text.match(/-----BEGIN CERTIFICATE-----[\s\S]*?-----END CERTIFICATE-----/g) || [];
  }
  return bundled.slice();
}

// NODE_EXTRA_CA_CERTS, as Node reads it at startup.
let extra;
function getExtraCACertificates() {
  if (extra === undefined) {
    extra = [];
    const file = process.env.NODE_EXTRA_CA_CERTS;
    if (file) {
      try {
        const text = require('fs').readFileSync(file, 'latin1');
        extra = text.match(/-----BEGIN CERTIFICATE-----[\s\S]*?-----END CERTIFICATE-----/g) || [];
      } catch (err) {
        process.emitWarning(`Ignoring extra certs from \`${file}\`, load failed: ${err.message}`);
      }
    }
  }
  return extra.slice();
}

let userRoots = null;   // tls.setDefaultCACertificates
function resetRootCertStore(list) {
  userRoots = list ? Array.from(list, pemText) : null;
  rootIndex = null;
}
function getUserRootCertificates() { return userRoots ? userRoots.slice() : []; }

// The roots a context trusts when it was given no `ca`.
function defaultRoots() {
  if (userRoots) return userRoots;
  const ex = getExtraCACertificates();
  return ex.length ? getBundledRootCertificates().concat(ex) : null;   // null: curl's own bundle
}

// The trusted root whose subject is this name (getPeerCertificate(true)).
let rootIndex = null;
function findRoot(nameDer) {
  if (rootIndex === null) {
    rootIndex = [];
    for (const pem of userRoots || getBundledRootCertificates().concat(getExtraCACertificates())) {
      for (const der of certs.pemCerts(pem)) {
        try {
          rootIndex.push(certs.parse(der));
        } catch {
          // a certificate this reader cannot follow: not one to match
        }
      }
    }
  }
  return rootIndex.find((p) => certs.sameBytes(p.subjectDer, nameDer)) || null;
}

// OpenSSL's names for the ciphers Node lists (tls.getCiphers()).
const sslCiphers = [
  'TLS_AES_256_GCM_SHA384', 'TLS_CHACHA20_POLY1305_SHA256', 'TLS_AES_128_GCM_SHA256', 'TLS_AES_128_CCM_SHA256',
  'TLS_AES_128_CCM_8_SHA256', 'ECDHE-ECDSA-AES256-GCM-SHA384', 'ECDHE-RSA-AES256-GCM-SHA384',
  'DHE-RSA-AES256-GCM-SHA384', 'ECDHE-ECDSA-CHACHA20-POLY1305', 'ECDHE-RSA-CHACHA20-POLY1305',
  'DHE-RSA-CHACHA20-POLY1305', 'ECDHE-ECDSA-AES128-GCM-SHA256', 'ECDHE-RSA-AES128-GCM-SHA256',
  'DHE-RSA-AES128-GCM-SHA256', 'ECDHE-ECDSA-AES256-SHA384', 'ECDHE-RSA-AES256-SHA384', 'DHE-RSA-AES256-SHA256',
  'ECDHE-ECDSA-AES128-SHA256', 'ECDHE-RSA-AES128-SHA256', 'DHE-RSA-AES128-SHA256', 'ECDHE-ECDSA-AES256-SHA',
  'ECDHE-RSA-AES256-SHA', 'DHE-RSA-AES256-SHA', 'ECDHE-ECDSA-AES128-SHA', 'ECDHE-RSA-AES128-SHA',
  'DHE-RSA-AES128-SHA', 'RSA-PSK-AES256-GCM-SHA384', 'DHE-PSK-AES256-GCM-SHA384', 'RSA-PSK-CHACHA20-POLY1305',
  'DHE-PSK-CHACHA20-POLY1305', 'ECDHE-PSK-CHACHA20-POLY1305', 'AES256-GCM-SHA384', 'PSK-AES256-GCM-SHA384',
  'PSK-CHACHA20-POLY1305', 'RSA-PSK-AES128-GCM-SHA256', 'DHE-PSK-AES128-GCM-SHA256', 'AES128-GCM-SHA256',
  'PSK-AES128-GCM-SHA256', 'AES256-SHA256', 'AES128-SHA256', 'ECDHE-PSK-AES256-CBC-SHA384',
  'ECDHE-PSK-AES256-CBC-SHA', 'SRP-RSA-AES-256-CBC-SHA', 'SRP-AES-256-CBC-SHA', 'RSA-PSK-AES256-CBC-SHA384',
  'DHE-PSK-AES256-CBC-SHA384', 'RSA-PSK-AES256-CBC-SHA', 'DHE-PSK-AES256-CBC-SHA', 'AES256-SHA',
  'PSK-AES256-CBC-SHA384', 'PSK-AES256-CBC-SHA', 'ECDHE-PSK-AES128-CBC-SHA256', 'ECDHE-PSK-AES128-CBC-SHA',
  'SRP-RSA-AES-128-CBC-SHA', 'SRP-AES-128-CBC-SHA', 'RSA-PSK-AES128-CBC-SHA256', 'DHE-PSK-AES128-CBC-SHA256',
  'RSA-PSK-AES128-CBC-SHA', 'DHE-PSK-AES128-CBC-SHA', 'AES128-SHA', 'PSK-AES128-CBC-SHA256', 'PSK-AES128-CBC-SHA',
];
function getSSLCiphers() { return sslCiphers.slice(); }

// OpenSSL's cipher names and the IANA ones (getCipher().standardName).
const ianaNames = {
  'ECDHE-RSA-AES128-GCM-SHA256': 'TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256',
  'ECDHE-RSA-AES256-GCM-SHA384': 'TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384',
  'ECDHE-ECDSA-AES128-GCM-SHA256': 'TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256',
  'ECDHE-ECDSA-AES256-GCM-SHA384': 'TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384',
  'ECDHE-RSA-CHACHA20-POLY1305': 'TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256',
  'ECDHE-ECDSA-CHACHA20-POLY1305': 'TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256',
  'DHE-RSA-AES128-GCM-SHA256': 'TLS_DHE_RSA_WITH_AES_128_GCM_SHA256',
  'DHE-RSA-AES256-GCM-SHA384': 'TLS_DHE_RSA_WITH_AES_256_GCM_SHA384',
  'DHE-RSA-CHACHA20-POLY1305': 'TLS_DHE_RSA_WITH_CHACHA20_POLY1305_SHA256',
  'ECDHE-RSA-AES128-SHA256': 'TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256',
  'ECDHE-RSA-AES256-SHA384': 'TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384',
  'ECDHE-ECDSA-AES128-SHA256': 'TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256',
  'ECDHE-ECDSA-AES256-SHA384': 'TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384',
  'ECDHE-RSA-AES128-SHA': 'TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA',
  'ECDHE-RSA-AES256-SHA': 'TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA',
  'ECDHE-ECDSA-AES128-SHA': 'TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA',
  'ECDHE-ECDSA-AES256-SHA': 'TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA',
  'DHE-RSA-AES128-SHA256': 'TLS_DHE_RSA_WITH_AES_128_CBC_SHA256',
  'DHE-RSA-AES256-SHA256': 'TLS_DHE_RSA_WITH_AES_256_CBC_SHA256',
  'AES128-GCM-SHA256': 'TLS_RSA_WITH_AES_128_GCM_SHA256',
  'AES256-GCM-SHA384': 'TLS_RSA_WITH_AES_256_GCM_SHA384',
  'AES128-SHA256': 'TLS_RSA_WITH_AES_128_CBC_SHA256',
  'AES256-SHA256': 'TLS_RSA_WITH_AES_256_CBC_SHA256',
  'AES128-SHA': 'TLS_RSA_WITH_AES_128_CBC_SHA',
  'AES256-SHA': 'TLS_RSA_WITH_AES_256_CBC_SHA',
};
const opensslNames = {};
for (const k of Object.keys(ianaNames)) opensslNames[ianaNames[k]] = k;

// The cipher as getCipher() gives it, from either library's name for it.
function cipherInfo(raw) {
  let iana = raw.replace(/-/g, '_');
  if (!iana.startsWith('TLS_')) iana = ianaNames[raw] || raw;
  const name = iana.startsWith('TLS_') && !opensslNames[iana] ? iana : (opensslNames[iana] || raw);
  let version;
  if (/^TLS_(AES|CHACHA20)_/.test(iana)) version = 'TLSv1.3';
  else if (/GCM|CHACHA20|SHA256|SHA384/.test(name)) version = 'TLSv1.2';
  else version = 'TLSv1.0';
  return { name, standardName: iana, version };
}

// ── SecureContext: what a connection is to use ──

function pemText(v) {
  if (typeof v === 'string') return v;
  if (v && typeof v.byteLength === 'number') return Buffer.from(v.buffer, v.byteOffset, v.byteLength).toString('latin1');
  return String(v);
}

function unavailable(what) {
  const err = new Error(`${what} is not available in this node: TLS here is curl's client`);
  err.code = 'ERR_FEATURE_UNAVAILABLE_ON_PLATFORM';
  return err;
}

class SecureContext {
  constructor() {
    this._ca = [];
    this._certs = [];
    this._keys = [];
    this._roots = false;
    this._min = constants.TLS1_2_VERSION;
    this._max = constants.TLS1_3_VERSION;
    this._options = 0;
    this._ciphers = '';
    this._suites = '';
  }
  init(secureProtocol, min, max) {
    this._protocol = secureProtocol;
    this._min = min;
    this._max = max;
  }
  setOptions(o) { this._options = o; }
  addCACert(cert) { this._ca.push(pemText(cert)); }
  addRootCerts() { this._roots = true; }
  setCert(cert) { this._certs.push(pemText(cert)); }
  setKey(key, passphrase) {
    if (passphrase !== undefined && passphrase !== null && passphrase !== '') {
      throw unavailable('A key with a passphrase');
    }
    this._keys.push(pemText(key));
  }
  setCipherSuites(s) { this._suites = s; }
  setCiphers(s) { this._ciphers = s; }
  getMinProto() { return this._min; }
  getMaxProto() { return this._max; }
  setMinProto(v) { this._min = v; }
  setMaxProto(v) { this._max = v; }
  setAllowPartialTrustChain() {}
  setSigalgs() {}
  setECDHCurve() {}
  setDHParam() { return undefined; }
  addCRL() {}
  setSessionIdContext() {}
  setTicketKeys() {}
  getTicketKeys() { return Buffer.alloc(48); }
  setSessionTimeout() {}
  enableTicketKeyCallback() {}
  loadPKCS12() { throw unavailable('A PKCS#12 (pfx) certificate'); }
  getCertificate() { return this._certs.length ? certs.pemCerts(this._certs[0])[0] || null : null; }
  getIssuer() { return null; }
  close() {}

  // What tlsStart is given: the CA text (or undefined: the default roots),
  // the certificate and its key.
  _forStart() {
    let ca;
    if (this._ca.length) ca = this._ca.join('\n');
    else {
      const roots = defaultRoots();
      if (roots) ca = roots.join('\n');
    }
    return {
      ca,
      cert: this._certs.length ? this._certs.join('\n') : undefined,
      key: this._keys.length ? this._keys[0] : undefined,
    };
  }
}

// ── TLSWrap: the stream handle a TLSSocket reads and writes ──

// curl's notes on the handshake: the version, the cipher, the key exchange.
function parseLog(log) {
  const out = { protocol: null, cipher: null, group: null };
  let m = /SSL connection using (TLSv[\d.]+|SSLv3) \/ ([^\s/]+)(?: \/ ([^\s/]+))?/.exec(log);
  if (m) {
    out.protocol = m[1];
    out.cipher = m[2];
    if (m[3] && !/^(RSA|id-|RSASSA|ecdsa|ed25519|ed448)/i.test(m[3])) out.group = m[3];
    return out;
  }
  m = /(TLSv[\d.]+)[^\n]*?cipher is (\S+)/.exec(log) || /cipher is (\S+)[^\n]*?(TLSv[\d.]+)/.exec(log);
  if (m) {
    if (m[1].startsWith('TLSv')) {
      out.protocol = m[1];
      out.cipher = m[2];
    } else {
      out.cipher = m[1];
      out.protocol = m[2];
    }
    return out;
  }
  m = /cipher is (\S+)/.exec(log);
  if (m) out.cipher = m[1];
  return out;
}

const groupBits = { X25519: 253, X448: 448, prime256v1: 256, secp384r1: 384, secp521r1: 521 };
const verifyCodes = new Set([
  'UNABLE_TO_GET_ISSUER_CERT', 'CERT_SIGNATURE_FAILURE', 'CERT_NOT_YET_VALID', 'CERT_HAS_EXPIRED',
  'DEPTH_ZERO_SELF_SIGNED_CERT', 'SELF_SIGNED_CERT_IN_CHAIN', 'UNABLE_TO_GET_ISSUER_CERT_LOCALLY',
  'UNABLE_TO_VERIFY_LEAF_SIGNATURE', 'CERT_REVOKED', 'INVALID_CA', 'INVALID_PURPOSE', 'UNSPECIFIED',
  'ERR_TLS_CERT_ALTNAME_INVALID',
]);

function verifyErrorOf(code, message) {
  const err = new Error(message || code);
  err.code = code;
  return err;
}

let checkIdentity;

class TLSWrap {
  constructor(parent, context, isServer) {
    if (isServer) throw unavailable('A TLS server (tls.createServer, https.createServer)');
    this._parent = parent;
    this._context = context;
    this.reading = false;
    this.onread = null;
    this.isStreamBase = true;
    this._servername = null;
    this._reject = false;
    this._started = false;
    this._established = false;
    this._verifyError = null;
    this._altnameFailed = false;
    this._hostVerified = false;
    this._info = null;
    this._log = null;
    this._connectOptions = null;
    // The socket's bytes are this handle's now: plain text, past curl.
    parent.onread = (arrayBuffer) => {
      if (typeof this.onread === 'function') this.onread(arrayBuffer);
    };
  }

  getAsyncId() { return this._parent.getAsyncId(); }
  getProviderType() { return 64; }   // TLSWRAP, in async_wrap's Providers
  get fd() { return this._parent.fd; }
  get bytesRead() { return this._parent.bytesRead; }
  get bytesWritten() { return this._parent.bytesWritten; }

  readStart() { return this._parent.readStart(); }
  readStop() { return this._parent.readStop(); }
  useUserBuffer(buf) { this._parent.useUserBuffer(buf); }
  writeBuffer(req, data) { return this._parent.writeBuffer(req, data); }
  writeUtf8String(req, s) { return this._parent.writeUtf8String(req, s); }
  writeLatin1String(req, s) { return this._parent.writeLatin1String(req, s); }
  writeAsciiString(req, s) { return this._parent.writeAsciiString(req, s); }
  writeUcs2String(req, s) { return this._parent.writeUcs2String(req, s); }
  writev(req, chunks, allBuffers) { return this._parent.writev(req, chunks, allBuffers); }
  shutdown(req) { return this._parent.shutdown(req); }
  reset(cb) { return this._parent.reset(cb); }

  setVerifyMode(requestCert, rejectUnauthorized) { this._reject = !!rejectUnauthorized; }
  setServername(name) { this._servername = name; }
  getServername() { return this._servername || false; }
  setSession() {}
  getSession() { return undefined; }
  isSessionReused() { return false; }
  getTLSTicket() { return undefined; }
  getFinished() { return undefined; }
  getPeerFinished() { return undefined; }
  getSharedSigalgs() { return []; }
  getALPNNegotiatedProtocol() { return false; }
  setALPNProtocols() {}
  enableSessionCallbacks() {}
  enableKeylogCallback() {}
  enableTrace() {}
  enableCertCb() {}
  enableALPNCb() {}
  enablePskCallback() {}
  setPskIdentityHint() {}
  requestOCSP() {}
  setOCSPResponse() {}
  certCbDone() {}
  newSessionDone() {}
  endParser() {}
  destroySSL() {}
  writesIssuedByPrevListenerDone() {}
  setMaxSendFragment() { return 1; }
  setKeyCert() {}
  renegotiate() { throw unavailable('TLS renegotiation'); }
  exportKeyingMaterial() { throw unavailable('exportKeyingMaterial'); }
  receive() {}

  // The handshake: curl's, with what the context and the connect options ask.
  start() {
    if (this._started) return;
    this._started = true;
    checkIdentity ??= require('tls').checkServerIdentity;
    const net = require('net');
    const opts = this._connectOptions || {};
    const identity = opts.servername || opts.host || (opts.socket && opts.socket._host) || 'localhost';
    // The name check is curl's when it is Node's own check (it reads every
    // name the certificate holds); a checkServerIdentity of the script's own
    // runs on the certificate after the handshake.
    const nativeHost = this._reject && (opts.checkServerIdentity === undefined || opts.checkServerIdentity === checkIdentity);
    let name = this._servername || (nativeHost ? identity : '');
    if (net.isIP(name)) name = '';
    const ctx = this._context._forStart();
    const err = this._parent._startTLS({
      servername: name, verify: this._reject, verifyHost: nativeHost, ca: ctx.ca, cert: ctx.cert, key: ctx.key,
    }, (status, code, message, hostChecked) => this._onHandshake(status, code, message, hostChecked));
    if (err) {
      setImmediate(() => {
        if (typeof this.onerror !== 'function') return;
        // -95: this curl takes no PEM client certificate (the console's TLS
        // reads PKCS#12 only).
        const e = err === -95 ? unavailable('A client certificate (cert and key)') :
          require('internal/errors').errnoException(err, 'tlsStart');
        this.onerror(e);
      });
    }
  }

  _onHandshake(status, code, message, hostChecked) {
    const info = this._parent._tlsInfo() || { log: '', certs: [] };
    this._log = parseLog(info.log || '');
    this._chain = [];
    for (const lines of info.certs || []) {
      const pem = lines.find((l) => l.startsWith('Cert:'));
      if (pem) this._chain.push(...certs.pemCerts(pem.slice(5)));
    }
    if (status === 0) {
      this._established = true;
      this._hostVerified = !!hostChecked;
      // Not checked (rejectUnauthorized: false): what a check found.
      if (code && code !== 'ERR_TLS_CERT_ALTNAME_INVALID') this._verifyError = verifyErrorOf(code, message);
      if (typeof this.onhandshakedone === 'function') this.onhandshakedone();
      return;
    }
    if (verifyCodes.has(code)) {
      // The connection was made and the certificate turned down: the socket
      // turns it down as Node does, with the reason, after 'secure'.
      if (code === 'ERR_TLS_CERT_ALTNAME_INVALID') this._altnameFailed = true;
      else this._verifyError = verifyErrorOf(code, message);
      if (typeof this.onhandshakedone === 'function') this.onhandshakedone();
      return;
    }
    if (code === 'ECONNRESET') {
      // The peer went away: the stream ends, and the socket says so as Node
      // does ("Client network socket disconnected before secure TLS ...").
      streamBaseState[kReadBytesOrError] = UV_EOF;
      streamBaseState[kArrayBufferOffset] = 0;
      if (typeof this.onread === 'function') this.onread(undefined);
      return;
    }
    const m = /^(?:[^:]*\/[\d.]+: )?(.*)$/s.exec(message || '');
    const err = new Error(m ? m[1] : message);
    const parts = /error:[0-9A-Fa-f]+:([^:]*):([^:]*):([^:\n]*)/.exec(message || '');
    if (parts) {
      err.library = parts[1];
      if (parts[2]) err.function = parts[2];
      err.reason = parts[3];
    }
    err.code = code;
    if (typeof this.onerror === 'function') this.onerror(err);
  }

  verifyError() {
    if (this._verifyError) return this._verifyError;
    return null;
  }

  getPeerCertificate(detailed) {
    if (!this._chain || !this._chain.length) return null;
    return certs.chainToLegacy(this._chain, !!detailed, findRoot);
  }
  getCertificate() {
    const der = this._context.getCertificate();
    return der ? certs.chainToLegacy([der], false) : null;
  }
  getPeerX509Certificate() { return undefined; }
  getX509Certificate() { return undefined; }

  getProtocol() {
    if (!this._established) return null;
    return (this._log && this._log.protocol) || 'unknown';
  }
  getCipher() {
    if (!this._established || !this._log || !this._log.cipher) return undefined;
    return cipherInfo(this._log.cipher);
  }
  // The key exchange of a TLS 1.2 connection (Node shows none for 1.3).
  getEphemeralKeyInfo() {
    const g = this._log && this._log.group;
    if (!g || this._log.protocol === 'TLSv1.3') return {};
    return { type: 'ECDH', name: g, size: groupBits[g] || 0 };
  }
}

// tls_wrap.wrap(handle, context, isServer, hasActiveWrite)
function wrap(handle, context, isServer) {
  return new TLSWrap(handle, context, isServer);
}

module.exports = {
  constants,
  crypto: {
    SecureContext,
    getBundledRootCertificates,
    getExtraCACertificates,
    getSystemCACertificates: () => [],
    getUserRootCertificates,
    resetRootCertStore,
    getSSLCiphers,
    startLoadingCertificatesOffThread() {},
  },
  tls_wrap: { TLSWrap, wrap, HAVE_SSL_TRACE: 0 },
  unavailable,
};
