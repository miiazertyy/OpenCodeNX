// The natives under Node's lib/tls.js and lib/internal/tls/*: its C++ bindings
// tls_wrap (src/crypto/crypto_tls.cc) and crypto's SecureContext and
// certificate store, here in JS on Mbed TLS (src/core/nxsh_tls.cpp: a
// connection whose records go through two byte queues, as OpenSSL's go
// through Node's memory BIOs). What TLSWrap does around OpenSSL (ClearIn,
// ClearOut, EncOut, Cycle, the write queue, the ClientHello callbacks) is
// done here around those connections, step for step.
'use strict';

const nx = internal.nx;
const { Buffer } = require('buffer');
const certs = require('internal/tls/cert');
const { stream_wrap: { streamBaseState, WriteWrap }, uv } = require('internal/net_binding');
const { fromLoop, mc } = require('internal/callback_scope');

const UV_EOF = -4095;
const UV_EPROTO = uv.UV_EPROTO;
const UV_ECANCELED = uv.UV_ECANCELED;
const kReadBytesOrError = 0;
const kArrayBufferOffset = 1;
const kBytesWritten = 2;
const kLastWriteWasAsync = 3;

const constants = {
  TLS1_VERSION: 769,
  TLS1_1_VERSION: 770,
  TLS1_2_VERSION: 771,
  TLS1_3_VERSION: 772,
  SSL_OP_CIPHER_SERVER_PREFERENCE: 4194304,
};
const SSL_OP_NO_TICKET = 0x4000;
const SSL_OP_NO_TLSv1_2 = 0x08000000;
const SSL_OP_NO_TLSv1_3 = 0x20000000;

let ownerSymbol;
function owner(handle) {
  if (ownerSymbol === undefined) ownerSymbol = require('internal/async_hooks').symbols.owner_symbol;
  return handle[ownerSymbol];
}

// Node's env->SetImmediate: from the loop, before the timers' immediates.
function later(fn) {
  internal.timers.setImmediate(() => fromLoop(fn));
}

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
  rootsHandle = null;
}
function getUserRootCertificates() { return userRoots ? userRoots.slice() : []; }

function defaultRootList() {
  return userRoots || getBundledRootCertificates().concat(getExtraCACertificates());
}

// The default roots, parsed once and shared by the contexts that use them.
let rootsHandle = null;
function defaultRoots() {
  if (rootsHandle === null) rootsHandle = nx.tlsRoots(defaultRootList().join('\n'));
  return rootsHandle;
}

// The trusted root whose subject is this name (getPeerCertificate(true)).
let rootIndex = null;
function findRoot(nameDer) {
  if (rootIndex === null) {
    rootIndex = [];
    for (const pem of defaultRootList()) {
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

// ── Cipher suites ──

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

// The suites this TLS has, in OpenSSL's default order: IANA number,
// OpenSSL's name, the IANA name, the version OpenSSL gives the cipher, and
// what OpenSSL's cipher strings match it by (key exchange, authentication,
// encryption, MAC).
const suiteTable = [
  [0x1302, 'TLS_AES_256_GCM_SHA384', 'TLS_AES_256_GCM_SHA384', 'TLSv1.3', 'TLS13', '', 'AES256GCM', 'AEAD'],
  [0x1303, 'TLS_CHACHA20_POLY1305_SHA256', 'TLS_CHACHA20_POLY1305_SHA256', 'TLSv1.3', 'TLS13', '', 'CHACHA20', 'AEAD'],
  [0x1301, 'TLS_AES_128_GCM_SHA256', 'TLS_AES_128_GCM_SHA256', 'TLSv1.3', 'TLS13', '', 'AES128GCM', 'AEAD'],
  [0xC02C, 'ECDHE-ECDSA-AES256-GCM-SHA384', 'TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384', 'TLSv1.2', 'ECDHE', 'ECDSA', 'AES256GCM', 'AEAD'],
  [0xC030, 'ECDHE-RSA-AES256-GCM-SHA384', 'TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384', 'TLSv1.2', 'ECDHE', 'RSA', 'AES256GCM', 'AEAD'],
  [0x009F, 'DHE-RSA-AES256-GCM-SHA384', 'TLS_DHE_RSA_WITH_AES_256_GCM_SHA384', 'TLSv1.2', 'DHE', 'RSA', 'AES256GCM', 'AEAD'],
  [0xCCA9, 'ECDHE-ECDSA-CHACHA20-POLY1305', 'TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256', 'TLSv1.2', 'ECDHE', 'ECDSA', 'CHACHA20', 'AEAD'],
  [0xCCA8, 'ECDHE-RSA-CHACHA20-POLY1305', 'TLS_ECDHE_RSA_WITH_CHACHA20_POLY1305_SHA256', 'TLSv1.2', 'ECDHE', 'RSA', 'CHACHA20', 'AEAD'],
  [0xCCAA, 'DHE-RSA-CHACHA20-POLY1305', 'TLS_DHE_RSA_WITH_CHACHA20_POLY1305_SHA256', 'TLSv1.2', 'DHE', 'RSA', 'CHACHA20', 'AEAD'],
  [0xC02B, 'ECDHE-ECDSA-AES128-GCM-SHA256', 'TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256', 'TLSv1.2', 'ECDHE', 'ECDSA', 'AES128GCM', 'AEAD'],
  [0xC02F, 'ECDHE-RSA-AES128-GCM-SHA256', 'TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256', 'TLSv1.2', 'ECDHE', 'RSA', 'AES128GCM', 'AEAD'],
  [0x009E, 'DHE-RSA-AES128-GCM-SHA256', 'TLS_DHE_RSA_WITH_AES_128_GCM_SHA256', 'TLSv1.2', 'DHE', 'RSA', 'AES128GCM', 'AEAD'],
  [0xC024, 'ECDHE-ECDSA-AES256-SHA384', 'TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA384', 'TLSv1.2', 'ECDHE', 'ECDSA', 'AES256', 'SHA384'],
  [0xC028, 'ECDHE-RSA-AES256-SHA384', 'TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA384', 'TLSv1.2', 'ECDHE', 'RSA', 'AES256', 'SHA384'],
  [0x006B, 'DHE-RSA-AES256-SHA256', 'TLS_DHE_RSA_WITH_AES_256_CBC_SHA256', 'TLSv1.2', 'DHE', 'RSA', 'AES256', 'SHA256'],
  [0xC023, 'ECDHE-ECDSA-AES128-SHA256', 'TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256', 'TLSv1.2', 'ECDHE', 'ECDSA', 'AES128', 'SHA256'],
  [0xC027, 'ECDHE-RSA-AES128-SHA256', 'TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA256', 'TLSv1.2', 'ECDHE', 'RSA', 'AES128', 'SHA256'],
  [0x0067, 'DHE-RSA-AES128-SHA256', 'TLS_DHE_RSA_WITH_AES_128_CBC_SHA256', 'TLSv1.2', 'DHE', 'RSA', 'AES128', 'SHA256'],
  [0xC00A, 'ECDHE-ECDSA-AES256-SHA', 'TLS_ECDHE_ECDSA_WITH_AES_256_CBC_SHA', 'TLSv1.0', 'ECDHE', 'ECDSA', 'AES256', 'SHA1'],
  [0xC014, 'ECDHE-RSA-AES256-SHA', 'TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA', 'TLSv1.0', 'ECDHE', 'RSA', 'AES256', 'SHA1'],
  [0x0039, 'DHE-RSA-AES256-SHA', 'TLS_DHE_RSA_WITH_AES_256_CBC_SHA', 'SSLv3', 'DHE', 'RSA', 'AES256', 'SHA1'],
  [0xC009, 'ECDHE-ECDSA-AES128-SHA', 'TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA', 'TLSv1.0', 'ECDHE', 'ECDSA', 'AES128', 'SHA1'],
  [0xC013, 'ECDHE-RSA-AES128-SHA', 'TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA', 'TLSv1.0', 'ECDHE', 'RSA', 'AES128', 'SHA1'],
  [0x0033, 'DHE-RSA-AES128-SHA', 'TLS_DHE_RSA_WITH_AES_128_CBC_SHA', 'SSLv3', 'DHE', 'RSA', 'AES128', 'SHA1'],
  [0x009D, 'AES256-GCM-SHA384', 'TLS_RSA_WITH_AES_256_GCM_SHA384', 'TLSv1.2', 'RSA', 'RSA', 'AES256GCM', 'AEAD'],
  [0x009C, 'AES128-GCM-SHA256', 'TLS_RSA_WITH_AES_128_GCM_SHA256', 'TLSv1.2', 'RSA', 'RSA', 'AES128GCM', 'AEAD'],
  [0x003D, 'AES256-SHA256', 'TLS_RSA_WITH_AES_256_CBC_SHA256', 'TLSv1.2', 'RSA', 'RSA', 'AES256', 'SHA256'],
  [0x003C, 'AES128-SHA256', 'TLS_RSA_WITH_AES_128_CBC_SHA256', 'TLSv1.2', 'RSA', 'RSA', 'AES128', 'SHA256'],
  [0x0035, 'AES256-SHA', 'TLS_RSA_WITH_AES_256_CBC_SHA', 'SSLv3', 'RSA', 'RSA', 'AES256', 'SHA1'],
  [0x002F, 'AES128-SHA', 'TLS_RSA_WITH_AES_128_CBC_SHA', 'SSLv3', 'RSA', 'RSA', 'AES128', 'SHA1'],
].map(([id, name, std, version, kx, au, enc, mac]) => ({ id, name, std, version, kx, au, enc, mac }));
const suiteById = new Map(suiteTable.map((s) => [s.id, s]));
const suiteByName = new Map();
for (const s of suiteTable) {
  suiteByName.set(s.name, s);
  suiteByName.set(s.std, s);
}

// Whether a suite is one an OpenSSL cipher-string word names.
function suiteMatches(s, word) {
  if (suiteByName.has(word)) return suiteByName.get(word) === s;
  switch (word.toUpperCase()) {
    case 'ALL': case 'HIGH': case 'DEFAULT': case 'SECURE': case 'COMPLEMENTOFALL': return true;
    case 'ECDHE': case 'EECDH': case 'KEECDH': case 'KECDHE': return s.kx === 'ECDHE';
    case 'DHE': case 'EDH': case 'KEDH': case 'KDHE': case 'DH': return s.kx === 'DHE';
    case 'RSA': case 'KRSA': return s.kx === 'RSA';
    case 'ARSA': return s.au === 'RSA';
    case 'ECDSA': case 'AECDSA': return s.au === 'ECDSA';
    case 'AES': return s.enc.startsWith('AES');
    case 'AES128': return s.enc.startsWith('AES128');
    case 'AES256': return s.enc.startsWith('AES256');
    case 'AESGCM': return s.enc.endsWith('GCM');
    case 'CHACHA20': return s.enc === 'CHACHA20';
    case 'SHA1': case 'SHA': return s.mac === 'SHA1';
    case 'SHA256': return s.mac === 'SHA256' || (s.mac === 'AEAD' && !s.std.endsWith('SHA384'));
    case 'SHA384': return s.mac === 'SHA384' || s.std.endsWith('SHA384');
    case 'TLSV1.2': return s.version === 'TLSv1.2';
    case 'TLSV1': case 'TLSV1.0': case 'SSLV3': return s.version === 'TLSv1.0' || s.version === 'SSLv3';
    default: return false;   // MEDIUM, LOW, NULL, PSK, SRP, CAMELLIA, ...: none here
  }
}

// OpenSSL's cipher list language (SSL_CTX_set_cipher_list), for the suites
// below TLS 1.3: names and words, "+" joining words, "!" "-" "+" before
// them; @STRENGTH and @SECLEVEL change nothing here.
function parseCipherList(text) {
  const list = [];
  const banned = new Set();
  for (let tok of String(text).split(/[:, ]+/)) {
    if (!tok || tok[0] === '@') continue;
    let op = '';
    if ('!-+'.includes(tok[0])) {
      op = tok[0];
      tok = tok.slice(1);
    }
    const words = tok.split('+').filter(Boolean);
    if (!words.length) continue;
    const hit = suiteTable.filter((s) => s.kx !== 'TLS13' && words.every((w) => suiteMatches(s, w)));
    for (const s of hit) {
      const i = list.indexOf(s);
      if (op === '!') {
        banned.add(s);
        if (i >= 0) list.splice(i, 1);
      } else if (op === '-') {
        if (i >= 0) list.splice(i, 1);
      } else if (op === '+') {
        if (i >= 0) {
          list.splice(i, 1);
          list.push(s);
        }
      } else if (!banned.has(s) && i < 0) {
        list.push(s);
      }
    }
  }
  return list;
}

// getCipher(): as Node's GetCipherInfo gives it.
function cipherInfo(id) {
  const s = suiteById.get(id);
  if (!s) return { name: 'unknown', standardName: 'unknown', version: 'unknown' };
  return { name: s.name, standardName: s.std, version: s.version };
}

// Groups (ecdhCurve) by their names in OpenSSL, and IANA numbers.
const groupIds = {
  X25519: 29, x25519: 29, X448: 30, x448: 30,
  'P-256': 23, prime256v1: 23, secp256r1: 23,
  'P-384': 24, secp384r1: 24,
  'P-521': 25, secp521r1: 25,
};
const groupNames = { 29: 'X25519', 30: 'X448', 23: 'prime256v1', 24: 'secp384r1', 25: 'secp521r1' };
const groupBits = { 29: 253, 30: 448, 23: 256, 24: 384, 25: 521 };
// OpenSSL's default list, in its order.
const defaultGroups = [29, 23, 30, 25, 24];

// ── Errors as OpenSSL words them ──

// The part of an error message before "error:", which OpenSSL makes from
// the thread: one per process here.
let threadTag;
function errorPrefix() {
  if (threadTag === undefined) {
    const n = (Math.imul(process.pid | 0, 2654435761) >>> 0).toString(16).toUpperCase().padStart(8, '0');
    threadTag = `0000${n}`.slice(-8).padStart(12, '0') + '0000';
  }
  return threadTag;
}

// An SSL routines error as TLSWrap's ClearOut makes it (GetBIOError).
function sslError(reason, code, func, where, data) {
  const hex = code.toString(16).toUpperCase().padStart(8, '0');
  const err = new Error(`${errorPrefix()}:error:${hex}:SSL routines:${func}:${reason}:${where}:${data || ''}\n`);
  err.library = 'SSL routines';
  err.reason = reason;
  err.code = 'ERR_SSL_' + reason.toUpperCase().replace(/ /g, '_');
  return err;
}

// OpenSSL's words for the alerts a peer sends (SSL_R_*_ALERT_*).
const alertWords = {
  10: 'ssl/tls alert unexpected message', 20: 'ssl/tls alert bad record mac',
  21: 'tlsv1 alert decryption failed', 22: 'tlsv1 alert record overflow',
  30: 'ssl/tls alert decompression failure', 40: 'ssl/tls alert handshake failure',
  41: 'ssl/tls alert no certificate', 42: 'ssl/tls alert bad certificate',
  43: 'ssl/tls alert unsupported certificate', 44: 'ssl/tls alert certificate revoked',
  45: 'ssl/tls alert certificate expired', 46: 'ssl/tls alert certificate unknown',
  47: 'ssl/tls alert illegal parameter', 48: 'tlsv1 alert unknown ca', 49: 'tlsv1 alert access denied',
  50: 'tlsv1 alert decode error', 51: 'tlsv1 alert decrypt error', 60: 'tlsv1 alert export restriction',
  70: 'tlsv1 alert protocol version', 71: 'tlsv1 alert insufficient security',
  80: 'tlsv1 alert internal error', 86: 'tlsv1 alert inappropriate fallback',
  90: 'tlsv1 alert user cancelled', 100: 'tlsv1 alert no renegotiation',
  109: 'tlsv13 alert missing extension', 110: 'tlsv1 unsupported extension',
  111: 'tlsv1 certificate unobtainable', 112: 'tlsv1 unrecognized name',
  113: 'tlsv1 bad certificate status response', 114: 'tlsv1 bad certificate hash value',
  115: 'tlsv1 alert unknown psk identity', 116: 'tlsv13 alert certificate required',
  120: 'tlsv1 alert no application protocol',
};

const kSsl = '../deps/openssl/openssl/ssl';
const kStatemSrvr = `${kSsl}/statem/statem_srvr.c`;
const kStatemClnt = `${kSsl}/statem/statem_clnt.c`;
const kRecord = `${kSsl}/record/methods/tlsany_meth.c`;

// What went wrong in a connection, as OpenSSL would have said it.
function connError(conn, isServer, firstBytes) {
  const [code, alertIn] = conn.lastError();
  const high = -((-code) & 0xff80);
  if (high === -0x7780 && alertIn >= 0) {   // FATAL_ALERT_MESSAGE: the peer's alert
    return sslError(alertWords[alertIn] || `ssl/tls alert ${alertIn}`, 0x0A000000 + 1000 + alertIn,
                    'ssl3_read_bytes', `${kSsl}/record/rec_layer_s3.c:918`, `SSL alert number ${alertIn}`);
  }
  switch (high) {
    case -0x7200:   // INVALID_RECORD
    case -0x7700:   // UNEXPECTED_MESSAGE
      if (isServer && firstBytes && /^(GET|POST|HEAD|PUT|DELETE|OPTIONS|PATCH) /.test(firstBytes)) {
        return sslError('http request', 0x0A00009C, 'tls_validate_record_header', `${kRecord}:68`);
      }
      if (high === -0x7200) return sslError('wrong version number', 0x0A00010B, 'tls_validate_record_header', `${kRecord}:78`);
      return sslError('unexpected message', 0x0A0000F4, isServer ? 'ossl_statem_server_read_transition' : 'ossl_statem_client_read_transition',
                      `${kSsl}/statem/${isServer ? 'statem_srvr.c:353' : 'statem_clnt.c:400'}`);
    case -0x7580: return sslError('no application protocol', 0x0A0000EB, 'tls_handle_alpn', `${kStatemSrvr}:2304`);
    case -0x6E80:
      if (isServer) return sslError('unsupported protocol', 0x0A000102, 'tls_early_post_process_client_hello', `${kStatemSrvr}:1780`);
      return sslError('unsupported protocol', 0x0A000102, 'tls_setup_handshake', `${kSsl}/statem/statem_lib.c:153`);
    case -0x7480:   // NO_CLIENT_CERTIFICATE
      return sslError('peer did not return a certificate', 0x0A0000C7, 'tls_process_client_certificate', `${kStatemSrvr}:3765`);
    case -0x6E00:   // HANDSHAKE_FAILURE
      if (isServer) return sslError('no shared cipher', 0x0A0000C1, 'tls_post_process_client_hello', `${kStatemSrvr}:2362`);
      return sslError('handshake failure', 0x0A0000E5, 'tls_process_server_hello', `${kStatemClnt}:1521`);
    case -0x7180: return sslError('bad record mac', 0x0A000119, 'tls13_cipher', `${kSsl}/record/methods/tls13_meth.c:257`);
    case -0x7300: return sslError('decode error', 0x0A000138, isServer ? 'tls_process_client_hello' : 'tls_process_server_hello',
                                  `${isServer ? kStatemSrvr : kStatemClnt}:1521`);
    case -0x6600: return sslError('illegal parameter', 0x0A00012F, 'tls_parse_ctos_key_share', `${kSsl}/statem/extensions_srvr.c:690`);
    case -0x7A00: return sslError('certificate verify failed', 0x0A000086, 'tls_post_process_server_certificate', `${kStatemClnt}:2124`);
    default: break;
  }
  let words = nx.tlsStrerror(code).replace(/^SSL - /, '').replace(/\.$/, '').toLowerCase();
  if (!words) words = 'internal error';
  return sslError(words, 0x0A000044, 'ssl_internal', `${kSsl}/ssl_lib.c:1`);
}

// A crypto error as ThrowCryptoError makes it: "error:XXXXXXXX:lib::reason",
// its code with the library's short name for the libraries Node names
// (PEM, X509, ASN1, ...), without for the others (DECODER, Provider).
function cryptoError(hex, lib, reason, stack, short) {
  const err = new Error(`error:${hex}:${lib}::${reason}`);
  if (stack) err.opensslErrorStack = stack;
  err.library = lib;
  err.reason = reason;
  err.code = 'ERR_OSSL_' + (short ? short + '_' : '') + reason.toUpperCase().replace(/ /g, '_');
  return err;
}

const kAsn1Stack = [
  'error:0688010A:asn1 encoding routines::nested asn1 error',
  'error:06800066:asn1 encoding routines::bad object header',
];

// A key that would not load (PK_PASSWORD_REQUIRED / _MISMATCH, PEM's
// PASSWORD_MISMATCH: a passphrase; anything else: not a key).
function keyError(code, text) {
  if (code === -0x3C00 || code === -0x3B80 || code === -0x1380 || code === -0x1300) {
    return cryptoError('1C800064', 'Provider routines', 'bad decrypt', [
      'error:11800074:PKCS12 routines::pkcs12 cipherfinal error',
      'error:1C800064:Provider routines::bad decrypt',
      'error:11800074:PKCS12 routines::pkcs12 cipherfinal error',
    ]);
  }
  if (!/-----BEGIN/.test(text)) return cryptoError('1E08010C', 'DECODER routines', 'unsupported');
  return cryptoError('1E08010C', 'DECODER routines', 'unsupported',
                     kAsn1Stack.concat('error:0680009B:asn1 encoding routines::too long'));
}

function certError(text) {
  if (!/-----BEGIN/.test(text)) return cryptoError('0480006C', 'PEM routines', 'no start line', undefined, 'PEM');
  return cryptoError('0680009B', 'asn1 encoding routines', 'too long',
                     ['error:0488000D:PEM routines::ASN1 lib'].concat(kAsn1Stack), 'ASN1');
}

// ── SecureContext: Node's crypto SecureContext ──

function pemText(v) {
  if (typeof v === 'string') return v;
  if (v && typeof v.byteLength === 'number') return Buffer.from(v.buffer, v.byteOffset, v.byteLength).toString('latin1');
  return String(v);
}

function unavailable(what) {
  const err = new Error(`${what} is not available in this node`);
  err.code = 'ERR_FEATURE_UNAVAILABLE_ON_PLATFORM';
  return err;
}

class SecureContext {
  constructor() {
    this._native = nx.tlsContext();
    this._min = constants.TLS1_2_VERSION;
    this._max = constants.TLS1_3_VERSION;
    this._options = 0;
    this._ciphers = null;     // the suites below TLS 1.3, or null: the defaults
    this._suites13 = null;    // TLS 1.3's, or null
    this._groups = defaultGroups;
    this._ownCA = false;
    this._hasCert = false;
  }
  init(secureProtocol, min, max) {
    if (min) this._min = min;
    if (max) this._max = max;
  }
  setOptions(o) { this._options = Number(o) || 0; }
  addCACert(cert) {
    this._native.addCA(pemText(cert));
    this._ownCA = true;
  }
  addRootCerts() { this._native.useRoots(defaultRoots()); }
  setCert(cert) {
    const text = pemText(cert);
    const r = this._native.setCert(text);
    if (r !== 0) throw certError(text);
    this._hasCert = true;
  }
  setKey(key, passphrase) {
    const pass = passphrase === undefined || passphrase === null ? null : pemText(passphrase);
    const r = this._native.setKey(pemText(key), pass);
    if (r === -0x7f01) throw cryptoError('05800074', 'x509 certificate routines', 'key values mismatch', undefined, 'X509');
    if (r !== 0) throw keyError(r, pemText(key));
  }
  setCipherSuites(s) {
    this._suites13 = String(s).split(':').map((n) => suiteByName.get(n)).filter((x) => x && x.kx === 'TLS13');
  }
  setCiphers(s) { this._ciphers = parseCipherList(s); }
  getMinProto() { return this._min; }
  getMaxProto() { return this._max; }
  setMinProto(v) { this._min = v; }
  setMaxProto(v) { this._max = v; }
  setAllowPartialTrustChain() {}
  setSigalgs() {}
  setECDHCurve(curve) {
    if (curve === 'auto' || !curve) {
      this._groups = defaultGroups;
      return;
    }
    const list = String(curve).split(':').map((n) => groupIds[n]);
    if (list.some((g) => g === undefined)) throw new TypeError('Failed to set ECDH curve');
    this._groups = list;
  }
  setDHParam() { return undefined; }
  addCRL(crl) {
    if (this._native.addCRL(pemText(crl)) !== 0) {
      const err = new Error('Failed to parse CRL');
      err.code = 'ERR_CRYPTO_OPERATION_FAILED';
      throw err;
    }
  }
  setSessionIdContext() {}
  setTicketKeys(keys) { this._native.setTicketKeys(keys); }
  getTicketKeys() {
    const k = this._native.getTicketKeys();
    return Buffer.from(k.buffer, k.byteOffset, k.length);
  }
  setSessionTimeout(t) { this._native.setSessionTimeout(t); }
  enableTicketKeyCallback() {}
  loadPKCS12() { throw unavailable('A PKCS#12 (pfx) certificate'); }
  setClientCertEngine() { throw unavailable('An OpenSSL engine'); }
  setEngineKey() { throw unavailable('An OpenSSL engine'); }
  getCertificate() {
    const der = this._native.getCertificate();
    return der ? Buffer.from(der.buffer, der.byteOffset, der.length) : null;
  }
  getIssuer() { return null; }
  close() {}

  // What a connection made from this context is set up with.
  _suiteIds() {
    if (this._ciphers === null && this._suites13 === null) return undefined;
    const t13 = this._suites13 === null ? suiteTable.filter((s) => s.kx === 'TLS13') : this._suites13;
    const t12 = this._ciphers === null ? parseCipherList(require('crypto').constants.defaultCipherList) : this._ciphers;
    return t13.concat(t12).map((s) => s.id);
  }
  _versions() {
    let min = this._min, max = this._max;
    if (this._options & SSL_OP_NO_TLSv1_3) max = Math.min(max, constants.TLS1_2_VERSION);
    if (this._options & SSL_OP_NO_TLSv1_2) min = Math.max(min, constants.TLS1_3_VERSION);
    return [min, max];
  }
}

// ── The ClientHello, read before the TLS library sees it ──

// What a server's callbacks need of it (Node's ClientHelloParser and its
// EarlyClientHelloCallback's SNI): null while it is not all here, false
// when it is not a ClientHello.
function parseClientHello(buf) {
  let off = 0;
  const parts = [];
  while (off + 5 <= buf.length) {
    if (buf[off] !== 22) return false;
    const len = (buf[off + 3] << 8) | buf[off + 4];
    if (off + 5 + len > buf.length) return null;
    parts.push(buf.subarray(off + 5, off + 5 + len));
    off += 5 + len;
    const h = parts.length === 1 ? parts[0] : Buffer.concat(parts);
    if (h.length >= 4) {
      if (h[0] !== 1) return false;
      const mlen = (h[1] << 16) | (h[2] << 8) | h[3];
      if (h.length >= 4 + mlen) return helloBody(h.subarray(4, 4 + mlen));
      if (mlen > 65536) return false;
    }
  }
  if (buf.length > 0 && buf[0] !== 22) return false;
  return null;
}

function helloBody(b) {
  const out = { servername: '', alpn: null, sessionId: Buffer.alloc(0), ticket: false, ocsp: false, badName: false,
                sigalgs: [] };
  let p = 34;
  if (p >= b.length) return out;
  const sidLen = b[p];
  out.sessionId = Buffer.from(b.subarray(p + 1, p + 1 + sidLen));
  p += 1 + sidLen;
  if (p + 2 > b.length) return out;
  p += 2 + ((b[p] << 8) | b[p + 1]);
  if (p + 1 > b.length) return out;
  p += 1 + b[p];
  if (p + 2 > b.length) return out;
  const end = Math.min(b.length, p + 2 + ((b[p] << 8) | b[p + 1]));
  p += 2;
  while (p + 4 <= end) {
    const type = (b[p] << 8) | b[p + 1];
    const len = (b[p + 2] << 8) | b[p + 3];
    const d = b.subarray(p + 4, Math.min(end, p + 4 + len));
    p += 4 + len;
    if (type === 0) {
      // RFC 6066: one host_name, as Node's ServerName() takes it.
      const listLen = d.length >= 2 ? (d[0] << 8) | d[1] : -1;
      const nameLen = d.length >= 5 ? (d[3] << 8) | d[4] : -1;
      if (listLen + 2 !== d.length || d[2] !== 0 || nameLen + 3 !== listLen || nameLen === 0 ||
          d.subarray(5, 5 + nameLen).includes(0)) {
        out.badName = true;
      } else {
        out.servername = Buffer.from(d.subarray(5, 5 + nameLen)).toString('latin1');
      }
    } else if (type === 16 && d.length >= 2) {
      out.alpn = Buffer.from(d.subarray(2, 2 + ((d[0] << 8) | d[1])));
    } else if (type === 35) {
      out.ticket = d.length > 0;
    } else if (type === 5) {
      out.ocsp = d.length > 0 && d[0] === 1;
    } else if (type === 13 && d.length >= 2) {
      const n = Math.min(d.length, 2 + ((d[0] << 8) | d[1]));
      for (let i = 2; i + 1 < n; i += 2) out.sigalgs.push((d[i] << 8) | d[i + 1]);
    }
  }
  return out;
}

// The signature algorithms a client offered that OpenSSL would share, by
// the names its getSharedSigalgs() gives them (SHA-1 ones are below its
// default security level). 3: any version, 2: TLS 1.2 only, 1: TLS 1.3 only.
const kSigalgs = new Map([
  [0x0904, ['id-ml-dsa-44+UNDEF', 1]], [0x0905, ['id-ml-dsa-65+UNDEF', 1]], [0x0906, ['id-ml-dsa-87+UNDEF', 1]],
  [0x0403, ['ECDSA+SHA256', 3]], [0x0503, ['ECDSA+SHA384', 3]], [0x0603, ['ECDSA+SHA512', 3]],
  [0x0807, ['Ed25519+UNDEF', 3]], [0x0808, ['Ed448+UNDEF', 3]],
  [0x081a, ['ECDSA+SHA256', 1]], [0x081b, ['ECDSA+SHA384', 1]], [0x081c, ['ECDSA+SHA512', 1]],
  [0x0804, ['RSA-PSS+SHA256', 3]], [0x0805, ['RSA-PSS+SHA384', 3]], [0x0806, ['RSA-PSS+SHA512', 3]],
  [0x0809, ['RSA-PSS+SHA256', 3]], [0x080a, ['RSA-PSS+SHA384', 3]], [0x080b, ['RSA-PSS+SHA512', 3]],
  [0x0401, ['RSA+SHA256', 3]], [0x0501, ['RSA+SHA384', 3]], [0x0601, ['RSA+SHA512', 3]],
  [0x0303, ['ECDSA+SHA224', 3]], [0x0301, ['RSA+SHA224', 3]],
  [0x0302, ['DSA+SHA224', 2]], [0x0402, ['DSA+SHA256', 2]], [0x0502, ['DSA+SHA384', 2]], [0x0602, ['DSA+SHA512', 2]],
]);

function sharedSigalgs(codes, tls13) {
  const out = [];
  for (const code of codes) {
    const e = kSigalgs.get(code);
    if (e && (e[1] & (tls13 ? 1 : 2))) out.push(e[0]);
  }
  return out;
}

// ALPN's wire format (length-prefixed names) as a list.
function alpnList(buf) {
  const out = [];
  for (let i = 0; i < buf.length;) {
    const n = buf[i];
    out.push(Buffer.from(buf.subarray(i + 1, i + 1 + n)).toString('latin1'));
    i += 1 + n;
  }
  return out;
}

// ── The verdict on the peer's certificates, as OpenSSL's verify gives it ──

const kBadExpired = 0x01, kBadRevoked = 0x02, kBadNotTrusted = 0x08, kBadFuture = 0x200;
const verifyWords = {
  UNABLE_TO_GET_ISSUER_CERT: 'unable to get issuer certificate',
  DEPTH_ZERO_SELF_SIGNED_CERT: 'self-signed certificate',
  SELF_SIGNED_CERT_IN_CHAIN: 'self-signed certificate in certificate chain',
  UNABLE_TO_GET_ISSUER_CERT_LOCALLY: 'unable to get local issuer certificate',
  UNABLE_TO_VERIFY_LEAF_SIGNATURE: 'unable to verify the first certificate',
  CERT_HAS_EXPIRED: 'certificate has expired',
  CERT_NOT_YET_VALID: 'certificate is not yet valid',
  CERT_REVOKED: 'certificate revoked',
};

function selfSigned(der) {
  try {
    const p = certs.parse(der);
    return certs.sameBytes(p.subjectDer, p.issuerDer);
  } catch {
    return false;
  }
}

// The chain could not be taken to a trusted root: OpenSSL's words for why,
// from the top of what could be built.
function untrusted(depth, der) {
  if (selfSigned(der)) return depth === 0 ? 'DEPTH_ZERO_SELF_SIGNED_CERT' : 'SELF_SIGNED_CERT_IN_CHAIN';
  return depth === 0 ? 'UNABLE_TO_VERIFY_LEAF_SIGNATURE' : 'UNABLE_TO_GET_ISSUER_CERT_LOCALLY';
}

// The last error OpenSSL's verify would report (Node's VerifyCallback lets
// it go on, so the last one is what SSL_get_verify_result says): the chain
// and its trust first, then revocation, then each certificate's dates.
function verifyCode(verified) {
  let code = null;
  const top = verified[0];   // root first
  if (top[1] & kBadNotTrusted) code = untrusted(top[0], top[2]);
  for (const [, flags] of verified) if (flags & kBadRevoked) code = 'CERT_REVOKED';
  for (const [, flags] of verified) {
    if (flags & kBadFuture) code = 'CERT_NOT_YET_VALID';
    if (flags & kBadExpired) code = 'CERT_HAS_EXPIRED';
  }
  return code;
}

// ── TLSWrap: the stream handle a TLSSocket reads and writes ──

const kHandshakeDone = 1, kEof = 2, kNewSession = 3, kError = -1;

function bytesOf(chunk, encoding) {
  if (typeof chunk === 'string') return Buffer.from(chunk, encoding);
  return new Uint8Array(chunk.buffer, chunk.byteOffset, chunk.byteLength);
}

function concatBytes(chunks, length) {
  if (chunks.length === 1) return chunks[0];
  const out = new Uint8Array(length);
  let off = 0;
  for (const c of chunks) {
    out.set(c, off);
    off += c.length;
  }
  return out;
}

class TLSWrap {
  constructor(stream, context, isServer, hasActiveWrite) {
    if (!(context instanceof SecureContext)) throw new TypeError('Must give a SecureContext');
    this._stream = stream;          // the underlying stream: TCP, JSStream, ...
    this._context = context;
    this._server = !!isServer;
    this._conn = nx.tlsConn(context._native, this._server);
    this.onread = null;
    this.reading = false;
    this.bytesRead = 0;
    this.bytesWritten = 0;
    this._userBuf = null;
    this._destroyed = false;        // ssl_ == nullptr
    this._setupDone = false;
    this._setupError = null;
    this._started = false;
    this._established = false;
    this._eof = false;
    this._shutdown = false;
    this._cycleDepth = 0;
    this._writeSize = 0;            // the encrypted bytes being written now
    this._currentWrite = null;
    this._currentEmptyWrite = null;
    this._writeCallbackScheduled = false;
    this._pendingCleartext = null;
    this._inDoWrite = false;
    this._activeWriteByPrev = !!hasActiveWrite;
    this._requestCert = false;
    this._rejectUnauthorized = false;
    this._servername = null;        // a client's SNI
    this._alpn = null;              // the protocols this side offers (client) or takes (server)
    this._alpnCb = false;
    this._certCb = false;
    this._sessionCallbacks = false;
    this._awaitingNewSession = false;
    this._session = null;           // a client's session to resume
    this._lastSession = null;
    this._sniContext = null;        // what certCbDone or setKeyCert chose
    this._helloState = this._server ? 'parse' : 'done';
    this._helloBuf = [];
    this._hello = null;
    this._firstBytes = '';
    this._handshakeStarted = false;
    this.sni_context = undefined;
    // TLSWrap is the stream's listener now: its reads come here.
    stream.onread = (arrayBuffer) => {
      const nread = streamBaseState[kReadBytesOrError];
      const off = streamBaseState[kArrayBufferOffset];
      if (!this._destroyed) fromLoop(() => this._onStreamRead(nread, arrayBuffer, off));
    };
  }

  get isStreamBase() { return true; }
  getAsyncId() { return typeof this._stream.getAsyncId === 'function' ? this._stream.getAsyncId() : -1; }
  getProviderType() { return 64; }   // TLSWRAP, in async_wrap's Providers
  get fd() { return this._stream.fd; }
  get writeQueueSize() { return this._destroyed ? 0 : this._conn.pendingOut(); }
  useUserBuffer(buf) { this._userBuf = buf; }

  // ── set up before the handshake ──

  setVerifyMode(requestCert, rejectUnauthorized) {
    this._requestCert = !!requestCert;
    this._rejectUnauthorized = !!rejectUnauthorized;
  }
  setServername(name) {
    if (this._server) throw new Error('setServername on a server');
    this._servername = String(name);
  }
  getServername() {
    if (this._server) return (this._hello && this._hello.servername) || false;
    return this._servername || false;
  }
  setSession(session) {
    if (session === undefined) {
      const err = new TypeError('Session argument is mandatory');
      err.code = 'ERR_MISSING_ARGS';
      throw err;
    }
    this._session = new Uint8Array(bytesOf(session));
  }
  setALPNProtocols(buf) {
    if (!buf || typeof buf.byteLength !== 'number') throw new TypeError('Must give a Buffer as first argument');
    this._alpn = alpnList(bytesOf(buf));
  }
  enableSessionCallbacks() { this._sessionCallbacks = true; }
  enableCertCb() { this._certCb = true; }
  enableALPNCb() { this._alpnCb = true; }
  enableKeylogCallback() {}
  enableTrace() {}
  enablePskCallback() { throw unavailable('TLS-PSK'); }
  setPskIdentityHint() { throw unavailable('TLS-PSK'); }
  requestOCSP() {}
  setOCSPResponse() {}
  setMaxSendFragment() { return 1; }
  setKeyCert(context) {
    if (!(context instanceof SecureContext)) throw new TypeError('Must give a SecureContext as first argument');
    if (this._server) this._sniContext = context;
  }
  newSessionDone() {
    this._awaitingNewSession = false;
    this._cycle();
  }
  loadSession() {}
  writesIssuedByPrevListenerDone() {
    this._activeWriteByPrev = false;
    this._encOut();
  }

  // The connection, as the script asked for it.
  _setup() {
    if (this._setupDone) return this._setupError === null;
    this._setupDone = true;
    const ctx = this._context;
    // An SNI context brings its certificate, key and trusted CAs (Node's
    // UseSNIContext and SetCACerts); the rest stays the server's.
    const sni = this._sniContext;
    const [minVersion, maxVersion] = ctx._versions();
    let verify;
    if (this._server) verify = this._requestCert ? (this._rejectUnauthorized ? 2 : 1) : 0;
    else verify = 1;
    const r = this._conn.setup({
      verify,
      servername: this._server ? undefined : (this._servername || undefined),
      alpn: this._alpn || undefined,
      suites: ctx._suiteIds(),
      groups: ctx._groups,
      minVersion,
      maxVersion,
      serverPreference: (ctx._options & constants.SSL_OP_CIPHER_SERVER_PREFERENCE) !== 0,
      session: this._session || undefined,
      sniContext: sni ? sni._native : undefined,
      caList: (sni || ctx)._ownCA,
      tickets: (ctx._options & SSL_OP_NO_TICKET) ? 0 : 2,
    });
    if (r !== 0) {
      const words = nx.tlsStrerror(r).replace(/^SSL - /, '').replace(/\.$/, '').toLowerCase() || 'internal error';
      this._setupError = sslError(words, 0x0A000044, 'SSL_new', `${kSsl}/ssl_lib.c:1`);
      return false;
    }
    return true;
  }

  // ── the handshake ──

  start() {
    if (this._started || this._server) return;
    this._started = true;
    this._clearOut();
    this._encOut();
  }

  _helloDone() { return this._helloState === 'done'; }

  // A server's ClientHello, before the TLS library has it: the session
  // callbacks (Node's hello parser), the name pinned, the certificate
  // callback (SNICallback, OCSP), the ALPN callback, each waiting for the
  // script's answer when it is one that waits.
  _parseHello() {
    const buf = this._helloBuf.length === 1 ? this._helloBuf[0] : Buffer.concat(this._helloBuf);
    this._helloBuf = [buf];
    if (!this._firstBytes) this._firstBytes = Buffer.from(buf.subarray(0, 16)).toString('latin1');
    const hello = parseClientHello(buf);
    if (hello === null && buf.length < 65536) return;
    this._hello = hello || null;
    this._handshakeStart();
    this._helloState = 'session';
    this._helloStep();
  }

  _helloStep() {
    if (this._destroyed) return;
    const hello = this._hello;
    if (this._helloState === 'session') {
      if (this._sessionCallbacks && hello && typeof this.onclienthello === 'function') {
        this._helloState = 'session-wait';
        mc(this.onclienthello, this, { sessionId: hello.sessionId, servername: hello.servername, tlsTicket: hello.ticket });
        return;
      }
      this._helloState = 'pin';
    }
    if (this._helloState === 'pin') {
      if (hello && hello.badName) {
        this._helloState = 'failed';
        mc(this.onerror, this, sslError('callback failed', 0x0A000234, 'tls_early_post_process_client_hello',
                                        `${kStatemSrvr}:1858`));
        return;
      }
      if (hello && hello.servername) {
        const o = owner(this);
        if (o) o.servername = hello.servername;
      }
      this._helloState = 'cert';
    }
    if (this._helloState === 'cert') {
      if (this._certCb && typeof this.oncertcb === 'function') {
        this._helloState = 'cert-wait';
        mc(this.oncertcb, this, { servername: (hello && hello.servername) || '', OCSPRequest: !!(hello && hello.ocsp) });
        return;
      }
      this._helloState = 'alpn';
    }
    if (this._helloState === 'alpn') {
      if (this._alpnCb && hello && hello.alpn && typeof this.ALPNCallback === 'function') {
        const offered = hello.alpn;
        const at = mc(this.ALPNCallback, this, offered);
        if (this._destroyed) return;
        if (typeof at === 'number') {
          this._alpn = [Buffer.from(offered.subarray(at + 1, at + 1 + offered[at])).toString('latin1')];
        } else {
          // No choice: a name this client did not offer, so the handshake
          // ends in no_application_protocol, as Node's callback answering fatal.
          const names = alpnList(offered);
          let none = '-';
          while (names.includes(none)) none += '-';
          this._alpn = [none];
        }
      }
      this._helloState = 'done';
    }
    const buf = this._helloBuf.length === 1 ? this._helloBuf[0] : Buffer.concat(this._helloBuf);
    this._helloBuf = [];
    if (!this._setup()) return this._fail(this._setupError);
    if (buf.length) this._conn.feed(buf);
    this._cycle();
  }

  // endParser(): the session callbacks are done.
  endParser() {
    if (this._helloState !== 'session-wait') return;
    this._helloState = 'pin';
    this._helloStep();
  }

  // certCbDone(): the certificate callback is done; sni_context is its choice.
  certCbDone() {
    if (this._helloState !== 'cert-wait') return;
    const ctx = this.sni_context;
    if (ctx instanceof SecureContext) {
      this._sniContext = ctx;
    } else if (ctx !== null && typeof ctx === 'object') {
      mc(this.onerror, this, new TypeError('Invalid SNI context'));
      return;
    }
    this._helloState = 'alpn';
    this._helloStep();
  }

  _handshakeStart() {
    if (this._handshakeStarted) return;
    this._handshakeStarted = true;
    mc(this.onhandshakestart, this, Date.now());
  }

  _onHandshakeDone() {
    this._established = true;
    if (!this._server && this._conn.info().protocol === 'TLSv1.2') this._onNewSessionClient();
    if (this._destroyed) return;
    mc(this.onhandshakedone, this);
  }

  // A server's TLS 1.3 tickets, each a session for 'newSession'; what is to
  // go out waits for the script's answer, as with Node's.
  _onNewSessionsServer() {
    const list = this._conn.takeSessions();
    // OpenSSL makes no new session of a resumed one.
    if (!list || !this._sessionCallbacks || this._conn.info().resumed) return;
    for (const [id, data] of list) {
      if (this._destroyed) return;
      this._awaitingNewSession = true;
      mc(this.onnewsession, this, Buffer.from(id.buffer, id.byteOffset, id.length),
         Buffer.from(data.buffer, data.byteOffset, data.length));
    }
  }

  _onNewSessionClient() {
    const s = this._conn.session();
    if (!s) return;
    this._lastSession = Buffer.from(s.buffer, s.byteOffset, s.length);
    if (this._sessionCallbacks) mc(this.onnewsession, this, Buffer.alloc(0), this._lastSession);
  }

  _fail(err) {
    if (!this._destroyed && this._conn.pendingOut() !== 0) this._encOut();
    mc(this.onerror, this, err);
  }

  // ── TLSWrap's cycle ──

  _cycle() {
    if (++this._cycleDepth > 1) return;
    for (; this._cycleDepth > 0; this._cycleDepth--) {
      this._clearIn();
      this._clearOut();
      this._encOut();
    }
  }

  _clearOut() {
    if (!this._helloDone() || this._eof || this._destroyed) return;
    if (!this._setup()) return this._fail(this._setupError);
    for (;;) {
      const r = this._conn.read();
      if (this._server && this._established) {
        this._onNewSessionsServer();
        if (this._destroyed) return;
      }
      if (typeof r === 'object' && r !== null) {
        this._emitRead(r.length, r);
        if (this._destroyed) return;
        continue;
      }
      if (r === kHandshakeDone) {
        this._onHandshakeDone();
        if (this._destroyed) return;
        continue;
      }
      if (r === kNewSession) {
        if (!this._server) this._onNewSessionClient();
        if (this._destroyed) return;
        continue;
      }
      if (r === kEof) {
        if (!this._eof) {
          this._eof = true;
          this._emitRead(UV_EOF);
        }
        return;
      }
      if (r === kError) {
        const err = connError(this._conn, this._server, this._firstBytes);
        // An alert waiting to go out goes before the socket is destroyed.
        if (this._conn.pendingOut() !== 0) this._encOut();
        mc(this.onerror, this, err);
      }
      return;
    }
  }

  _clearIn() {
    if (!this._helloDone() || this._destroyed) return;
    const data = this._pendingCleartext;
    if (!data || data.length === 0) return;
    this._pendingCleartext = null;
    const written = this._conn.write(data);
    if (written === kError) {
      // A write that cannot be done: its callback gets the error.
      this._writeCallbackScheduled = true;
      this._invokeQueued(UV_EPROTO, connError(this._conn, this._server).message);
      return;
    }
    if (written < 0) this._pendingCleartext = data;   // the handshake is not over yet
    else if (written < data.length) this._pendingCleartext = data.subarray(written);
  }

  _encOut() {
    if (!this._helloDone() || this._awaitingNewSession) return;
    if (this._writeSize !== 0) return;
    if (this._activeWriteByPrev) return;
    if (this._destroyed) return;
    if (this._established && this._currentWrite) this._writeCallbackScheduled = true;
    if (this._conn.pendingOut() === 0) {
      if (!this._pendingCleartext || this._pendingCleartext.length === 0) {
        if (!this._inDoWrite) this._invokeQueued(0);
        else later(() => this._invokeQueued(0));
      }
      return;
    }
    const out = this._conn.takeOut();
    this._writeSize = out.length;
    const req = new WriteWrap();
    req.handle = this._stream;
    req.oncomplete = (status) => fromLoop(() => this._onStreamAfterWrite(status));
    const err = this._stream.writeBuffer(req, Buffer.from(out.buffer, out.byteOffset, out.length));
    if (err !== 0) {
      this._invokeQueued(err);
      return;
    }
    // Done at once: TLS cannot take that, so it is made to look later.
    if (!streamBaseState[kLastWriteWasAsync]) later(() => this._onStreamAfterWrite(0));
  }

  _onStreamAfterWrite(status) {
    if (this._currentEmptyWrite) {
      const w = this._currentEmptyWrite;
      this._currentEmptyWrite = null;
      this._writeDone(w, status);
      return;
    }
    if (this._destroyed) {
      this._writeSize = 0;
      return;
    }
    if (status) {
      if (this._shutdown) return;
      this._invokeQueued(status);
      return;
    }
    this._clearIn();
    this._writeSize = 0;
    this._encOut();
  }

  _invokeQueued(status, errorText) {
    if (!this._writeCallbackScheduled) return;
    if (this._currentWrite) {
      const w = this._currentWrite;
      this._currentWrite = null;
      this._writeDone(w, status, errorText);
    }
  }

  _writeDone(req, status, errorText) {
    if (errorText) req.error = errorText;
    mc(req.oncomplete, req, status, this, errorText);
  }

  // ── what the underlying stream read ──

  _onStreamRead(nread, arrayBuffer, offset) {
    if (this._eof) return;   // nothing after close_notify
    if (nread < 0) {
      this._clearOut();      // what is still here first
      if (nread === UV_EOF) this._eof = true;
      this._emitRead(nread);
      return;
    }
    if (nread === 0) return;
    this._receive(new Uint8Array(arrayBuffer, offset, nread).slice());
  }

  _receive(bytes) {
    if (this._helloState === 'parse') {
      this._helloBuf.push(bytes);
      this._parseHello();
      return;
    }
    if (!this._helloDone()) {
      this._helloBuf.push(bytes);
      return;
    }
    if (!this._firstBytes) this._firstBytes = Buffer.from(bytes.subarray(0, 16)).toString('latin1');
    if (!this._setup()) return this._fail(this._setupError);
    this._conn.feed(bytes);
    this._cycle();
  }

  // receive(buffer): bytes from JS, as if the stream had read them.
  receive(buf) {
    if (this._destroyed || this._eof) return;
    this._receive(new Uint8Array(buf.buffer, buf.byteOffset, buf.byteLength).slice());
  }

  // The clear text, to the TLSSocket's onread.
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
    if (this._eof) return 0;
    return this._stream.readStart();
  }
  readStop() { return this._stream.readStop(); }

  // ── writes, all through DoWrite ──

  _write(req, chunks) {
    let total = 0;
    for (const c of chunks) total += c.length;
    const r = this._doWrite(req, chunks, total);
    streamBaseState[kBytesWritten] = total;
    streamBaseState[kLastWriteWasAsync] = 1;
    if (r === 0) this.bytesWritten += total;
    return r;
  }

  _doWrite(req, chunks, length) {
    if (this._destroyed) {
      req.error = 'Write after DestroySSL';
      return UV_EPROTO;
    }
    if (length === 0) {
      // Nothing to encrypt, but a write on the stream all the same, for what
      // it sets going (Node's empty write).
      this._clearOut();
      if (this._destroyed || this._conn.pendingOut() === 0) {
        this._currentEmptyWrite = req;
        const w = new WriteWrap();
        w.handle = this._stream;
        w.oncomplete = (status) => fromLoop(() => this._onStreamAfterWrite(status));
        const err = this._stream.writeBuffer(w, Buffer.alloc(0));
        if (err !== 0 || !streamBaseState[kLastWriteWasAsync]) later(() => this._onStreamAfterWrite(0));
        return 0;
      }
    }
    this._currentWrite = req;
    if (length === 0) {
      this._encOut();
      return 0;
    }
    if (!this._setup()) {
      this._currentWrite = null;
      return UV_EPROTO;
    }
    const data = concatBytes(chunks, length);
    const written = this._conn.write(data);
    if (written === kError) {
      this._currentWrite = null;
      return UV_EPROTO;
    }
    // Before the handshake is over: kept for ClearIn.
    if (written < 0) this._pendingCleartext = data.slice();
    else if (written < data.length) this._pendingCleartext = data.slice(written);
    this._inDoWrite = true;
    this._encOut();
    this._inDoWrite = false;
    return 0;
  }

  writeBuffer(req, data) { return this._write(req, [bytesOf(data)]); }
  writeUtf8String(req, s) { return this._write(req, [bytesOf(s, 'utf8')]); }
  writeLatin1String(req, s) { return this._write(req, [bytesOf(s, 'latin1')]); }
  writeAsciiString(req, s) { return this._write(req, [bytesOf(s, 'ascii')]); }
  writeUcs2String(req, s) { return this._write(req, [bytesOf(s, 'utf16le')]); }
  writev(req, chunks, allBuffers) {
    const parts = [];
    if (allBuffers) {
      for (let i = 0; i < chunks.length; i++) parts.push(bytesOf(chunks[i]));
    } else {
      for (let i = 0; i < chunks.length; i += 2) parts.push(bytesOf(chunks[i], chunks[i + 1]));
    }
    return this._write(req, parts);
  }

  // shutdown(req): close_notify, then the stream's own shutdown.
  shutdown(req) {
    if (!this._destroyed && this._setupDone && this._setupError === null) this._conn.shutdown();
    this._shutdown = true;
    this._encOut();
    return this._stream.shutdown(req);
  }

  destroySSL() {
    if (this._destroyed) return;
    this._writeCallbackScheduled = true;
    this._invokeQueued(UV_ECANCELED, 'Canceled because of SSL destruction');
    this._destroyed = true;
    this._conn.destroy();
  }

  // ── what the connection is ──

  verifyError() {
    if (this._destroyed || !this._established) return null;
    let code = null;
    const verified = this._conn.verified();
    if (verified.length) {
      code = verifyCode(verified);
    } else {
      const peer = this._conn.peerChain();
      const info = this._conn.info();
      if (!peer.length) {
        // Node's answer when there is no certificate, unless a TLS 1.3
        // session was resumed.
        if (!(info.resumed && info.protocol === 'TLSv1.3')) code = 'UNABLE_TO_GET_ISSUER_CERT';
      } else if (info.verifyResult & kBadNotTrusted) {
        // Nothing to check against (no CAs), or a resumed session's verdict.
        code = untrusted(peer.length - 1, peer[peer.length - 1]);
      } else if (info.verifyResult & kBadExpired) {
        code = 'CERT_HAS_EXPIRED';
      }
    }
    if (!code) return null;
    const err = new Error(verifyWords[code] || code);
    err.code = code;
    return err;
  }

  // The chain as it was checked (the trusted root last), else as it came.
  _chain() {
    const verified = this._conn.verified();
    if (verified.length) return verified.slice().reverse().map((v) => v[2]);
    return this._conn.peerChain();
  }

  getPeerCertificate(detailed) {
    if (this._destroyed) return null;
    const chain = this._chain();
    if (!chain.length) return null;
    return certs.chainToLegacy(chain, !!detailed, findRoot);
  }
  getCertificate() {
    if (this._destroyed) return null;
    const ctx = this._sniContext && this._sniContext._hasCert ? this._sniContext : this._context;
    const der = ctx._native.getCertificate();
    return der ? certs.chainToLegacy([der], false, findRoot) : null;
  }
  // X509Certificate handles: the peer's with its chain behind it (each
  // one's issuer the next), and ours.
  getPeerX509Certificate() {
    if (this._destroyed) return undefined;
    const chain = this._chain();
    if (!chain.length) return undefined;
    const { parseX509 } = require('internal/crypto_binding');
    const handles = chain.map((der) => parseX509(der));
    for (let i = 0; i + 1 < handles.length; i++) handles[i]._issuer = handles[i + 1];
    return handles[0];
  }
  getX509Certificate() {
    if (this._destroyed) return undefined;
    const ctx = this._sniContext && this._sniContext._hasCert ? this._sniContext : this._context;
    const der = ctx._native.getCertificate();
    return der ? require('internal/crypto_binding').parseX509(der) : undefined;
  }

  getProtocol() {
    if (this._destroyed || !this._established) return null;
    return this._conn.info().protocol || 'unknown';
  }
  getCipher() {
    if (this._destroyed || !this._established) return undefined;
    return cipherInfo(this._conn.info().cipher);
  }
  getEphemeralKeyInfo() {
    if (this._server) return null;
    if (this._destroyed || !this._established) return {};
    const g = this._conn.info().group;
    if (!groupNames[g]) return {};
    return { type: 'ECDH', name: groupNames[g], size: groupBits[g] };
  }
  getALPNNegotiatedProtocol() {
    if (this._destroyed || !this._established) return false;
    return this._conn.info().alpn || false;
  }
  getSession() {
    if (this._destroyed) return undefined;
    if (this._lastSession === null && this._established && !this._server) {
      const s = this._conn.session();
      if (s) this._lastSession = Buffer.from(s.buffer, s.byteOffset, s.length);
    }
    return this._lastSession || undefined;
  }
  isSessionReused() { return !this._destroyed && this._established && this._conn.info().resumed; }
  getTLSTicket() { return undefined; }
  getFinished() { return this._finished(false); }
  getPeerFinished() { return this._finished(true); }
  _finished(peer) {
    if (this._destroyed) return undefined;
    const f = this._conn.finished(peer);
    return f ? Buffer.from(f.buffer, f.byteOffset, f.length) : undefined;
  }
  getSharedSigalgs() {
    if (this._destroyed || !this._server || !this._established || !this._hello) return [];
    const info = this._conn.info();
    if (info.resumed) return [];
    return sharedSigalgs(this._hello.sigalgs, info.protocol === 'TLSv1.3');
  }
  exportKeyingMaterial(length, label, context) {
    const r = this._conn.exportKeyingMaterial(length, label, context);
    if (typeof r === 'number') throw cryptoError('0A000044', 'SSL routines', 'internal error', undefined, 'SSL');
    return Buffer.from(r.buffer, r.byteOffset, r.length);
  }
  renegotiate() {
    throw cryptoError('0A00010A', 'SSL routines', 'wrong ssl version', undefined, 'SSL');
  }
}

// tls_wrap.wrap(handle, context, isServer, hasActiveWrite)
function wrap(handle, context, isServer, hasActiveWrite) {
  return new TLSWrap(handle, context, isServer, hasActiveWrite);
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
