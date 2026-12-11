// Keys for the crypto binding (internal_crypto_binding.js): Node's
// KeyObjectHandle (src/crypto/crypto_keys.cc) and the key parsing and
// writing it does with OpenSSL, here in JS over Mbed TLS's RSA and EC keys
// (nx.pkParse and the rest, src/core/nxsh_crypto.cpp). X25519 and X448 are
// raw bytes with nx.ecMul for their arithmetic; DSA and DH keys are their
// numbers.
'use strict';

const nx = internal.nx;
const { Buffer } = require('buffer');
const der = require('internal/crypto_der');

const kKeyTypeSecret = 0;
const kKeyTypePublic = 1;
const kKeyTypePrivate = 2;
const kKeyFormatDER = 0;
const kKeyFormatPEM = 1;
const kKeyFormatJWK = 2;
const kKeyEncodingPKCS1 = 0;
const kKeyEncodingPKCS8 = 1;
const kKeyEncodingSPKI = 2;
const kKeyEncodingSEC1 = 3;

// ── Errors, as Node throws them ──

function codeError(Ctor, message, code) {
  const e = new Ctor(message);
  if (code !== undefined) e.code = code;
  return e;
}

// An OpenSSL error: error:<hex>:<library>::<reason>, with its code.
function osslError(hex, library, reason, code, stack) {
  const e = new Error(`error:${hex}:${library}::${reason}`);
  if (stack) e.opensslErrorStack = stack;
  e.library = library;
  e.reason = reason;
  if (code) e.code = code;
  return e;
}

const errUnsupported = () => osslError('1E08010C', 'DECODER routines', 'unsupported', 'ERR_OSSL_UNSUPPORTED',
                                       ['error:1E08010C:DECODER routines::unsupported']);
// OpenSSL's error stacks, as Node gives them (opensslErrorStack).
const eCancelled = 'error:07880109:common libcrypto routines::interrupted or cancelled';
const eBadDecrypt = 'error:1C800064:Provider routines::bad decrypt';
const eFieldMissing = 'error:06800079:asn1 encoding routines::field missing';
// No passphrase: for PKCS#8 (through the provider) or a traditional PEM.
const errNoPassphrase = (pkcs8 = true) => osslError('07880109', 'common libcrypto routines', 'interrupted or cancelled',
                                                    'ERR_OSSL_CRYPTO_INTERRUPTED_OR_CANCELLED',
                                                    ['error:04800068:PEM routines::bad password read', eCancelled,
                                                     ...(pkcs8 ? ['error:1C80009F:Provider routines::unable to get passphrase',
                                                       eCancelled] : []), eCancelled]);
const errBadDecrypt = () => osslError('1C800064', 'Provider routines', 'bad decrypt', 'ERR_OSSL_BAD_DECRYPT',
                                      ['error:11800074:PKCS12 routines::pkcs12 cipherfinal error', eBadDecrypt,
                                       'error:11800074:PKCS12 routines::pkcs12 cipherfinal error', eBadDecrypt]);
// A DER key of a type (PKCS#1, SEC1) that does not read.
const errUnsupportedDer = () => osslError('1E08010C', 'DECODER routines', 'unsupported', 'ERR_OSSL_UNSUPPORTED',
                                          [eFieldMissing, eFieldMissing, 'error:1E08010C:DECODER routines::unsupported']);
const errFieldMissing = () => osslError('06800079', 'asn1 encoding routines', 'field missing',
                                        'ERR_OSSL_ASN1_FIELD_MISSING',
                                        [eFieldMissing]);
function errReadKey() {
  const e = new Error('Failed to read asymmetric key');
  e.opensslErrorStack = ['error:0688010A:asn1 encoding routines::nested asn1 error',
                         'error:0688010A:asn1 encoding routines::nested asn1 error',
                         'error:068000A8:asn1 encoding routines::wrong tag'];
  return e;
}

// ── Names and numbers ──

const OID = {
  rsaEncryption: '1.2.840.113549.1.1.1',
  rsassaPss: '1.2.840.113549.1.1.10',
  mgf1: '1.2.840.113549.1.1.8',
  ecPublicKey: '1.2.840.10045.2.1',
  dsa: '1.2.840.10040.4.1',
  dhKeyAgreement: '1.2.840.113549.1.3.1',
  x25519: '1.3.101.110',
  x448: '1.3.101.111',
  ed25519: '1.3.101.112',
  ed448: '1.3.101.113',
  pbes2: '1.2.840.113549.1.5.13',
  pbkdf2: '1.2.840.113549.1.5.12',
};

// OpenSSL's names, the JWK one, Mbed TLS's group id, the OID, the bits.
const curves = [
  { name: 'prime192v1', nist: 'P-192', id: 1, oid: '1.2.840.10045.3.1.1', bits: 192 },
  { name: 'secp224r1', nist: 'P-224', id: 2, oid: '1.3.132.0.33', bits: 224 },
  { name: 'prime256v1', nist: 'P-256', jwk: 'P-256', id: 3, oid: '1.2.840.10045.3.1.7', bits: 256 },
  { name: 'secp384r1', nist: 'P-384', jwk: 'P-384', id: 4, oid: '1.3.132.0.34', bits: 384 },
  { name: 'secp521r1', nist: 'P-521', jwk: 'P-521', id: 5, oid: '1.3.132.0.35', bits: 521 },
  { name: 'brainpoolP256r1', id: 6, oid: '1.3.36.3.3.2.8.1.1.7', bits: 256 },
  { name: 'brainpoolP384r1', id: 7, oid: '1.3.36.3.3.2.8.1.1.11', bits: 384 },
  { name: 'brainpoolP512r1', id: 8, oid: '1.3.36.3.3.2.8.1.1.13', bits: 512 },
  { name: 'secp192k1', id: 10, oid: '1.3.132.0.31', bits: 192 },
  { name: 'secp224k1', id: 11, oid: '1.3.132.0.32', bits: 225, fieldBytes: 28 },
  { name: 'secp256k1', jwk: 'secp256k1', id: 12, oid: '1.3.132.0.10', bits: 256 },
  // The rest of OpenSSL's, in JavaScript (ids from 100).
  ...require('internal/crypto_ecjs').curves,
];
// An EC key from its numbers, on any of the curves.
const pkEc = (id, d, point) => (id >= 100 ? require('internal/crypto_ecjs').pkEc(id, d, point) : nx.pkEc(id, d, point));
// The bytes of a coordinate (and of an ECDH secret).
const fieldBytes = (c) => c.fieldBytes || Math.ceil(c.bits / 8);
const X25519_ID = 9;
const X448_ID = 13;

// A curve by OpenSSL's short name (OBJ_sn2nid), or also its NIST name
// (EC_curve_nist2nid first) as key generation and JWK take it.
function curveByName(name, nist = false) {
  for (const c of curves) {
    if (c.name === name || (nist && c.nist === name)) return c;
  }
  return undefined;
}
const curveById = (id) => curves.find((c) => c.id === id);
const curveByOid = (oid) => curves.find((c) => c.oid === oid);

const hashOids = {
  'sha1': '1.3.14.3.2.26',
  'sha224': '2.16.840.1.101.3.4.2.4',
  'sha256': '2.16.840.1.101.3.4.2.1',
  'sha384': '2.16.840.1.101.3.4.2.2',
  'sha512': '2.16.840.1.101.3.4.2.3',
  'sha512-224': '2.16.840.1.101.3.4.2.5',
  'sha512-256': '2.16.840.1.101.3.4.2.6',
  'md5': '1.2.840.113549.2.5',
  'sha3-224': '2.16.840.1.101.3.4.2.7',
  'sha3-256': '2.16.840.1.101.3.4.2.8',
  'sha3-384': '2.16.840.1.101.3.4.2.9',
  'sha3-512': '2.16.840.1.101.3.4.2.10',
};
const hashByOid = (oid) => Object.keys(hashOids).find((k) => hashOids[k] === oid);

// ── Bytes ──

function bytes(v, enc) {
  if (typeof v === 'string') return Buffer.from(v, enc || 'utf8');
  if (v instanceof ArrayBuffer || (typeof SharedArrayBuffer !== 'undefined' && v instanceof SharedArrayBuffer))
    return Buffer.from(v);
  if (ArrayBuffer.isView(v)) return Buffer.from(v.buffer, v.byteOffset, v.byteLength);
  return Buffer.alloc(0);
}

const abOf = (b) => {
  const out = new ArrayBuffer(b.length);
  new Uint8Array(out).set(b);
  return out;
};

function bnBytes(b, len) {
  let v = Buffer.from(b);
  let i = 0;
  while (i < v.length - 1 && v[i] === 0) i++;
  v = v.subarray(i);
  if (len !== undefined && v.length < len) v = Buffer.concat([Buffer.alloc(len - v.length), v]);
  return v;
}

const b64u = (b) => Buffer.from(b).toString('base64url');
const unb64u = (s) => Buffer.from(String(s), 'base64');

// ── Key data ──

// What a KeyObjectHandle holds; shared, never changed.
class KeyData {
  constructor(type, kind) {
    this.type = type;     // kKeyType*
    this.kind = kind;     // 'secret', 'rsa', 'rsa-pss', 'ec', 'x25519', 'x448', 'ed25519', 'ed448', 'dsa', 'dh'
    this.secret = null;   // secret keys: their bytes
    this.pk = null;       // RSA, RSA-PSS and EC: the Mbed TLS key
    this.pss = null;      // RSA-PSS: { hash, mgf1, saltLength } when the key has them
    this.raw = null;      // X25519, X448, Ed25519, Ed448: { pub, priv }
    this.nums = null;     // DSA: { p, q, g, y, x }; DH: { p, g, y, x }
  }
}

function secretData(buf) {
  const d = new KeyData(kKeyTypeSecret, 'secret');
  d.secret = Buffer.from(buf);
  return d;
}

function pkData(type, kind, pk) {
  const d = new KeyData(type, kind);
  d.pk = pk;
  return d;
}

// The public half of a private key's data.
function publicOf(d) {
  if (d.type === kKeyTypePublic) return d;
  const p = new KeyData(kKeyTypePublic, d.kind);
  if (d.pk) p.pk = d.pk.publicKey();
  p.pss = d.pss;
  if (d.raw) p.raw = { pub: d.raw.pub, priv: null };
  if (d.nums) p.nums = { ...d.nums, x: null };
  return p;
}

// ── Reading keys ──

// Mbed TLS keys from DER.
function pkFrom(derBytes, kind) {
  const r = nx.pkParse(derBytes, kind);
  if (typeof r === 'number') return kind === 'any' ? null : require('internal/crypto_ecjs').parse(derBytes, kind);
  return r;
}

// An RSA public key (SPKI) from its numbers.
function rsaSpki(n, e) {
  const pub = der.seq(der.int(n), der.int(e));
  return der.seq(der.seq(der.oidBytes(OID.rsaEncryption), der.nul()), der.bits(pub));
}

// RSASSA-PSS-params: the hash, MGF1's hash and the salt length, each only
// when it is not the default (SHA-1, SHA-1, 20).
function readPssParams(buf, el) {
  if (!el || el.tag === 0x05) return null;
  const out = { hash: 'sha1', mgf1: 'sha1', saltLength: 20 };
  for (const c of der.children(buf, der.expect(el, 0x30))) {
    const inner = der.read(buf, c.start, c.end);
    if (c.tag === 0xa0) {
      out.hash = hashByOid(der.oid(buf, der.children(buf, inner)[0])) || 'unknown';
    } else if (c.tag === 0xa1) {
      const [, params] = der.children(buf, inner);
      out.mgf1 = params ? hashByOid(der.oid(buf, der.children(buf, params)[0])) || 'unknown' : 'sha1';
    } else if (c.tag === 0xa2) {
      out.saltLength = der.small(buf, inner);
    }
  }
  return out;
}

function writePssParams(p) {
  if (!p) return Buffer.alloc(0);
  const alg = (h) => der.seq(der.oidBytes(hashOids[h]), der.nul());
  const parts = [];
  if (p.hash !== 'sha1') parts.push(der.ctx(0, alg(p.hash)));
  if (p.mgf1 !== 'sha1') parts.push(der.ctx(1, der.seq(der.oidBytes(OID.mgf1), alg(p.mgf1))));
  if (p.saltLength !== 20) parts.push(der.ctx(2, der.int(p.saltLength)));
  return der.seq(...parts);
}

// A SubjectPublicKeyInfo: the key, or null when it isn't one we know.
function readSpki(buf) {
  const top = der.whole(buf, 0x30);
  const [alg, key] = der.children(buf, top);
  der.expect(key, 0x03);
  const algParts = der.children(buf, der.expect(alg, 0x30));
  const oid = der.oid(buf, algParts[0]);
  const keyBits = buf.subarray(key.start + 1, key.end);
  switch (oid) {
    case OID.rsaEncryption: {
      const pk = pkFrom(buf, 'public');
      return pk && pkData(kKeyTypePublic, 'rsa', pk);
    }
    case OID.rsassaPss: {
      const [n, e] = der.children(keyBits, der.whole(keyBits, 0x30));
      const pk = pkFrom(rsaSpki(der.uint(keyBits, n), der.uint(keyBits, e)), 'public');
      if (!pk) return null;
      const d = pkData(kKeyTypePublic, 'rsa-pss', pk);
      d.pss = readPssParams(buf, algParts[1]);
      return d;
    }
    case OID.ecPublicKey: {
      const pk = pkFrom(buf, 'public');
      return pk && pkData(kKeyTypePublic, 'ec', pk);
    }
    case OID.x25519: case OID.x448: case OID.ed25519: case OID.ed448: {
      const kind = { [OID.x25519]: 'x25519', [OID.x448]: 'x448', [OID.ed25519]: 'ed25519', [OID.ed448]: 'ed448' }[oid];
      if (keyBits.length !== rawLength(kind, false)) return null;
      const d = new KeyData(kKeyTypePublic, kind);
      d.raw = { pub: Buffer.from(keyBits), priv: null };
      return d;
    }
    case OID.dsa: case OID.dhKeyAgreement: {
      const params = der.children(buf, der.expect(algParts[1], 0x30));
      const y = der.uint(keyBits, der.whole(keyBits, 0x02));
      const d = new KeyData(kKeyTypePublic, oid === OID.dsa ? 'dsa' : 'dh');
      d.nums = oid === OID.dsa ?
        { p: der.uint(buf, params[0]), q: der.uint(buf, params[1]), g: der.uint(buf, params[2]), y, x: null } :
        { p: der.uint(buf, params[0]), g: der.uint(buf, params[1]), y, x: null };
      return d;
    }
  }
  return null;
}

function rawLength(kind, priv) {
  switch (kind) {
    case 'x25519': case 'ed25519': return 32;
    case 'x448': return 56;
    case 'ed448': return 57;
  }
  return 0;
}

// X25519's and X448's public key from the private one.
function montgomeryPublic(kind, priv) {
  const id = kind === 'x25519' ? X25519_ID : X448_ID;
  const r = nx.ecMul(id, priv, null);
  if (typeof r === 'number') return null;
  return montgomeryU(id, Buffer.from(r));
}

// A Montgomery point as Mbed TLS writes it: the u-coordinate, little-endian,
// as X25519 and X448 have it.
function montgomeryU(id, point) {
  return Buffer.from(point);
}

// A PKCS#8 PrivateKeyInfo, unencrypted.
function readPkcs8(buf) {
  const top = der.whole(buf, 0x30);
  const f = der.children(buf, top);
  if (f.length < 3) throw new der.DerError('field missing');
  der.expect(f[0], 0x02);
  const algParts = der.children(buf, der.expect(f[1], 0x30));
  const oid = der.oid(buf, algParts[0]);
  const inner = der.content(buf, der.expect(f[2], 0x04));
  switch (oid) {
    case OID.rsaEncryption: case OID.rsassaPss: {
      const pk = pkFrom(inner, 'private');
      if (!pk) return null;
      const d = pkData(kKeyTypePrivate, oid === OID.rsaEncryption ? 'rsa' : 'rsa-pss', pk);
      if (oid === OID.rsassaPss) d.pss = readPssParams(buf, algParts[1]);
      return d;
    }
    case OID.ecPublicKey: {
      const pk = pkFrom(buf, 'private');
      return pk && pkData(kKeyTypePrivate, 'ec', pk);
    }
    case OID.x25519: case OID.x448: case OID.ed25519: case OID.ed448: {
      const kind = { [OID.x25519]: 'x25519', [OID.x448]: 'x448', [OID.ed25519]: 'ed25519', [OID.ed448]: 'ed448' }[oid];
      asn1trace ??= require('internal/crypto_asn1trace');
      const priv = asn1trace.octets(inner);
      if (!priv || priv.length !== rawLength(kind, true)) return null;
      return rawData(kKeyTypePrivate, kind, priv);
    }
    case OID.dsa: case OID.dhKeyAgreement: {
      const params = der.children(buf, der.expect(algParts[1], 0x30));
      const x = der.uint(inner, der.whole(inner, 0x02));
      const p = der.uint(buf, params[0]);
      const d = new KeyData(kKeyTypePrivate, oid === OID.dsa ? 'dsa' : 'dh');
      if (oid === OID.dsa) {
        const q = der.uint(buf, params[1]), g = der.uint(buf, params[2]);
        d.nums = { p, q, g, x, y: modExp(g, x, p) };
      } else {
        const g = der.uint(buf, params[1]);
        d.nums = { p, g, x, y: modExp(g, x, p) };
      }
      return d;
    }
  }
  return null;
}

function modExp(b, e, m) {
  const r = nx.bnModExp(b, e, m);
  return typeof r === 'number' ? Buffer.alloc(1) : Buffer.from(r);
}

// Raw X25519/X448/Ed25519/Ed448 key data.
function rawData(type, kind, bytesIn) {
  const d = new KeyData(type, kind);
  if (type === kKeyTypePrivate) {
    const priv = Buffer.from(bytesIn);
    let pub = null;
    if (kind === 'x25519' || kind === 'x448') pub = montgomeryPublic(kind, priv);
    else pub = edwardsPublic(kind, priv);
    if (!pub) return null;
    d.raw = { pub, priv };
  } else {
    d.raw = { pub: Buffer.from(bytesIn), priv: null };
  }
  return d;
}

let ed;
function edwardsPublic(kind, priv) {
  ed ??= require('internal/crypto_ed');
  return kind === 'ed25519' ? ed.ed25519Public(priv) : ed.ed448Public(priv);
}

// An EC key's SEC1 private key with its curve written in, as Mbed TLS reads
// it.
function sec1WithParams(inner, curveOid) {
  const f = der.children(inner, der.whole(inner, 0x30));
  if (f.some((c) => c.tag === 0xa0) || !curveOid) return inner;
  const parts = [der.raw(inner, f[0]), der.raw(inner, f[1]), der.ctx(0, der.oidBytes(curveOid))];
  for (let i = 2; i < f.length; i++) parts.push(der.raw(inner, f[i]));
  return der.seq(...parts);
}

// What's in a DER private key of the given encoding.
function readPrivateDer(buf, encType) {
  if (encType === kKeyEncodingPKCS1) {
    const pk = pkFrom(buf, 'private');
    return pk && nx.pkParse && pk.info().type === 'rsa' ? pkData(kKeyTypePrivate, 'rsa', pk) : null;
  }
  if (encType === kKeyEncodingSEC1) {
    const pk = pkFrom(buf, 'private');
    return pk && pk.info().type === 'ec' ? pkData(kKeyTypePrivate, 'ec', pk) : null;
  }
  return readPkcs8(buf);
}

// A DER private key given as PKCS#1 or SEC1: OpenSSL's decoders take any
// key that reads, whatever its type or form.
function readAnyPrivateDer(buf) {
  for (const read of [readPkcs8, (b) => readPrivateDer(b, kKeyEncodingPKCS1), (b) => readPrivateDer(b, kKeyEncodingSEC1),
                      readDsaPrivate]) {
    try {
      const d = read(buf);
      if (d) return d;
    } catch (e) {
      if (!(e instanceof der.DerError)) throw e;
    }
  }
  return null;
}

// Is this a PKCS#1 RSAPrivateKey (a version, then more than two numbers)?
function isRsaPrivateKey(buf) {
  try {
    const f = der.children(buf, der.whole(buf, 0x30));
    return f.length > 2 && f[0].tag === 0x02 && f[0].end - f[0].start === 1 && buf[f[0].start] === 0;
  } catch {
    return false;
  }
}

// ── Password-based encryption ──

// PBES2's ciphers by OID: the cipher, its key length, and its parameters
// (an IV; nothing for ECB; for key wrap, what OpenSSL writes, a stray
// element, with the wrap's default IV used).
const pbeCiphers = {};
const pbeByName = {};
function addPbe(oid, name, key, kind = 'iv') {
  pbeCiphers[oid] = [name, key, kind];
  pbeByName[name] = oid;
}
for (const [bits, at] of [[128, 0], [192, 20], [256, 40]]) {
  const k = bits / 8, a = `aes-${bits}`, n = (bits - 128) / 64;
  const aes = (i) => `2.16.840.1.101.3.4.1.${at + i}`;
  addPbe(aes(1), `${a}-ecb`, k, 'empty');
  addPbe(aes(2), `${a}-cbc`, k);
  addPbe(aes(3), `${a}-ofb`, k);
  addPbe(aes(4), `${a}-cfb`, k);
  addPbe(aes(5), `id-aes${bits}-wrap`, k, 'wrap');
  addPbe(aes(8), `id-aes${bits}-wrap-pad`, k, 'wrap');
  // OpenSSL writes CFB's OID for AES's CFB1 and CFB8, and runs CFB.
  pbeByName[`${a}-cfb1`] = pbeByName[`${a}-cfb8`] = aes(4);
  ['ecb', 'cbc', 'cfb', 'ofb', 'ctr'].forEach((m, i) =>
    addPbe(`1.2.410.200046.1.1.${5 * n + i + 1}`, `aria-${bits}-${m}`, k, m === 'ecb' ? 'empty' : 'iv'));
  addPbe(`1.2.392.200011.61.1.1.1.${n + 2}`, `camellia-${bits}-cbc`, k);
  for (const [m, i] of [['ecb', 1], ['ofb', 3], ['cfb', 4], ['ctr', 9]])
    addPbe(`0.3.4401.5.3.1.9.${at + i}`, `camellia-${bits}-${m}`, k, m === 'ecb' ? 'empty' : 'iv');
}
for (const [m, i] of [['ecb', 1], ['cbc', 2], ['ofb', 3], ['cfb', 4], ['ctr', 7]])
  addPbe(`1.2.156.10197.1.104.${i}`, `sm4-${m}`, 16, m === 'ecb' ? 'empty' : 'iv');
addPbe('1.3.14.3.2.17', 'des-ede', 16, 'empty');
addPbe('1.2.840.113549.3.7', 'des-ede3-cbc', 24);
const prfs = {
  '1.2.840.113549.2.7': 'sha1',
  '1.2.840.113549.2.8': 'sha224',
  '1.2.840.113549.2.9': 'sha256',
  '1.2.840.113549.2.10': 'sha384',
  '1.2.840.113549.2.11': 'sha512',
};

let cipherHelpers;
function ciphers() {
  cipherHelpers ??= require('internal/crypto_binding').cipherHelpers;
  return cipherHelpers;
}

// PKCS#8 decryption (PBES2 with PBKDF2): the PrivateKeyInfo.
function decryptPkcs8(buf, passphrase) {
  const [alg, data] = der.children(buf, der.whole(buf, 0x30));
  const ap = der.children(buf, alg);
  if (der.oid(buf, ap[0]) !== OID.pbes2) throw errUnsupported();
  const [kdf, enc] = der.children(buf, ap[1]);
  const kp = der.children(buf, kdf);
  if (der.oid(buf, kp[0]) !== OID.pbkdf2) throw errUnsupported();
  const kparams = der.children(buf, kp[1]);
  const salt = der.content(buf, der.expect(kparams[0], 0x04));
  const iter = der.small(buf, kparams[1]);
  let prf = 'sha1';
  for (let i = 2; i < kparams.length; i++) {
    if (kparams[i].tag === 0x30) prf = prfs[der.oid(buf, der.children(buf, kparams[i])[0])] || 'unknown';
  }
  // The scheme's OID first: key wrap's parameters aren't DER.
  const eo = der.read(buf, enc.start, enc.end);
  const c = pbeCiphers[der.oid(buf, eo)];
  if (!c || prf === 'unknown') throw errUnsupported();
  const iv = c[2] === 'wrap' || eo.end >= enc.end ? Buffer.alloc(0) : der.content(buf, der.read(buf, eo.end, enc.end));
  const key = Buffer.from(nx.pbkdf2(prf, passphrase, salt, iter, c[1]));
  const out = ciphers().run(c[0], key, iv, der.content(buf, data), false);
  if (!out) throw errBadDecrypt();
  return out;
}

// What OpenSSL says of a cipher PBES2 can't take.
const errNoOid = () => osslError('0680006C', 'asn1 encoding routines', 'cipher has no object identifier',
                                 'ERR_OSSL_ASN1_CIPHER_HAS_NO_OBJECT_IDENTIFIER');
const errOpFailed = () => osslError('1C800066', 'Provider routines', 'cipher operation failed',
                                    'ERR_OSSL_CIPHER_OPERATION_FAILED');
const errInputLength = () => osslError('1C8000E6', 'Provider routines', 'invalid input length',
                                       'ERR_OSSL_INVALID_INPUT_LENGTH');
function pbeUnusable(ci) {
  if (ci.mode === 'ccm' || ci.mode === 'xts') {
    return osslError('0300006B', 'digital envelope routines', 'unsupported cipher', 'ERR_OSSL_EVP_UNSUPPORTED_CIPHER');
  }
  if (ci.mode === 'gcm') {
    return osslError('0300007A', 'digital envelope routines', 'cipher parameter error',
                     'ERR_OSSL_EVP_CIPHER_PARAMETER_ERROR');
  }
  if (ci.lname === 'des3-wrap') return errOpFailed();
  if (/^des-ede3-cfb/.test(ci.lname)) {
    return osslError('068000DE', 'asn1 encoding routines', 'illegal zero content', 'ERR_OSSL_ASN1_ILLEGAL_ZERO_CONTENT');
  }
  return errNoOid();
}

function encryptPkcs8(info, cipherName, passphrase) {
  const ci = ciphers().info(cipherName);
  const oid = pbeByName[ci.lname];
  if (!oid) throw pbeUnusable(ci);
  const [name, keyLen, kind] = pbeCiphers[oid];
  const salt = Buffer.from(nx.randomBytes(16));
  const iv = kind === 'iv' ? Buffer.from(nx.randomBytes(name.startsWith('des') ? 8 : 16)) : Buffer.alloc(0);
  const iter = 2048;
  const key = Buffer.from(nx.pbkdf2('sha256', passphrase, salt, iter, keyLen));
  const data = ciphers().run(name, key, iv, info, true);
  if (!data) throw errInputLength();
  const kdf = der.seq(der.oidBytes(OID.pbkdf2),
                      der.seq(der.octets(salt), der.int(iter),
                              der.seq(der.oidBytes('1.2.840.113549.2.9'), der.nul())));
  const params = kind === 'wrap' ? Buffer.from('3f800000', 'hex') : der.octets(iv);
  const enc = der.seq(der.oidBytes(oid), params);
  return der.seq(der.seq(der.oidBytes(OID.pbes2), der.seq(kdf, enc)), der.octets(data));
}

// EVP_BytesToKey with MD5 and one round: the key of a legacy encrypted PEM.
function bytesToKey(passphrase, salt, len) {
  const parts = [];
  let prev = Buffer.alloc(0);
  let have = 0;
  while (have < len) {
    const md = nx.mdNew('md5');
    md.update(prev);
    md.update(passphrase);
    md.update(salt);
    prev = Buffer.from(md.digest());
    parts.push(prev);
    have += prev.length;
  }
  return Buffer.concat(parts).subarray(0, len);
}

// A legacy encrypted PEM (Proc-Type: 4,ENCRYPTED; DEK-Info).
function decryptLegacyPem(block, passphrase) {
  const [name, ivHex] = String(block.headers['DEK-Info'] || '').split(',');
  const info = ciphers().info(String(name).toLowerCase());
  if (!info || !ivHex) throw errUnsupported();
  const iv = Buffer.from(ivHex.trim(), 'hex');
  const key = bytesToKey(passphrase, iv.subarray(0, 8), info.keyLength);
  const ePem = 'error:04800065:PEM routines::bad decrypt';
  // CCM and key wrap fail on the update (no tag, a lone update), GCM and
  // OCB at the end, as OpenSSL's PEM reader runs them.
  if (info.mode === 'ccm') throw Object.assign(errOpFailed(), { opensslErrorStack: [ePem, 'error:1C800066:Provider routines::cipher operation failed'] });
  if (info.mode === 'wrap') {
    throw Object.assign(errOpFailed(), {
      opensslErrorStack: [ePem, 'error:030000BD:digital envelope routines::update error',
                          'error:1C800066:Provider routines::cipher operation failed'],
    });
  }
  const out = ciphers().run(info.lname, key, iv, block.der, false);
  if (!out) {
    if (info.mode === 'gcm' || info.mode === 'ocb') {
      throw osslError('04800065', 'PEM routines', 'bad decrypt', 'ERR_OSSL_PEM_BAD_DECRYPT', [ePem]);
    }
    throw osslError('1C800064', 'Provider routines', 'bad decrypt', 'ERR_OSSL_BAD_DECRYPT', [ePem, eBadDecrypt]);
  }
  return out;
}

function encryptLegacyPem(label, body, cipherName, passphrase) {
  const info = ciphers().info(cipherName);
  if (!info) throw ciphers().unknownCipher(cipherName);
  if (!info.ivLength) {
    throw osslError('04800071', 'PEM routines', 'unsupported cipher', 'ERR_OSSL_PEM_UNSUPPORTED_CIPHER');
  }
  if (info.whole && body.length % 16) throw errOpFailed();
  const iv = Buffer.from(nx.randomBytes(info.ivLength));
  const key = bytesToKey(bytes(passphrase), iv.subarray(0, 8), info.keyLength);
  const data = ciphers().run(info.lname, key, iv, body, true);
  if (!data) throw errInputLength();
  return der.pem(label, data, {
    'Proc-Type': '4,ENCRYPTED',
    'DEK-Info': `${info.sn},${iv.toString('hex').toUpperCase()}`,
  });
}

// ── Parsing, as Node's ParsePublicKey / ParsePrivateKey do ──

const privateLabels = ['PRIVATE KEY', 'ENCRYPTED PRIVATE KEY', 'RSA PRIVATE KEY', 'EC PRIVATE KEY', 'DSA PRIVATE KEY'];
const publicLabels = ['PUBLIC KEY', 'RSA PUBLIC KEY', 'CERTIFICATE', 'X509 CERTIFICATE', 'TRUSTED CERTIFICATE'];

function needPass(passphrase) {
  if (passphrase === undefined || passphrase === null) throw errNoPassphrase();
  return bytes(passphrase);
}

let asn1trace;
// A key that doesn't read: OpenSSL's decoders' errors, where the encoding
// tells them.
function errKeyRead(label, body) {
  asn1trace ??= require('internal/crypto_asn1trace');
  const stack = body && asn1trace.privateKeyStack(label, body);
  if (!stack) return errUnsupported();
  return osslError('1E08010C', 'DECODER routines', 'unsupported', 'ERR_OSSL_UNSUPPORTED', stack);
}

// Node's error for an OpenSSL error stack: its last entry, with the code
// Node makes of it.
const libPrefixes = { 'asn1 encoding routines': 'ASN1_', 'elliptic curve routines': 'EC_', 'digital envelope routines': 'EVP_',
                      'rsa routines': 'RSA_', 'dsa routines': 'DSA_', 'Diffie-Hellman routines': 'DH_', 'PEM routines': 'PEM_',
                      'PKCS12 routines': 'PKCS12_' };
function stackError(stack) {
  const [, hex, library, reason] = /^error:([0-9A-F]+):([^:]*):[^:]*:(.*)$/.exec(stack[stack.length - 1]);
  const plain = /^reason\(\d+\)$/.test(reason) ? undefined : reason;
  const e = osslError(hex, library, reason, plain && `ERR_OSSL_${libPrefixes[library] || ''}${plain.toUpperCase().replace(/ /g, '_')}`, stack);
  e.reason = plain;
  return e;
}

// OpenSSL turns down some keys our own readers would take: check first.
function checkKeyRead(label, body) {
  asn1trace ??= require('internal/crypto_asn1trace');
  const stack = asn1trace.privateKeyStack(label, body);
  if (stack) throw osslError('1E08010C', 'DECODER routines', 'unsupported', 'ERR_OSSL_UNSUPPORTED', stack);
}

function privateFromPemBlock(b, passphrase) {
  let body = b.der;
  // Headers, if any, are Proc-Type: 4,ENCRYPTED and then DEK-Info.
  if (b.headerText && !/^Proc-Type:[ \t]*4,[ \t]*ENCRYPTED[ \t\r]*\nDEK-Info:/.test(b.headerText)) throw errUnsupported();
  if (b.headerText) {
    if (passphrase === undefined || passphrase === null) throw errNoPassphrase(false);
    body = decryptLegacyPem(b, bytes(passphrase));
  }
  let d = null;
  let read = b.label === 'ENCRYPTED PRIVATE KEY' ? null : body;
  try {
    if (read) checkKeyRead(b.label, read);
    switch (b.label) {
      case 'PRIVATE KEY': d = readPkcs8(body); break;
      case 'ENCRYPTED PRIVATE KEY': {
        asn1trace ??= require('internal/crypto_asn1trace');
        const stack = asn1trace.encryptedKeyStack(body);
        if (stack) throw osslError('1E08010C', 'DECODER routines', 'unsupported', 'ERR_OSSL_UNSUPPORTED', stack);
        read = decryptPkcs8(body, needPass(passphrase));
        checkKeyRead(b.label, read);
        d = readPkcs8(read);
        break;
      }
      case 'RSA PRIVATE KEY': d = readPrivateDer(body, kKeyEncodingPKCS1); break;
      case 'EC PRIVATE KEY': d = readPrivateDer(body, kKeyEncodingSEC1); break;
      case 'DSA PRIVATE KEY': d = readDsaPrivate(body); break;
    }
  } catch (e) {
    if (e instanceof der.DerError) throw errKeyRead(b.label, read);
    throw e;
  }
  if (!d) throw errKeyRead(b.label, read);
  return d;
}

// OpenSSL's traditional DSA private key: SEQ { 0, p, q, g, y, x }.
function readDsaPrivate(buf) {
  const f = der.children(buf, der.whole(buf, 0x30));
  if (f.length !== 6) return null;
  const d = new KeyData(kKeyTypePrivate, 'dsa');
  d.nums = { p: der.uint(buf, f[1]), q: der.uint(buf, f[2]), g: der.uint(buf, f[3]), y: der.uint(buf, f[4]),
             x: der.uint(buf, f[5]) };
  return d;
}

function publicFromPemBlock(b) {
  try {
    switch (b.label) {
      case 'PUBLIC KEY': return readSpki(b.der);
      case 'RSA PUBLIC KEY': {
        const [n, e] = der.children(b.der, der.whole(b.der, 0x30));
        const pk = pkFrom(rsaSpki(der.uint(b.der, n), der.uint(b.der, e)), 'public');
        return pk && pkData(kKeyTypePublic, 'rsa', pk);
      }
      default: {
        // A certificate: its key.
        const cert = der.whole(b.der, 0x30);
        const [tbs] = der.children(b.der, cert);
        const f = der.children(b.der, tbs);
        const i = f[0].tag === 0xa0 ? 6 : 5;
        return readSpki(Buffer.from(der.raw(b.der, f[i])));
      }
    }
  } catch (e) {
    if (e instanceof der.DerError) return null;
    throw e;
  }
}

// Node's ParsePrivateKey: PEM or DER.
function parsePrivate(data, format, encType, passphrase) {
  const buf = bytes(data);
  if (format === kKeyFormatPEM || format === undefined) {
    const blocks = der.pemBlocks(buf.toString('latin1')).filter((b) => privateLabels.includes(b.label));
    if (!blocks.length) throw errUnsupported();
    return privateFromPemBlock(blocks[0], passphrase);
  }
  // DER
  let body = buf;
  try {
    if (!body.length) throw new Error('Failed to read private key');
    asn1trace ??= require('internal/crypto_asn1trace');
    if (encType === kKeyEncodingPKCS8 && asn1trace.looksEncrypted(body)) {
      const stack = asn1trace.derEncryptedStack(body);
      if (stack) throw stackError(stack);
      const n = asn1trace.derLength(body);
      body = decryptPkcs8(n === null ? body : body.subarray(0, n), needPass(passphrase));
    } else {
      const stack = asn1trace.derPrivateKeyStack(encType === kKeyEncodingPKCS8 ? 'pkcs8' : 'auto', body);
      if (stack) throw stackError(stack);
      // What follows the key is never read.
      const n = asn1trace.derLength(body);
      if (n !== null) body = body.subarray(0, n);
    }
    const d = encType === kKeyEncodingPKCS8 ? readPkcs8(body) : readAnyPrivateDer(body);
    if (!d) throw encType === kKeyEncodingPKCS8 ? errUnsupported() : errUnsupportedDer();
    return d;
  } catch (e) {
    if (e instanceof der.DerError) throw encType === kKeyEncodingPKCS8 ? errFieldMissing() : errUnsupportedDer();
    throw e;
  }
}

// Node's ParsePublicKeyOrPrivateKey: a public key, or the public half of a
// private one.
function parsePublicOrPrivate(data, format, encType, passphrase) {
  const buf = bytes(data);
  if (format === kKeyFormatPEM || format === undefined) {
    const blocks = der.pemBlocks(buf.toString('latin1'));
    const pub = blocks.find((b) => publicLabels.includes(b.label));
    if (pub) {
      const d = publicFromPemBlock(pub);
      if (!d) throw errUnsupported();
      return d;
    }
    const priv = blocks.find((b) => privateLabels.includes(b.label));
    if (!priv) throw errUnsupported();
    return privateFromPemBlock(priv, passphrase);
  }
  let isPublic;
  if (encType === kKeyEncodingPKCS1) isPublic = !isRsaPrivateKey(buf);
  else if (encType === kKeyEncodingSPKI) isPublic = true;
  else isPublic = false;
  if (!isPublic) return parsePrivate(buf, format, encType, passphrase);
  try {
    let d;
    if (encType === kKeyEncodingPKCS1) {
      const [n, e] = der.children(buf, der.whole(buf, 0x30));
      const pk = pkFrom(rsaSpki(der.uint(buf, n), der.uint(buf, e)), 'public');
      d = pk && pkData(kKeyTypePublic, 'rsa', pk);
    } else {
      d = readSpki(buf);
    }
    if (!d) throw errReadKey();
    return d;
  } catch (e) {
    if (e instanceof der.DerError) throw errReadKey();
    throw e;
  }
}

// ── Writing keys ──

function rsaPublicDer(d) {
  return Buffer.from(d.pk.der('pkcs1'));
}

function spkiOf(d) {
  switch (d.kind) {
    case 'rsa': case 'ec': return Buffer.from(d.pk.der('spki'));
    case 'rsa-pss': {
      const alg = d.pss ? der.seq(der.oidBytes(OID.rsassaPss), writePssParams(d.pss)) :
        der.seq(der.oidBytes(OID.rsassaPss));
      return der.seq(alg, der.bits(rsaPublicDer(d)));
    }
    case 'x25519': case 'x448': case 'ed25519': case 'ed448':
      return der.seq(der.seq(der.oidBytes(OID[d.kind])), der.bits(d.raw.pub));
    case 'dsa': {
      const { p, q, g, y } = d.nums;
      return der.seq(der.seq(der.oidBytes(OID.dsa), der.seq(der.int(p), der.int(q), der.int(g))),
                     der.bits(der.int(y)));
    }
    case 'dh': {
      const { p, g, y } = d.nums;
      return der.seq(der.seq(der.oidBytes(OID.dhKeyAgreement), der.seq(der.int(p), der.int(g))),
                     der.bits(der.int(y)));
    }
  }
  return null;
}

// SEC1 without the curve, as OpenSSL puts it inside PKCS#8.
function sec1WithoutParams(sec1) {
  const f = der.children(sec1, der.whole(sec1, 0x30));
  return der.seq(...f.filter((c) => c.tag !== 0xa0).map((c) => der.raw(sec1, c)));
}

function pkcs8Of(d) {
  const v0 = der.int(0);
  switch (d.kind) {
    case 'rsa':
      return der.seq(v0, der.seq(der.oidBytes(OID.rsaEncryption), der.nul()), der.octets(d.pk.der('private')));
    case 'rsa-pss': {
      const alg = d.pss ? der.seq(der.oidBytes(OID.rsassaPss), writePssParams(d.pss)) :
        der.seq(der.oidBytes(OID.rsassaPss));
      return der.seq(v0, alg, der.octets(d.pk.der('private')));
    }
    case 'ec': {
      const c = curveById(d.pk.info().group);
      if (!c.oid) throw osslError('1C8000D1', 'Provider routines', 'missing OID', 'ERR_OSSL_MISSING_OID');
      const sec1 = Buffer.from(d.pk.der('private'));
      return der.seq(v0, der.seq(der.oidBytes(OID.ecPublicKey), der.oidBytes(c.oid)),
                     der.octets(sec1WithoutParams(sec1)));
    }
    case 'x25519': case 'x448': case 'ed25519': case 'ed448':
      return der.seq(v0, der.seq(der.oidBytes(OID[d.kind])), der.octets(der.octets(d.raw.priv)));
    case 'dsa': {
      const { p, q, g, x } = d.nums;
      return der.seq(v0, der.seq(der.oidBytes(OID.dsa), der.seq(der.int(p), der.int(q), der.int(g))),
                     der.octets(der.int(x)));
    }
    case 'dh': {
      const { p, g, x } = d.nums;
      return der.seq(v0, der.seq(der.oidBytes(OID.dhKeyAgreement), der.seq(der.int(p), der.int(g))),
                     der.octets(der.int(x)));
    }
  }
  return null;
}

function out(format, derBytes, label) {
  if (format === kKeyFormatPEM) return der.pem(label, derBytes);
  return Buffer.from(derBytes);
}

function exportPublic(d, format, encType) {
  if (encType === kKeyEncodingPKCS1) {
    return out(format, rsaPublicDer(d), 'RSA PUBLIC KEY');
  }
  return out(format, spkiOf(d), 'PUBLIC KEY');
}

function exportPrivate(d, format, encType, cipher, passphrase) {
  if (encType === kKeyEncodingPKCS8) {
    let info = pkcs8Of(d);
    if (cipher !== undefined && cipher !== null) {
      info = encryptPkcs8(info, ciphers().canonical(cipher), bytes(passphrase));
      return out(format, info, 'ENCRYPTED PRIVATE KEY');
    }
    return out(format, info, 'PRIVATE KEY');
  }
  const label = encType === kKeyEncodingPKCS1 ? 'RSA PRIVATE KEY' : 'EC PRIVATE KEY';
  const body = Buffer.from(d.pk.der('private'));
  if (cipher !== undefined && cipher !== null && format === kKeyFormatPEM)
    return encryptLegacyPem(label, body, ciphers().canonical(cipher), passphrase);
  return out(format, body, label);
}

// ── JWK ──

function rsaJwk(d, target) {
  const r = d.pk.rsa();
  target.kty = 'RSA';
  target.n = b64u(Buffer.from(r.n));
  target.e = b64u(Buffer.from(r.e));
  if (d.type === kKeyTypePrivate && r.d) {
    target.d = b64u(Buffer.from(r.d));
    target.p = b64u(Buffer.from(r.p));
    target.q = b64u(Buffer.from(r.q));
    target.dp = b64u(Buffer.from(r.dp));
    target.dq = b64u(Buffer.from(r.dq));
    target.qi = b64u(Buffer.from(r.qi));
  }
  return target;
}

function ecJwk(d, target) {
  const info = d.pk.ec();
  const c = curveById(info.group);
  if (!c || !c.jwk) {
    throw codeError(Error, `Unsupported JWK EC curve: ${c ? c.name : 'unknown'}.`, 'ERR_CRYPTO_JWK_UNSUPPORTED_CURVE');
  }
  const len = Math.ceil(c.bits / 8);
  const pt = Buffer.from(info.point);
  target.kty = 'EC';
  target.x = b64u(pt.subarray(1, 1 + len));
  target.y = b64u(pt.subarray(1 + len));
  target.crv = c.jwk;
  if (d.type === kKeyTypePrivate && info.d) target.d = b64u(bnBytes(Buffer.from(info.d), len));
  return target;
}

function okpJwk(d, target) {
  target.crv = { x25519: 'X25519', x448: 'X448', ed25519: 'Ed25519', ed448: 'Ed448' }[d.kind];
  if (d.type === kKeyTypePrivate) target.d = b64u(d.raw.priv);
  target.x = b64u(d.raw.pub);
  target.kty = 'OKP';
  return target;
}

// ── The handle ──

const kData = Symbol('kData');

class KeyObjectHandle {
  constructor() {
    this[kData] = null;
  }

  // init(kKeyTypeSecret, bytes), or init(type, data, format, encType,
  // passphrase) for an asymmetric key.
  init(type, data, format, encType, passphrase) {
    if (type === kKeyTypeSecret) {
      this[kData] = secretData(bytes(data));
      return;
    }
    // A handle: Node's createPublicKey(keyObject) and createPrivateKey's
    // checks give it here, to take its key (the public half for public).
    if (isKeyHandle(data)) {
      const d = dataOf(data);
      this[kData] = type === kKeyTypePublic ? publicOf(d) : d;
      return;
    }
    if (type === kKeyTypePublic) {
      this[kData] = publicOf(parsePublicOrPrivate(data, format, encType, passphrase));
    } else {
      this[kData] = parsePrivate(data, format, encType, passphrase);
    }
  }

  getSymmetricKeySize() {
    return this[kData].secret.length;
  }

  getAsymmetricKeyType() {
    return this[kData].kind;
  }

  checkEcKeyData() {
    const d = this[kData];
    return !!d.pk && d.pk.check() === 0;
  }

  // A Buffer on an ArrayBuffer of its own, as Node's (Web Crypto takes
  // its .buffer), or a PEM string.
  export(format, encType, cipher, passphrase) {
    const d = this[kData];
    let out;
    if (d.type === kKeyTypeSecret) out = d.secret;
    else if (d.type === kKeyTypePublic) out = exportPublic(d, format, encType);
    else out = exportPrivate(d, format, encType, cipher, passphrase);
    return typeof out === 'string' ? out : Buffer.from(abOf(out));
  }

  exportJwk(target, handleRsaPss) {
    const d = this[kData];
    if (d.type === kKeyTypeSecret) {
      target.kty = 'oct';
      target.k = b64u(d.secret);
      return target;
    }
    switch (d.kind) {
      case 'rsa': return rsaJwk(d, target);
      case 'rsa-pss':
        if (handleRsaPss) return rsaJwk(d, target);
        break;
      case 'ec': return ecJwk(d, target);
      case 'x25519': case 'x448': case 'ed25519': case 'ed448': return okpJwk(d, target);
    }
    throw codeError(Error, 'Unsupported JWK Key Type.', 'ERR_CRYPTO_JWK_UNSUPPORTED_KEY_TYPE');
  }

  // initECRaw(curve, point): a public EC key from its point.
  initECRaw(curveName, keyData) {
    const c = curveByName(curveName, true);
    if (!c) return false;
    const pk = pkEc(c.id, null, bytes(keyData));
    if (typeof pk === 'number') return false;
    this[kData] = pkData(kKeyTypePublic, 'ec', pk);
    return true;
  }

  initEDRaw(name, keyData, type) {
    const kind = { X25519: 'x25519', X448: 'x448', Ed25519: 'ed25519', Ed448: 'ed448' }[name];
    if (!kind) return false;
    const b = bytes(keyData);
    if (b.length !== rawLength(kind, type === kKeyTypePrivate)) return false;
    const d = rawData(type, kind, b);
    if (!d) return false;
    this[kData] = d;
    return true;
  }

  // initJwk(jwk, namedCurve): the key's type, or undefined if it is not a
  // good one.
  initJwk(jwk, namedCurve) {
    if (jwk.kty === 'oct') {
      this[kData] = secretData(unb64u(jwk.k));
      return kKeyTypeSecret;
    }
    if (jwk.kty === 'RSA') {
      const priv = jwk.d !== undefined;
      const parts = { n: unb64u(jwk.n), e: unb64u(jwk.e) };
      if (priv) {
        parts.d = unb64u(jwk.d);
        parts.p = unb64u(jwk.p);
        parts.q = unb64u(jwk.q);
      }
      let pk = nx.pkRsa(parts);
      if (typeof pk === 'number' && priv) pk = nx.pkRsa({ n: parts.n, e: parts.e, d: parts.d });
      // OpenSSL takes any numbers; Mbed TLS checks them (Node's message).
      if (typeof pk === 'number') throw codeError(TypeError, 'Invalid JWK RSA key', 'ERR_CRYPTO_INVALID_JWK');
      this[kData] = pkData(priv ? kKeyTypePrivate : kKeyTypePublic, 'rsa', pk);
      return this[kData].type;
    }
    if (jwk.kty === 'EC') {
      const c = curveByName(namedCurve, true);
      if (!c) return undefined;
      const len = Math.ceil(c.bits / 8);
      // As BN_bin2bn: shorter numbers are fine, larger ones no point.
      const badKey = () => codeError(TypeError, 'Invalid JWK EC key', 'ERR_CRYPTO_INVALID_JWK');
      const x = bnBytes(unb64u(jwk.x), len), y = bnBytes(unb64u(jwk.y), len);
      if (x.length !== len || y.length !== len) throw badKey();
      const point = Buffer.concat([Buffer.from([4]), x, y]);
      const priv = jwk.d !== undefined;
      const pk = pkEc(c.id, priv ? unb64u(jwk.d) : null, point);
      if (typeof pk === 'number') throw badKey();
      this[kData] = pkData(priv ? kKeyTypePrivate : kKeyTypePublic, 'ec', pk);
      return this[kData].type;
    }
    return undefined;
  }

  keyDetail(target) {
    const d = this[kData];
    if (d.type === kKeyTypeSecret) {
      target.length = d.secret.length * 8;
      return target;
    }
    switch (d.kind) {
      case 'rsa': case 'rsa-pss': {
        const r = d.pk.rsa();
        const n = Buffer.from(r.n);
        target.modulusLength = n.length * 8 - (n[0] ? Math.clz32(n[0]) - 24 : 8);
        target.publicExponent = abOf(Buffer.from(r.e));
        if (d.kind === 'rsa-pss' && d.pss) {
          target.hashAlgorithm = d.pss.hash;
          target.mgf1HashAlgorithm = d.pss.mgf1;
          target.saltLength = d.pss.saltLength;
        }
        return target;
      }
      case 'ec': {
        const c = curveById(d.pk.info().group);
        target.namedCurve = c ? c.name : 'unknown';
        return target;
      }
      case 'dsa': {
        const bitLen = (b) => b.length * 8 - (b[0] ? Math.clz32(b[0]) - 24 : 8);
        target.modulusLength = bitLen(bnBytes(d.nums.p));
        target.divisorLength = bitLen(bnBytes(d.nums.q));
        return target;
      }
    }
    return target;
  }

  equals(other) {
    const a = this[kData], b = other[kData];
    if (!a || !b || a.type !== b.type || a.kind !== b.kind) return false;
    if (a.type === kKeyTypeSecret) {
      return a.secret.length === b.secret.length && Buffer.compare(a.secret, b.secret) === 0;
    }
    if (a.pk) return a.pk.equals(b.pk);
    if (a.raw) {
      return Buffer.compare(a.raw.pub, b.raw.pub) === 0 &&
        (a.type !== kKeyTypePrivate || Buffer.compare(a.raw.priv, b.raw.priv) === 0);
    }
    if (a.nums) {
      for (const k of Object.keys(a.nums)) {
        if (a.nums[k] === null && b.nums[k] === null) continue;
        if (!a.nums[k] || !b.nums[k] || Buffer.compare(bnBytes(a.nums[k]), bnBytes(b.nums[k])) !== 0) return false;
      }
      return true;
    }
    return false;
  }
}

function handleOf(data) {
  const h = new KeyObjectHandle();
  h[kData] = data;
  return h;
}

// A KeyObjectHandle, or the handle a KeyObject wraps (Node's C++ reads
// both: NativeKeyObject keeps its handle's data).
const kNativeHandle = Symbol('kNativeHandle');
const dataOf = (h) => (h instanceof KeyObjectHandle ? h[kData] : h?.[kNativeHandle]?.[kData]);
const isKeyHandle = (h) => h instanceof KeyObjectHandle || (h != null && h[kNativeHandle] !== undefined);

// Node's NativeKeyObject base, given to keys.js's callback.
function createNativeKeyObjectClass(callback) {
  class NativeKeyObject {
    constructor(handle) {
      if (!(handle instanceof KeyObjectHandle)) throw new TypeError('Invalid key object handle');
      // util.types.isKeyObject reads this brand.
      Object.defineProperty(this, Symbol.for('nx.KeyObject'), { __proto__: null, value: true });
      Object.defineProperty(this, kNativeHandle, { __proto__: null, value: handle });
    }
  }
  return callback(NativeKeyObject);
}

module.exports = {
  KeyObjectHandle, KeyData, createNativeKeyObjectClass, handleOf, dataOf, isKeyHandle, publicOf,
  parsePrivate, parsePublicOrPrivate, exportPublic, exportPrivate, pkcs8Of, spkiOf, secretData, pkData, rawData,
  curves, curveByName, curveById, curveByOid, fieldBytes, hashOids, OID, X25519_ID, X448_ID, montgomeryU, bnBytes, bytes, abOf,
  codeError, osslError, errUnsupported, rawLength,
  kKeyTypeSecret, kKeyTypePublic, kKeyTypePrivate, kKeyFormatDER, kKeyFormatPEM, kKeyFormatJWK,
  kKeyEncodingPKCS1, kKeyEncodingPKCS8, kKeyEncodingSPKI, kKeyEncodingSEC1,
};
