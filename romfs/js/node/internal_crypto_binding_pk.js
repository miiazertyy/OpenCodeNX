// The public-key half of the crypto binding (internal_crypto_binding.js):
// Sign and Verify, RSA encryption, Diffie-Hellman and ECDH, key pair
// generation, Web Crypto's jobs, certificates and SPKAC, as Node's C++ does
// them on OpenSSL.
'use strict';

const nx = internal.nx;
const { Buffer } = require('buffer');
const der = require('internal/crypto_der');
const keys = require('internal/crypto_keyobj');
const b = require('internal/crypto_binding');

const {
  KeyObjectHandle, KeyData, handleOf, dataOf, isKeyHandle, publicOf, parsePrivate, parsePublicOrPrivate, exportPublic,
  exportPrivate, pkcs8Of, spkiOf, secretData, pkData, rawData, curves, curveByName, curveById, fieldBytes, X25519_ID, X448_ID,
  bnBytes, bytes, abOf, codeError, osslError, kKeyTypeSecret, kKeyTypePublic, kKeyTypePrivate, kKeyFormatJWK,
} = keys;
const { CryptoJob, kCryptoJobSync, digestInfo, digestOnce, newDigest, invalidDigest, hmacOnce, toBig, fromBig,
        isPrime, randomBig, input, cipherHelpers, cipherByName, secretBytes, hideFields } = b;

const RSA_PKCS1_PADDING = 1;
const RSA_NO_PADDING = 3;
const RSA_PKCS1_OAEP_PADDING = 4;
const RSA_PKCS1_PSS_PADDING = 6;
const RSA_PSS_SALTLEN_DIGEST = -1;
const RSA_PSS_SALTLEN_MAX_SIGN = -2;
const kSigEncP1363 = 1;

let ed;
const edwards = () => (ed ??= require('internal/crypto_ed'));

// ── Errors ──

const errKeyType = () => osslError('03000096', 'digital envelope routines', 'operation not supported for this keytype',
                                   'ERR_OSSL_EVP_OPERATION_NOT_SUPPORTED_FOR_THIS_KEYTYPE');
const errTooLarge = (stack) => osslError('0200006E', 'rsa routines', 'data too large for key size',
                                         'ERR_OSSL_RSA_DATA_TOO_LARGE_FOR_KEY_SIZE', stack);
const errTooSmall = () => osslError('0200007A', 'rsa routines', 'data too small for key size',
                                    'ERR_OSSL_RSA_DATA_TOO_SMALL_FOR_KEY_SIZE');
const errOaep = () => osslError('02000079', 'rsa routines', 'oaep decoding error', 'ERR_OSSL_RSA_OAEP_DECODING_ERROR');
const errInvalidDigestUsed = () => codeError(Error, 'Invalid digest used', 'ERR_OSSL_EVP_INVALID_DIGEST');
const errMismatch = () => osslError('1C8000CB', 'Provider routines', 'mismatching domain parameters',
                                    'ERR_OSSL_MISMATCHING_DOMAIN_PARAMETERS');

// ── Keys from the arguments ──

function keyFrom(data, format, type, passphrase, wantPrivate) {
  if (isKeyHandle(data)) return dataOf(data);
  return wantPrivate ? parsePrivate(data, format, type, passphrase) :
    parsePublicOrPrivate(data, format, type, passphrase);
}

// ── Numbers ──

function modInv(a, m) {
  let [r0, r1] = [((a % m) + m) % m, m];
  let [s0, s1] = [1n, 0n];
  while (r1 !== 0n) {
    const q = r0 / r1;
    [r0, r1] = [r1, r0 - q * r1];
    [s0, s1] = [s1, s0 - q * s1];
  }
  return ((s0 % m) + m) % m;
}

const gcd = (a, b) => { while (b) [a, b] = [b, a % b]; return a; };

// An RSA key of exactly `bits` bits (odd sizes too): primes of (bits+1)/2
// and bits/2 bits, as OpenSSL's, d from the lcm of p-1 and q-1.
function rsaKeyOfSize(bits, e) {
  const E = BigInt(e);
  const pb = (bits + 1) >> 1, qb = bits - pb;
  for (;;) {
    const p = toBig(Buffer.from(nx.bnGenPrime(pb, false))), q = toBig(Buffer.from(nx.bnGenPrime(qb, false)));
    if (p === q) continue;
    const n = p * q;
    if (n.toString(2).length !== bits) continue;
    const l = ((p - 1n) * (q - 1n)) / gcd(p - 1n, q - 1n);
    if (gcd(E, l) !== 1n) continue;
    return nx.pkRsa({ n: fromBig(n), e: fromBig(E), d: fromBig(modInv(E, l)), p: fromBig(p), q: fromBig(q) });
  }
}

function modPow(base, exp, mod) {
  const r = nx.bnModExp(fromBig(base), fromBig(exp), fromBig(mod));
  return typeof r === 'number' ? 0n : toBig(Buffer.from(r));
}

const bitLength = (v) => (v === 0n ? 0 : v.toString(2).length);

// ── RSA ──

function rsaInfo(d) {
  const r = d.pk.rsa();
  const n = Buffer.from(r.n);
  const bits = bitLength(toBig(n));
  return { r, bits, k: Math.ceil(bits / 8) };
}

function rsaRaw(d, em, usePrivate) {
  const r = d.pk.rsaRaw(em, usePrivate);
  if (typeof r === 'number') {
    throw osslError('02000084', 'rsa routines', 'data too large for modulus', 'ERR_OSSL_RSA_DATA_TOO_LARGE_FOR_MODULUS');
  }
  return Buffer.from(r);
}

function mgf1(info, seed, len) {
  const out = [];
  for (let i = 0, have = 0; have < len; i++) {
    const c = Buffer.alloc(4);
    c.writeUInt32BE(i);
    const h = digestOnce(info, Buffer.concat([seed, c]));
    out.push(h);
    have += h.length;
  }
  return Buffer.concat(out).subarray(0, len);
}

const xor = (a, m) => Buffer.from(a.map((x, i) => x ^ m[i]));

function nonZeroRandom(len) {
  const out = Buffer.alloc(len);
  let i = 0;
  while (i < len) {
    for (const x of Buffer.from(nx.randomBytes(len))) {
      if (x !== 0 && i < len) out[i++] = x;
    }
  }
  return out;
}

function oaepEncode(info, k, msg, label) {
  const hLen = info.size;
  if (msg.length > k - 2 * hLen - 2) throw errTooLarge();
  const lHash = digestOnce(info, label);
  const db = Buffer.concat([lHash, Buffer.alloc(k - msg.length - 2 * hLen - 2), Buffer.from([1]), msg]);
  const seed = Buffer.from(nx.randomBytes(hLen));
  const maskedDb = xor(db, mgf1(info, seed, db.length));
  const maskedSeed = xor(seed, mgf1(info, maskedDb, hLen));
  return Buffer.concat([Buffer.from([0]), maskedSeed, maskedDb]);
}

function oaepDecode(info, k, em, label) {
  const hLen = info.size;
  if (k < 2 * hLen + 2 || em.length !== k) throw errOaep();
  const maskedSeed = em.subarray(1, 1 + hLen), maskedDb = em.subarray(1 + hLen);
  const seed = xor(maskedSeed, mgf1(info, maskedDb, hLen));
  const db = xor(maskedDb, mgf1(info, seed, k - hLen - 1));
  const lHash = digestOnce(info, label);
  let bad = em[0] | (Buffer.compare(db.subarray(0, hLen), lHash) !== 0 ? 1 : 0);
  let i = hLen;
  while (i < db.length && db[i] === 0) i++;
  if (i >= db.length || db[i] !== 1) bad = 1;
  if (bad) throw errOaep();
  return db.subarray(i + 1);
}

function pkcs1Pad(k, msg, type) {
  if (msg.length > k - 11) throw errTooLarge();
  const ps = type === 2 ? nonZeroRandom(k - msg.length - 3) : Buffer.alloc(k - msg.length - 3, 0xff);
  return Buffer.concat([Buffer.from([0, type]), ps, Buffer.from([0]), msg]);
}

// PRF of OpenSSL's implicit rejection (ossl_rsa_prf): HMAC-SHA256 in counter
// mode.
function rejectionPrf(kdk, label, len, bits) {
  const sha = digestInfo('sha256');
  const out = [];
  for (let counter = 0, have = 0; have < len; counter++) {
    const c = Buffer.alloc(2);
    c.writeUInt16BE(counter);
    const bl = Buffer.alloc(2);
    bl.writeUInt16BE(bits & 0xffff);
    const h = hmacOnce(sha, kdk, Buffer.concat([c, Buffer.from(label), bl]));
    out.push(h);
    have += h.length;
  }
  return Buffer.concat(out).subarray(0, len);
}

// PKCS#1 v1.5 decryption with OpenSSL's implicit rejection: a bad padding
// gives a made-up message, the same each time for the same key and input.
function pkcs1Unpad2(d, k, em, ciphertext) {
  let good = em[0] === 0 && em[1] === 2;
  let zero = -1;
  for (let i = 2; i < em.length; i++) {
    if (em[i] === 0) {
      zero = i;
      break;
    }
  }
  if (zero < 10) good = false;
  if (good) return em.subarray(zero + 1);
  const sha = digestInfo('sha256');
  const dBytes = bnBytes(Buffer.from(d.pk.rsa().d), k);
  const dHash = digestOnce(sha, dBytes);
  const ct = ciphertext.length < k ? Buffer.concat([Buffer.alloc(k - ciphertext.length), ciphertext]) : ciphertext;
  const kdk = hmacOnce(sha, dHash, ct);
  const synthetic = rejectionPrf(kdk, 'message', k, k * 8);
  const lengths = rejectionPrf(kdk, 'length', 256, 2048);
  const maxSep = k - 2 - 8;
  let mask = maxSep;
  for (const s of [1, 2, 4, 8, 16]) mask |= mask >> s;
  let synthLen = 0;
  for (let i = 0; i < 128; i++) {
    const cand = ((lengths[2 * i] << 8) | lengths[2 * i + 1]) & mask;
    if (cand < maxSep) synthLen = cand;
  }
  return synthetic.subarray(k - synthLen);
}

function rsaCipher(op, data, format, type, passphrase, buffer, padding, oaepHash, oaepLabel) {
  const priv = op === 'privateDecrypt' || op === 'privateEncrypt';
  const d = keyFrom(data, format, type, passphrase, priv);
  if (d.kind !== 'rsa' && d.kind !== 'rsa-pss') throw errKeyType();
  if (d.kind === 'rsa-pss') throw errKeyType();
  const { k } = rsaInfo(d);
  const msg = bytes(buffer);
  let info;
  if (padding === RSA_PKCS1_OAEP_PADDING) {
    info = digestInfo(oaepHash === undefined ? 'sha1' : oaepHash);
    if (!info) throw errInvalidDigestUsed();
    if (info.xof) throw osslError('020000B5', 'rsa routines', 'invalid length', 'ERR_OSSL_RSA_INVALID_LENGTH');
  }
  const label = oaepLabel === undefined ? Buffer.alloc(0) : bytes(oaepLabel);
  switch (op) {
    case 'publicEncrypt':
    case 'privateEncrypt': {
      let em;
      if (padding === RSA_NO_PADDING) {
        if (msg.length < k) throw errTooSmall();
        if (msg.length > k) throw errTooLarge();
        em = msg;
      } else if (padding === RSA_PKCS1_OAEP_PADDING) {
        if (op === 'privateEncrypt') throw unknownPadding();
        em = oaepEncode(info, k, msg, label);
      } else if (padding === RSA_PKCS1_PADDING) {
        em = pkcs1Pad(k, msg, op === 'publicEncrypt' ? 2 : 1);
      } else {
        throw unknownPadding();
      }
      return rsaRaw(d, em, op === 'privateEncrypt');
    }
    default: {
      if (msg.length > k) throw errTooLarge();
      const ct = msg.length < k ? Buffer.concat([Buffer.alloc(k - msg.length), msg]) : msg;
      const em = rsaRaw(d, ct, op === 'privateDecrypt');
      if (padding === RSA_NO_PADDING) return em;
      if (padding === RSA_PKCS1_OAEP_PADDING) {
        if (op === 'publicDecrypt') throw unknownPadding();
        return Buffer.from(oaepDecode(info, k, em, label));
      }
      if (padding !== RSA_PKCS1_PADDING) throw unknownPadding();
      if (op === 'privateDecrypt') return Buffer.from(pkcs1Unpad2(d, k, em, msg));
      // publicDecrypt: block type 1.
      let i = 2;
      if (em[0] !== 0 || em[1] !== 1) {
        throw osslError('0200006A', 'rsa routines', 'block type is not 01', 'ERR_OSSL_RSA_BLOCK_TYPE_IS_NOT_01',
                        ['error:030000EA:digital envelope routines::provider signature failure',
                         'error:1C880004:Provider routines::RSA lib', 'error:02000072:rsa routines::padding check failed']);
      }
      while (i < em.length && em[i] === 0xff) i++;
      if (i >= em.length || em[i] !== 0 || i < 10) {
        throw osslError('02000071', 'rsa routines', 'null before block missing',
                        'ERR_OSSL_RSA_NULL_BEFORE_BLOCK_MISSING');
      }
      return Buffer.from(em.subarray(i + 1));
    }
  }
}

const unknownPadding = () => osslError('0200008E', 'rsa routines', 'unknown padding type',
                                       'ERR_OSSL_RSA_UNKNOWN_PADDING_TYPE');

const publicEncrypt = (...a) => rsaCipher('publicEncrypt', ...a);
const privateDecrypt = (...a) => rsaCipher('privateDecrypt', ...a);
const privateEncrypt = (...a) => rsaCipher('privateEncrypt', ...a);
const publicDecrypt = (...a) => rsaCipher('publicDecrypt', ...a);

// ── Signatures ──

// The byte length of an (EC)DSA key's order, for IEEE P1363 signatures.
function orderBytes(d) {
  if (d.kind === 'ec') return Math.ceil(curveById(d.pk.info().group).bits / 8);
  if (d.kind === 'dsa') return bnBytes(d.nums.q).length;
  return 0;
}

function derToP1363(sig, n) {
  const [r, s] = der.children(sig, der.whole(sig, 0x30));
  return Buffer.concat([bnBytes(der.uint(sig, r), n), bnBytes(der.uint(sig, s), n)]);
}

function p1363ToDer(sig, n) {
  if (sig.length !== 2 * n) return null;
  return der.seq(der.int(sig.subarray(0, n)), der.int(sig.subarray(n)));
}

// The salt length a PSS signature uses.
function pssSalt(d, info, saltLength, signing) {
  const { bits } = rsaInfo(d);
  const emLen = Math.ceil((bits - 1) / 8);
  const max = emLen - info.size - 2;
  if (saltLength === undefined) {
    if (d.kind === 'rsa-pss') return d.pss ? d.pss.saltLength : signing ? info.size : -1;
    return signing ? max : -1;
  }
  if (saltLength === RSA_PSS_SALTLEN_DIGEST) return info.size;
  if (saltLength === RSA_PSS_SALTLEN_MAX_SIGN) return signing ? max : -1;
  return saltLength;
}

// The digest a signature uses: the one asked for, the key's, or SHA-256.
function sigDigest(d, algorithm) {
  if (algorithm === undefined || algorithm === null) {
    if (d.kind === 'rsa-pss' && d.pss) return digestInfo(d.pss.hash);
    return digestInfo('sha256');
  }
  const info = digestInfo(algorithm);
  if (!info) throw invalidDigest(algorithm);
  if (d.kind === 'rsa-pss' && d.pss && info.name !== d.pss.hash) {
    throw osslError('1C8000AE', 'Provider routines', 'digest not allowed', 'ERR_OSSL_DIGEST_NOT_ALLOWED');
  }
  return info;
}

// X9.31 signatures (RSA_X931_PADDING), as OpenSSL's: 6B BB.. BA, the
// digest, its id, CC; the smaller of s and n - s.
const RSA_X931_PADDING = 5;
const x931Ids = { sha1: 0x33, sha256: 0x34, sha384: 0x36, sha512: 0x35 };
function x931Id(info) {
  const id = x931Ids[info.name];
  if (id === undefined) {
    throw osslError('1C8000AA', 'Provider routines', 'invalid x931 digest', 'ERR_OSSL_INVALID_X931_DIGEST');
  }
  return id;
}

function x931Sign(d, info, hash) {
  const id = x931Id(info);
  const { r, k } = rsaInfo(d);
  if (k < hash.length + 1) throw osslError('1C8000AB', 'Provider routines', 'key size too small', 'ERR_OSSL_KEY_SIZE_TOO_SMALL');
  const from = Buffer.concat([hash, Buffer.from([id])]);
  const j = k - from.length - 2;
  if (j < 0) throw errTooLarge(['error:1C880004:Provider routines::RSA lib']);
  const em = Buffer.alloc(k);
  let p = 0;
  if (j === 0) {
    em[p++] = 0x6a;
  } else {
    em[p++] = 0x6b;
    em.fill(0xbb, p, p + j - 1);
    p += j - 1;
    em[p++] = 0xba;
  }
  from.copy(em, p);
  em[p + from.length] = 0xcc;
  const sv = toBig(rsaRaw(d, em, true));
  const t = toBig(Buffer.from(r.n)) - sv;
  return fromBig(sv > t ? t : sv, k);
}

function x931Verify(d, info, hash, sig) {
  const id = x931Id(info);
  const { r, k } = rsaInfo(d);
  if (sig.length > k) return false;
  let m;
  try {
    m = toBig(rsaRaw(d, Buffer.concat([Buffer.alloc(k - sig.length), sig]), false));
  } catch {
    return false;
  }
  if ((m & 0xfn) !== 12n) m = toBig(Buffer.from(r.n)) - m;
  const b = fromBig(m, k);
  if (b.length !== k || (b[0] !== 0x6a && b[0] !== 0x6b)) return false;
  let p = 1, j;
  if (b[0] === 0x6b) {
    j = k - 3;
    let i = 0;
    for (; i < j; i++) {
      const c = b[p++];
      if (c === 0xba) break;
      if (c !== 0xbb) return false;
    }
    if (i === 0) return false;
    j -= i;
  } else {
    j = k - 2;
  }
  if (b[p + j] !== 0xcc || j < 1) return false;
  const data = b.subarray(p, p + j);
  return data[j - 1] === id && j - 1 === hash.length && data.subarray(0, j - 1).equals(hash);
}

function usesPss(d, padding) {
  if (d.kind === 'rsa-pss') return true;
  if (padding === RSA_PKCS1_PSS_PADDING) return true;
  if (padding === undefined || padding === RSA_PKCS1_PADDING) return false;
  throw osslError('1C8000A5', 'Provider routines', 'illegal or unsupported padding mode',
                  'ERR_OSSL_ILLEGAL_OR_UNSUPPORTED_PADDING_MODE');
}

// Sign a digest (or, for Ed25519, the message).
// The digests OpenSSL signs with, by key type.
const notAllowed = () => osslError('1C8000AE', 'Provider routines', 'digest not allowed', 'ERR_OSSL_DIGEST_NOT_ALLOWED');
const dsaDigests = new Set(['sha1', 'sha224', 'sha256', 'sha384', 'sha512', 'sha512-224', 'sha512-256', 'sha3-224',
                            'sha3-256', 'sha3-384', 'sha3-512']);
function checkSigDigest(d, info) {
  if ((d.kind === 'rsa' || d.kind === 'rsa-pss') && (info.xof || info.name.startsWith('blake2'))) throw notAllowed();
  if (d.kind === 'dsa' && !dsaDigests.has(info.name)) throw notAllowed();
  if (d.kind === 'ec' && info.xof) {
    throw osslError('1C80007A', 'Provider routines', 'invalid digest', 'ERR_OSSL_INVALID_DIGEST');
  }
}

// What PKCS#1 v1.5 signs: the DigestInfo, or (MD5+SHA-1) the bare digest.
// Mbed TLS makes it for its own digests; ours are given ready made.
// (OpenSSL writes SM3's as 1.2.156.10197.1.504, sm3WithRSAEncryption.)
const digestInfoOids = { 'sha512-224': '2.16.840.1.101.3.4.2.5', 'sha512-256': '2.16.840.1.101.3.4.2.6',
                         'sm3': '1.2.156.10197.1.504' };
function pkcs1Input(info, hash) {
  if (!info.js) return [info.name, hash];
  return ['none', der.seq(der.seq(der.oidBytes(digestInfoOids[info.name]), der.nul()), der.octets(hash))];
}

// RSASSA-PSS in JavaScript (RFC 8017 9.1), for the digests Mbed TLS has
// not, and an MGF1 digest other than the message's.
const needsJsPss = (d, info) => info.js || info.name === 'md5-sha1' ||
  (d.pss && d.pss.mgf1 && d.pss.mgf1 !== info.name);
const mgfInfo = (d, info) => (d.pss && d.pss.mgf1 ? digestInfo(d.pss.mgf1) : info);

function pssSignJs(d, info, hash, sLen) {
  const { bits, k } = rsaInfo(d);
  const emBits = bits - 1, emLen = Math.ceil(emBits / 8), hLen = info.size;
  if (emLen < hLen + sLen + 2) throw errTooLarge(['error:1C880004:Provider routines::RSA lib']);
  const salt = sLen ? Buffer.from(nx.randomBytes(sLen)) : Buffer.alloc(0);
  const H = digestOnce(info, Buffer.concat([Buffer.alloc(8), hash, salt]));
  const db = Buffer.alloc(emLen - hLen - 1);
  db[db.length - sLen - 1] = 1;
  salt.copy(db, db.length - sLen);
  const masked = xor(db, mgf1(mgfInfo(d, info), H, db.length));
  masked[0] &= 0xff >> (8 * emLen - emBits);
  const em = Buffer.concat([Buffer.alloc(k - emLen), masked, H, Buffer.from([0xbc])]);
  return rsaRaw(d, em, true);
}

function pssVerifyJs(d, info, hash, sig, sLen) {
  const { bits, k } = rsaInfo(d);
  const emBits = bits - 1, emLen = Math.ceil(emBits / 8), hLen = info.size;
  if (sig.length !== k || emLen < hLen + 2) return false;
  let m;
  try {
    m = rsaRaw(d, sig, false);
  } catch {
    return false;
  }
  if (emLen < k) {
    if (m[0] !== 0) return false;
    m = m.subarray(1);
  }
  if (m[emLen - 1] !== 0xbc) return false;
  const masked = m.subarray(0, emLen - hLen - 1), H = m.subarray(emLen - hLen - 1, emLen - 1);
  const top = 0xff >> (8 * emLen - emBits);
  if (masked[0] & ~top & 0xff) return false;
  const db = xor(masked, mgf1(mgfInfo(d, info), H, masked.length));
  db[0] &= top;
  let i = 0;
  while (i < db.length && db[i] === 0) i++;
  if (i >= db.length || db[i] !== 1) return false;
  const salt = db.subarray(i + 1);
  if (sLen >= 0 && salt.length !== sLen) return false;
  return digestOnce(info, Buffer.concat([Buffer.alloc(8), hash, salt])).equals(H);
}

function signHash(d, info, hash, padding, saltLength, dsaEnc) {
  checkSigDigest(d, info);
  switch (d.kind) {
    case 'rsa': case 'rsa-pss': {
      if (padding === RSA_X931_PADDING && d.kind === 'rsa') return x931Sign(d, info, Buffer.from(hash));
      if (usesPss(d, padding)) {
        const salt = pssSalt(d, info, saltLength, true);
        const { bits } = rsaInfo(d);
        if (salt < 0 || salt > Math.ceil((bits - 1) / 8) - info.size - 2) {
          throw errTooLarge(['error:1C880004:Provider routines::RSA lib']);
        }
        if (needsJsPss(d, info)) return pssSignJs(d, info, Buffer.from(hash), salt);
        const r = d.pk.sign(info.name, hash, 'pss', salt);
        if (typeof r === 'number') throw errTooLarge(['error:1C880004:Provider routines::RSA lib']);
        return Buffer.from(r);
      }
      const r = d.pk.sign(...pkcs1Input(info, hash), 'pkcs1');
      if (typeof r === 'number') {
        throw osslError('02000070', 'rsa routines', 'digest too big for rsa key',
                        'ERR_OSSL_RSA_DIGEST_TOO_BIG_FOR_RSA_KEY');
      }
      return Buffer.from(r);
    }
    case 'ec': {
      const r = d.pk.sign(info.name, hash, 'ecdsa');
      if (typeof r === 'number') throw new Error('Signing failed');
      const sig = Buffer.from(r);
      return dsaEnc === kSigEncP1363 ? derToP1363(sig, orderBytes(d)) : sig;
    }
    case 'dsa': {
      const sig = dsaSign(d, hash);
      return dsaEnc === kSigEncP1363 ? derToP1363(sig, orderBytes(d)) : sig;
    }
  }
  throw errKeyType();
}

function verifyHash(d, info, hash, sig, padding, saltLength, dsaEnc) {
  checkSigDigest(d, info);
  switch (d.kind) {
    case 'rsa': case 'rsa-pss': {
      if (padding === RSA_X931_PADDING && d.kind === 'rsa') return x931Verify(d, info, Buffer.from(hash), Buffer.from(sig));
      if (usesPss(d, padding)) {
        const salt = pssSalt(d, info, saltLength, false);
        if (needsJsPss(d, info)) return pssVerifyJs(d, info, Buffer.from(hash), Buffer.from(sig), salt);
        return d.pk.verify(info.name, hash, sig, 'pss', salt) === true;
      }
      const [name, input] = pkcs1Input(info, hash);
      return d.pk.verify(name, input, sig, 'pkcs1') === true;
    }
    case 'ec': case 'dsa': {
      let s = sig;
      if (dsaEnc === kSigEncP1363) {
        s = p1363ToDer(sig, orderBytes(d));
        if (!s) return false;
      }
      if (d.kind === 'dsa') return dsaVerify(d, hash, s);
      return d.pk.verify(info.name, hash, s, 'ecdsa') === true;
    }
  }
  throw errKeyType();
}

// DSA (FIPS 186-4), on the numbers.
function dsaZ(hash, q) {
  const n = bitLength(q);
  let z = toBig(hash);
  const hbits = hash.length * 8;
  if (hbits > n) z >>= BigInt(hbits - n);
  return z;
}

function dsaSign(d, hash) {
  const p = toBig(d.nums.p), q = toBig(d.nums.q), g = toBig(d.nums.g), x = toBig(d.nums.x);
  const z = dsaZ(hash, q);
  for (;;) {
    const k = (randomBig(bitLength(q) + 64) % (q - 1n)) + 1n;
    const r = modPow(g, k, p) % q;
    if (r === 0n) continue;
    const s = (modInv(k, q) * (z + x * r)) % q;
    if (s === 0n) continue;
    return der.seq(der.int(fromBig(r)), der.int(fromBig(s)));
  }
}

function dsaVerify(d, hash, sig) {
  try {
    const p = toBig(d.nums.p), q = toBig(d.nums.q), g = toBig(d.nums.g), y = toBig(d.nums.y);
    const [re, se] = der.children(sig, der.whole(sig, 0x30));
    const r = toBig(der.uint(sig, re)), s = toBig(der.uint(sig, se));
    if (r <= 0n || r >= q || s <= 0n || s >= q) return false;
    const w = modInv(s, q);
    const z = dsaZ(hash, q);
    const u1 = (z * w) % q, u2 = (r * w) % q;
    const v = ((modPow(g, u1, p) * modPow(y, u2, p)) % p) % q;
    return v === r;
  } catch {
    return false;
  }
}

const isEd = (d) => d.kind === 'ed25519' || d.kind === 'ed448';

function edSign(d, msg) {
  if (!d.raw.priv) throw errKeyType();
  return d.kind === 'ed25519' ? edwards().ed25519Sign(d.raw.priv, msg) : edwards().ed448Sign(d.raw.priv, msg);
}

function edVerify(d, msg, sig) {
  return d.kind === 'ed25519' ? edwards().ed25519Verify(d.raw.pub, msg, sig) : edwards().ed448Verify(d.raw.pub, msg, sig);
}

class SignBase {
  constructor() {
    this._info = null;
    this._d = null;
    hideFields(this);
  }

  init(algorithm) {
    const info = digestInfo(algorithm);
    if (!info) throw invalidDigest();
    this._info = info;
    this._d = newDigest(info);
  }

  update(data, enc) {
    if (this._d) this._d.update(input(data, enc));
  }

  _finish() {
    if (!this._d) throw codeError(Error, 'Not initialised', 'ERR_CRYPTO_INVALID_STATE');
    const hash = this._d.digest();
    this._d = null;
    return hash;
  }
}

const unsupportedOperation = () => codeError(Error, 'Unsupported crypto operation', 'ERR_CRYPTO_UNSUPPORTED_OPERATION');

class Sign extends SignBase {
  sign(data, format, type, passphrase, padding, saltLength, dsaEnc) {
    const d = keyFrom(data, format, type, passphrase, true);
    if (isEd(d)) throw unsupportedOperation();
    const hash = this._finish();
    if (d.kind === 'rsa-pss' && d.pss && this._info.name !== d.pss.hash) {
      throw osslError('1C8000AE', 'Provider routines', 'digest not allowed', 'ERR_OSSL_DIGEST_NOT_ALLOWED');
    }
    return signHash(d, this._info, hash, padding, saltLength, dsaEnc);
  }
}

class Verify extends SignBase {
  verify(data, format, type, passphrase, signature, padding, saltLength, dsaEnc) {
    const d = keyFrom(data, format, type, passphrase, false);
    if (isEd(d)) throw unsupportedOperation();
    const hash = this._finish();
    return verifyHash(d, this._info, hash, bytes(signature), padding, saltLength, dsaEnc);
  }
}

class SignJob extends CryptoJob {
  constructor(mode, signMode, keyData, keyFormat, keyType, passphrase, data, algorithm, saltLength, padding, dsaEnc,
              signature) {
    super(mode);
    this.signMode = signMode;
    this.key = keyFrom(keyData, keyFormat, keyType, passphrase, signMode === 0);
    if (isEd(this.key)) {
      if (algorithm !== undefined && algorithm !== null) {
        throw osslError('1C80007A', 'Provider routines', 'invalid digest', 'ERR_OSSL_INVALID_DIGEST');
      }
    } else if (algorithm !== undefined && algorithm !== null && !digestInfo(algorithm)) {
      throw invalidDigest(algorithm);
    }
    this.algorithm = algorithm;
    this.data = Buffer.from(bytes(data));
    Object.assign(this, { saltLength, padding, dsaEnc });
    this.signature = signature === undefined ? undefined : Buffer.from(bytes(signature));
  }

  work() {
    const d = this.key;
    if (isEd(d)) {
      if (this.signMode === 0) return abOf(edSign(d, this.data));
      return edVerify(d, this.data, this.signature);
    }
    if (d.kind === 'x25519' || d.kind === 'x448' || d.kind === 'dh') throw errKeyType();
    const info = sigDigest(d, this.algorithm);
    const hash = digestOnce(info, this.data);
    if (this.signMode === 0) {
      return abOf(signHash(d, info, hash, this.padding, this.saltLength, this.dsaEnc));
    }
    return verifyHash(d, info, hash, this.signature, this.padding, this.saltLength, this.dsaEnc);
  }
}

// ── Diffie-Hellman ──

// RFC 2409 and RFC 3526: 2^n - 2^(n-64) - 1 + 2^64 * (floor(2^(n-130) pi) + k).
const modpGroups = {
  modp1: [768, 149686n], modp2: [1024, 129093n], modp5: [1536, 741804n], modp14: [2048, 124476n],
  modp15: [3072, 1690314n], modp16: [4096, 240904n], modp17: [6144, 929484n], modp18: [8192, 4743158n],
};
let piCache = { bits: 0, value: 0n };

// pi * 2^bits, by Machin's formula.
function piScaled(bits) {
  if (piCache.bits >= bits) return piCache.value >> BigInt(piCache.bits - bits);
  const guard = 64;
  const one = 1n << BigInt(bits + guard);
  const arctanInv = (x) => {
    const xx = x * x;
    let term = one / x, sum = term, n = 1n, sign = -1n;
    while (term !== 0n) {
      term /= xx;
      n += 2n;
      sum += sign * (term / n);
      sign = -sign;
    }
    return sum;
  };
  const pi = (16n * arctanInv(5n) - 4n * arctanInv(239n)) >> BigInt(guard);
  piCache = { bits, value: pi };
  return pi;
}

function modpPrime(name) {
  const g = modpGroups[name];
  if (!g) return null;
  const [n, k] = g;
  const N = BigInt(n);
  const p = (1n << N) - (1n << (N - 64n)) - 1n + (1n << 64n) * (piScaled(n - 130) + k);
  return fromBig(p);
}

// DH_check's flags.
function dhCheck(p, g) {
  let flags = 0;
  const pb = bitLength(p);
  if (pb < 512) flags |= 0x80;
  if (pb > 10000) flags |= 0x100;
  if (g <= 1n || g >= p - 1n) flags |= 0x08;
  if (!isPrime(p)) flags |= 0x01;
  else if (!isPrime((p - 1n) / 2n)) flags |= 0x02;
  return flags;
}

function dhGeneratePrime(bits, g) {
  // A safe prime that suits the generator, as DH_generate_parameters does:
  // p % 24 == 23 for 2, p % 60 == 59 for 5, p % 12 == 11 otherwise.
  const [mod, rem] = g === 2n ? [24n, 23n] : g === 5n ? [60n, 59n] : [12n, 11n];
  for (;;) {
    const r = nx.bnGenPrime(bits, true);
    if (typeof r === 'number') throw new Error('DH parameter generation failed');
    const p = toBig(Buffer.from(r));
    if (p % mod === rem) return p;
  }
}

const dhModulusTooSmall = () => osslError('0280007E', 'Diffie-Hellman routines', 'modulus too small',
                                          'ERR_OSSL_DH_MODULUS_TOO_SMALL');

function dhPrivate(p) {
  const bits = bitLength(p) - 1;
  for (;;) {
    const x = randomBig(bits);
    if (x > 1n && x < p - 1n) return x;
  }
}

// The shared secret, padded to the prime's length.
function dhSecret(p, x, yPeer) {
  return fromBig(modPow(yPeer, x, p), bnBytes(fromBig(p)).length);
}

function dhCheckPublic(p, y) {
  if (y > p) return 'type';
  const r = y % p;
  if (r <= 1n) return 'small';
  if (r >= p - 1n) return 'large';
  return null;
}

class DiffieHellmanBase {
  _setup(p, g) {
    this._p = p;
    this._g = g;
    this._x = null;
    this._y = null;
    this._verifyError = dhCheck(p, g);
    hideFields(this);
    // Node's handle has it as a getter of its own.
    Object.defineProperty(this, 'verifyError', { get() { return this._verifyError; }, enumerable: true });
  }

  generateKeys() {
    if (this._x === null) this._x = dhPrivate(this._p);
    this._y = modPow(this._g, this._x, this._p);
    return fromBig(this._y);
  }

  computeSecret(key) {
    if (this._x === null) throw codeError(Error, 'No private key - did you forget to generate one?',
                                          'ERR_CRYPTO_INVALID_STATE');
    const y = toBig(bytes(key));
    const bad = dhCheckPublic(this._p, y);
    if (bad === 'small') throw codeError(RangeError, 'Supplied key is too small', 'ERR_CRYPTO_INVALID_KEYLEN');
    if (bad === 'large') throw codeError(RangeError, 'Supplied key is too large', 'ERR_CRYPTO_INVALID_KEYLEN');
    if (bad === 'type') throw codeError(RangeError, 'Unspecified validation error', 'ERR_CRYPTO_INVALID_KEYTYPE');
    return dhSecret(this._p, this._x, y);
  }

  getPrime() {
    return fromBig(this._p);
  }

  getGenerator() {
    return fromBig(this._g);
  }

  getPublicKey() {
    if (this._y === null) throw codeError(Error, 'No public key - did you forget to generate one?',
                                          'ERR_CRYPTO_INVALID_STATE');
    return fromBig(this._y);
  }

  getPrivateKey() {
    if (this._x === null) throw codeError(Error, 'No private key - did you forget to generate one?',
                                          'ERR_CRYPTO_INVALID_STATE');
    return fromBig(this._x);
  }

  setPublicKey(key) {
    this._y = toBig(bytes(key));
  }

  setPrivateKey(key) {
    this._x = toBig(bytes(key));
    this._y = modPow(this._g, this._x, this._p);
  }
}

class DiffieHellman extends DiffieHellmanBase {
  constructor(sizeOrKey, generator) {
    super();
    const g = typeof generator === 'number' ? BigInt(generator) : toBig(bytes(generator));
    if (typeof sizeOrKey === 'number') {
      if (sizeOrKey < 2 || g < 2n) throw dhModulusTooSmall();
      if (sizeOrKey < 512) throw codeError(TypeError, 'Invalid DH parameters', 'ERR_INVALID_ARG_VALUE');
      this._setup(dhGeneratePrime(sizeOrKey, g), g);
      return;
    }
    if (g < 2n) throw osslError('02800065', 'Diffie-Hellman routines', 'bad generator', 'ERR_OSSL_DH_BAD_GENERATOR');
    this._setup(toBig(bytes(sizeOrKey)), g);
  }
}

class DiffieHellmanGroup extends DiffieHellmanBase {
  constructor(name) {
    super();
    const p = modpPrime(name);
    if (!p) throw codeError(Error, 'Unknown DH group', 'ERR_CRYPTO_UNKNOWN_DH_GROUP');
    this._setup(toBig(p), 2n);
    this._verifyError = 0;
  }
}

// ── ECDH ──

// Mbed TLS's curves, or the rest of OpenSSL's in JavaScript (ids from 100).
let ecjsMod;
const ecjs = () => (ecjsMod ??= require('internal/crypto_ecjs'));
const ecMul = (id, scalar, point) => (id >= 100 ? ecjs().ecMul(id, scalar, point) : nx.ecMul(id, scalar, point));
const pkGenEc = (id) => (id >= 100 ? ecjs().pkGenEc(id) : nx.pkGenEc(id));
function ecPoint(id, point, form) {
  if (id >= 100) return ecjs().ecPoint(id, point, form);
  // Mbed TLS reads compressed points only where p = 3 mod 4.
  const r = nx.ecPoint(id, point, form);
  if (typeof r !== 'number') return r;
  const full = ecjs().decompressNative(id, point);
  return full ? nx.ecPoint(id, full, form) : r;
}

const invalidCurve = () => codeError(TypeError, 'Invalid EC curve name', 'ERR_CRYPTO_INVALID_CURVE');
const failedPoint = () => codeError(Error, 'Failed to convert Buffer to EC_POINT', 'ERR_CRYPTO_OPERATION_FAILED');

// A point as POINT_CONVERSION_* asks for it.
function pointAs(c, point, form) {
  if (form === 2 || (form === 6 && c.js)) {
    const r = ecPoint(c.id, point, c.js ? form : true);
    if (typeof r === 'number') throw failedPoint();
    return Buffer.from(r);
  }
  const p = Buffer.from(point);
  if (form === 6) {
    const out = Buffer.from(p);
    out[0] = 6 | (p[2 * fieldBytes(c)] & 1);
    return out;
  }
  return p;
}

// A point in any form, uncompressed, or null.
function readPoint(c, buf) {
  const b0 = buf[0];
  let pt = Buffer.from(buf);
  if (b0 === 6 || b0 === 7) {
    pt = Buffer.from(buf);
    pt[0] = 4;
  }
  const r = ecPoint(c.id, c.js ? buf : pt, false);
  return typeof r === 'number' ? null : Buffer.from(r);
}

class ECDH {
  constructor(curve) {
    const c = curveByName(curve);
    if (!c) throw invalidCurve();
    this._c = c;
    this._d = null;
    this._q = null;
    hideFields(this);
  }

  generateKeys() {
    const pk = pkGenEc(this._c.id);
    if (typeof pk === 'number') throw new Error('Failed to generate key');
    const e = pk.ec();
    this._d = Buffer.from(e.d);
    this._q = Buffer.from(e.point);
  }

  computeSecret(key) {
    if (this._d === null) throw codeError(RangeError, 'Invalid key pair', 'ERR_CRYPTO_INVALID_KEYPAIR');
    const pt = readPoint(this._c, bytes(key));
    if (!pt) return 'ERR_CRYPTO_ECDH_INVALID_PUBLIC_KEY';
    const r = ecMul(this._c.id, this._d, pt);
    if (typeof r === 'number') return 'ERR_CRYPTO_ECDH_INVALID_PUBLIC_KEY';
    const len = fieldBytes(this._c);
    return Buffer.from(r).subarray(1, 1 + len);
  }

  getPublicKey(form) {
    if (this._q === null) throw codeError(Error, 'Failed to get ECDH public key', 'ERR_CRYPTO_OPERATION_FAILED');
    return pointAs(this._c, this._q, form);
  }

  getPrivateKey() {
    if (this._d === null) throw codeError(Error, 'Failed to get ECDH private key', 'ERR_CRYPTO_OPERATION_FAILED');
    // The number's own bytes (BN_num_bytes), as Node's.
    return bnBytes(this._d);
  }

  setPublicKey(key) {
    const pt = readPoint(this._c, bytes(key));
    if (!pt) throw failedPoint();
    this._q = pt;
  }

  setPrivateKey(key) {
    const d = bytes(key);
    const q = d.length > Math.ceil(this._c.bits / 8) ? -1 : ecMul(this._c.id, d, null);
    if (typeof q === 'number') {
      throw codeError(RangeError, 'Private key is not valid for specified curve.', 'ERR_CRYPTO_INVALID_KEYTYPE');
    }
    this._d = Buffer.from(d);
    this._q = Buffer.from(q);
  }
}

function ECDHConvertKey(key, curve, form) {
  const c = curveByName(curve);
  if (!c) throw invalidCurve();
  const pt = readPoint(c, bytes(key));
  if (!pt) throw failedPoint();
  return pointAs(c, pt, form);
}

// The secret of a private key and a public one (crypto.diffieHellman and
// Web Crypto's deriveBits).
function deriveSecret(priv, pub) {
  switch (priv.kind) {
    case 'ec': {
      const a = priv.pk.ec(), bq = pub.pk.ec();
      if (a.group !== bq.group) throw errMismatch();
      const c = curveById(a.group);
      const r = ecMul(a.group, a.d, bq.point);
      if (typeof r === 'number') throw new Error('Failed to derive the shared secret');
      const len = fieldBytes(c);
      return Buffer.from(r).subarray(1, 1 + len);
    }
    case 'x25519': case 'x448': {
      const id = priv.kind === 'x25519' ? X25519_ID : X448_ID;
      const r = nx.ecMul(id, priv.raw.priv, pub.raw.pub);
      if (typeof r === 'number') throw new Error('Failed to derive the shared secret');
      const out = Buffer.from(r);
      if (out.every((x) => x === 0)) {
        throw osslError('1C8000C3', 'Provider routines', 'failed during derivation',
                        'ERR_OSSL_FAILED_DURING_DERIVATION');
      }
      return out;
    }
    case 'dh': {
      const p = toBig(priv.nums.p);
      if (Buffer.compare(bnBytes(priv.nums.p), bnBytes(pub.nums.p)) !== 0 ||
          Buffer.compare(bnBytes(priv.nums.g), bnBytes(pub.nums.g)) !== 0) throw errMismatch();
      return dhSecret(p, toBig(priv.nums.x), toBig(pub.nums.y));
    }
  }
  throw errKeyType();
}

function statelessDH(privHandle, pubHandle) {
  return deriveSecret(dataOf(privHandle), dataOf(pubHandle));
}

// Node's order: the public key, then the private one.
class ECDHBitsJob extends CryptoJob {
  constructor(mode, pubHandle, privHandle) {
    super(mode);
    this.priv = dataOf(privHandle);
    this.pub = dataOf(pubHandle);
  }

  work() {
    return abOf(deriveSecret(this.priv, this.pub));
  }
}

class DHBitsJob extends ECDHBitsJob {}

// ── Key pair generation ──

class KeyPairGenJob extends CryptoJob {
  constructor(mode, enc) {
    super(mode);
    const [pubFormat, pubType, privFormat, privType, cipher, passphrase] = enc;
    if (cipher !== undefined && cipher !== null) cipherHelpers.canonical(cipher);
    this.enc = { pubFormat, pubType, privFormat, privType, cipher, passphrase };
  }

  work() {
    const priv = this.generate();
    const pub = publicOf(priv);
    const e = this.enc;
    const one = (d, format, type, isPublic) => {
      if (format === undefined) return handleOf(d);
      if (format === kKeyFormatJWK) return handleOf(d).exportJwk({}, false);
      return isPublic ? exportPublic(d, format, type) : exportPrivate(d, format, type, e.cipher, e.passphrase);
    };
    return [one(pub, e.pubFormat, e.pubType, true), one(priv, e.privFormat, e.privType, false)];
  }
}

class RsaKeyPairGenJob extends KeyPairGenJob {
  constructor(mode, variant, modulusLength, publicExponent, ...rest) {
    const pss = variant === 1;
    super(mode, pss ? rest.slice(3) : rest);
    this.bits = modulusLength;
    this.e = publicExponent;
    this.pss = null;
    if (pss) {
      const [hash, mgf1, saltLength] = rest;
      if (hash !== undefined || mgf1 !== undefined || saltLength !== undefined) {
        const h = hash === undefined ? 'sha1' : digestInfo(hash)?.name;
        const m = mgf1 === undefined ? h : digestInfo(mgf1)?.name;
        if (!h) throw invalidDigest(hash);
        if (!m) throw invalidDigest(mgf1);
        this.pss = { hash: h, mgf1: m, saltLength: saltLength === undefined ? digestInfo(h).size : saltLength };
      }
    }
    this.kind = pss ? 'rsa-pss' : 'rsa';
  }

  generate() {
    if (this.bits < 512) throw new Error('error:1C8000AB:Provider routines::key size too small');
    if (this.e < 3 || !(this.e & 1)) throw new Error('error:020000B2:rsa routines::pub exponent out of range');
    // Mbed TLS makes even sizes from 1024 bits; OpenSSL any from 512.
    const pk = this.bits >= 1024 && !(this.bits & 1) ? nx.pkGenRsa(this.bits, this.e) : rsaKeyOfSize(this.bits, this.e);
    if (typeof pk === 'number') throw new Error('error:1C8000AB:Provider routines::key size too small');
    const d = pkData(kKeyTypePrivate, this.kind, pk);
    d.pss = this.pss;
    return d;
  }
}

class EcKeyPairGenJob extends KeyPairGenJob {
  constructor(mode, curve, paramEncoding, ...enc) {
    super(mode, enc);
    this.c = curveByName(curve, true);
    if (!this.c) throw invalidCurve();
  }

  generate() {
    const pk = pkGenEc(this.c.id);
    if (typeof pk === 'number') throw new Error('Failed to generate key');
    return pkData(kKeyTypePrivate, 'ec', pk);
  }
}

class NidKeyPairGenJob extends KeyPairGenJob {
  constructor(mode, id, ...enc) {
    super(mode, enc);
    this.kind = { 1087: 'ed25519', 1088: 'ed448', 1034: 'x25519', 1035: 'x448' }[id];
  }

  generate() {
    const len = { ed25519: 32, ed448: 57, x25519: 32, x448: 56 }[this.kind];
    const d = rawData(kKeyTypePrivate, this.kind, Buffer.from(nx.randomBytes(len)));
    if (!d) throw errKeyType();
    return d;
  }
}

class DhKeyPairGenJob extends KeyPairGenJob {
  constructor(mode, groupOrPrime, generator, ...enc) {
    super(mode, enc);
    if (typeof groupOrPrime === 'string') {
      const p = modpPrime(groupOrPrime);
      if (!p) throw codeError(Error, 'Unknown DH group', 'ERR_CRYPTO_UNKNOWN_DH_GROUP');
      this.p = toBig(p);
      this.g = 2n;
    } else {
      this.g = BigInt(generator);
      if (typeof groupOrPrime === 'number') this.primeBits = groupOrPrime;
      else this.p = toBig(bytes(groupOrPrime));
    }
  }

  generate() {
    if (this.p === undefined) {
      if (this.primeBits < 512) throw dhModulusTooSmall();
      this.p = dhGeneratePrime(this.primeBits, this.g);
    }
    const x = dhPrivate(this.p);
    const d = new KeyData(kKeyTypePrivate, 'dh');
    d.nums = { p: fromBig(this.p), g: fromBig(this.g), x: fromBig(x), y: fromBig(modPow(this.g, x, this.p)) };
    return d;
  }
}

class DsaKeyPairGenJob extends KeyPairGenJob {
  constructor(mode, modulusLength, divisorLength, ...enc) {
    super(mode, enc);
    this.L = modulusLength;
    this.N = divisorLength === undefined || divisorLength < 0 ? 224 : divisorLength;
  }

  generate() {
    const L = this.L, N = this.N;
    if (L < 512 || N < 160 || N >= L) throw new Error('error:0A000071:dsa routines::bad ffc parameters');
    const q = toBig(Buffer.from(nx.bnGenPrime(N, false)));
    const top = 1n << BigInt(L - 1);
    let p;
    for (;;) {
      const X = randomBig(L) | top;
      p = X - (X % (2n * q)) + 1n;
      if (p >= top && isPrime(p)) break;
    }
    const e = (p - 1n) / q;
    let g = 1n;
    for (let h = 2n; g === 1n; h++) g = modPow(h, e, p);
    const x = (randomBig(N + 64) % (q - 1n)) + 1n;
    const d = new KeyData(kKeyTypePrivate, 'dsa');
    d.nums = { p: fromBig(p), q: fromBig(q), g: fromBig(g), x: fromBig(x), y: fromBig(modPow(g, x, p)) };
    return d;
  }
}

// ── Web Crypto ──

const kWebCryptoCipherEncrypt = 0;

function aesCtr(key, counter, length, data) {
  const h = nx.cipherNew('aes', 1, true, key, null, -1);
  h.setPadding(false);
  const blocks = Math.ceil(data.length / 16);
  const ctr = Buffer.from(counter);
  const L = BigInt(length);
  const mask = (1n << L) - 1n;
  const base = toBig(ctr);
  const low = base & mask, high = base & ~mask;
  if (BigInt(blocks) > (1n << L)) throw new Error('The counter would wrap');
  const stream = Buffer.alloc(blocks * 16);
  for (let i = 0; i < blocks; i++) {
    const c = high | ((low + BigInt(i)) & mask);
    fromBig(c, 16).copy(stream, i * 16);
  }
  const ks = Buffer.from(h.update(stream));
  return Buffer.from(data.map((x, i) => x ^ ks[i]));
}

class AESCipherJob extends CryptoJob {
  constructor(mode, cipherMode, handle, data, variant, iv, tagOrLength, additionalData) {
    super(mode);
    this.encrypt = cipherMode === kWebCryptoCipherEncrypt;
    this.key = Buffer.from(dataOf(handle).secret);
    this.data = Buffer.from(bytes(data));
    this.variant = variant;
    this.iv = iv === undefined ? undefined : Buffer.from(bytes(iv));
    this.extra = tagOrLength;
    this.aad = additionalData === undefined ? undefined : Buffer.from(bytes(additionalData));
  }

  work() {
    const bits = this.key.length * 8;
    const kind = Math.floor(this.variant / 3);   // 0 CTR, 1 CBC, 2 GCM, 3 KW
    if (kind === 0) return abOf(aesCtr(this.key, this.iv, this.extra, this.data));
    if (kind === 1) {
      const out = cipherHelpers.run(`aes-${bits}-cbc`, this.key, this.iv, this.data, this.encrypt);
      if (!out) throw new Error('Cipher job failed');
      return abOf(out);
    }
    if (kind === 3) {
      const h = nx.cipherNew('aes', 11, this.encrypt, this.key, Buffer.alloc(8, 0xa6), -1);
      const a = h.update(this.data);
      if (typeof a === 'number') throw new Error('Cipher job failed');
      const f = h.final();
      if (typeof f === 'number') throw new Error('Cipher job failed');
      return abOf(Buffer.concat([Buffer.from(a), Buffer.from(f)]));
    }
    // GCM
    const tagLen = this.encrypt ? this.extra : bytes(this.extra).length;
    const h = nx.cipherNew('aes', 9, this.encrypt, this.key, this.iv, tagLen);
    if (typeof h === 'number') throw new Error('Cipher job failed');
    if (this.aad) h.setAAD(this.aad, -1);
    if (!this.encrypt) h.setTag(bytes(this.extra));
    const a = h.update(this.data);
    if (typeof a === 'number') throw new Error('Cipher job failed');
    const f = h.final();
    if (typeof f === 'number') throw new Error('Cipher job failed');
    const out = Buffer.concat([Buffer.from(a), Buffer.from(f)]);
    if (!this.encrypt) return abOf(out);
    return abOf(Buffer.concat([out, Buffer.from(h.getTag()).subarray(0, tagLen)]));
  }
}

class RSACipherJob extends CryptoJob {
  constructor(mode, cipherMode, handle, data, variant, hash, label) {
    super(mode);
    this.encrypt = cipherMode === kWebCryptoCipherEncrypt;
    this.key = dataOf(handle);
    this.data = Buffer.from(bytes(data));
    this.hash = hash;
    this.label = label === undefined ? undefined : Buffer.from(bytes(label));
  }

  work() {
    const op = this.encrypt ? 'publicEncrypt' : 'privateDecrypt';
    return abOf(rsaCipher(op, handleOf(this.key), undefined, undefined, undefined, this.data,
                          RSA_PKCS1_OAEP_PADDING, this.hash, this.label));
  }
}

class HmacJob extends CryptoJob {
  constructor(mode, signMode, hash, handle, data, signature) {
    super(mode);
    this.info = digestInfo(hash);
    if (!this.info) throw invalidDigest(hash);
    this.signMode = signMode;
    this.key = Buffer.from(dataOf(handle).secret);
    this.data = Buffer.from(bytes(data));
    this.signature = signature === undefined ? undefined : Buffer.from(bytes(signature));
  }

  work() {
    const mac = hmacOnce(this.info, this.key, this.data);
    if (this.signMode === 0) return abOf(mac);
    return mac.length === this.signature.length && b.timingSafeEqual(mac, this.signature);
  }
}

// Web Crypto's exports: raw (EC and OKP points), SPKI and PKCS#8, as DER.
function webExport(d, format) {
  switch (format) {
    case 0: {
      if (d.kind === 'ec') return abOf(Buffer.from(d.pk.ec().point));
      if (d.raw) return abOf(d.raw.pub);
      if (d.secret) return abOf(d.secret);
      break;
    }
    case 1: return abOf(pkcs8Of(d));
    case 2: return abOf(spkiOf(publicOf(d)));
  }
  throw new Error('Unrecognized or unsupported export format');
}

class KeyExportJob extends CryptoJob {
  constructor(mode, format, handle) {
    super(mode);
    this.format = format;
    this.key = dataOf(handle);
  }

  work() {
    if (this.format === 1 && this.key.type !== kKeyTypePrivate) throw new Error('Invalid key type');
    if (this.format === 2 && this.key.type !== kKeyTypePublic) throw new Error('Invalid key type');
    if (this.key.kind === 'rsa-pss' && this.format !== 0) {
      // Web Crypto's RSA keys are plain RSA keys.
      const plain = new KeyData(this.key.type, 'rsa');
      plain.pk = this.key.pk;
      return webExport(plain, this.format);
    }
    return webExport(this.key, this.format);
  }
}

class RSAKeyExportJob extends KeyExportJob {}
class ECKeyExportJob extends KeyExportJob {}
class DHKeyExportJob extends KeyExportJob {}

// ── SPKAC (Netscape signed public key and challenge) ──

function readSpkac(buf) {
  try {
    const text = bytes(buf).toString('latin1').replace(/\s+/g, '');
    const derBytes = Buffer.from(text, 'base64');
    const top = der.whole(derBytes, 0x30);
    const [pkac, alg, sig] = der.children(derBytes, top);
    const [spki, challenge] = der.children(derBytes, pkac);
    return { derBytes, pkac, alg, sig, spki, challenge };
  } catch {
    return null;
  }
}

function certExportPublicKey(buf) {
  const s = readSpkac(buf);
  if (!s) return undefined;
  try {
    const d = parsePublicOrPrivate(Buffer.from(der.raw(s.derBytes, s.spki)), 0, 2);
    return Buffer.from(exportPublic(d, 1, 2));
  } catch {
    return undefined;
  }
}

function certExportChallenge(buf) {
  const s = readSpkac(buf);
  if (!s) return undefined;
  return Buffer.from(der.content(s.derBytes, s.challenge));
}

const sigAlgs = {
  '1.2.840.113549.1.1.4': ['md5', 'pkcs1'], '1.2.840.113549.1.1.5': ['sha1', 'pkcs1'],
  '1.2.840.113549.1.1.14': ['sha224', 'pkcs1'], '1.2.840.113549.1.1.11': ['sha256', 'pkcs1'],
  '1.2.840.113549.1.1.12': ['sha384', 'pkcs1'], '1.2.840.113549.1.1.13': ['sha512', 'pkcs1'],
  '1.2.840.10045.4.1': ['sha1', 'ecdsa'], '1.2.840.10045.4.3.1': ['sha224', 'ecdsa'],
  '1.2.840.10045.4.3.2': ['sha256', 'ecdsa'], '1.2.840.10045.4.3.3': ['sha384', 'ecdsa'],
  '1.2.840.10045.4.3.4': ['sha512', 'ecdsa'], '1.3.101.112': [null, 'ed25519'],
  '1.3.101.113': [null, 'ed448'],
  '1.2.840.10040.4.3': ['sha1', 'dsa'], '2.16.840.1.101.3.4.3.2': ['sha256', 'dsa'],
};

// Is `sig` the signature of `tbs` by key d, under the algorithm `algEl`?
function verifySigned(d, buf, algEl, tbs, sig) {
  const parts = der.children(buf, algEl);
  const oid = der.oid(buf, parts[0]);
  if (oid === '1.2.840.113549.1.1.10') {
    const pss = readPssParamsAt(buf, parts[1]);
    const info = digestInfo(pss.hash);
    const plain = new KeyData(d.type, 'rsa');
    plain.pk = d.pk;
    return verifyHash(plain, info, digestOnce(info, tbs), sig, RSA_PKCS1_PSS_PADDING, pss.saltLength, 0);
  }
  const a = sigAlgs[oid];
  if (!a) return false;
  if (a[1] === 'ed25519' || a[1] === 'ed448') return d.kind === a[1] && edVerify(d, tbs, sig);
  const info = digestInfo(a[0]);
  try {
    return verifyHash(d, info, digestOnce(info, tbs), sig, RSA_PKCS1_PADDING, undefined, 0);
  } catch {
    return false;
  }
}

function readPssParamsAt(buf, el) {
  const out = { hash: 'sha1', saltLength: 20 };
  if (!el || el.tag !== 0x30) return out;
  for (const c of der.children(buf, el)) {
    const inner = der.read(buf, c.start, c.end);
    if (c.tag === 0xa0) {
      const oid = der.oid(buf, der.children(buf, inner)[0]);
      out.hash = Object.keys(keys.hashOids).find((k) => keys.hashOids[k] === oid) || 'sha1';
    } else if (c.tag === 0xa2) {
      out.saltLength = der.small(buf, inner);
    }
  }
  return out;
}

function certVerifySpkac(buf) {
  const s = readSpkac(buf);
  if (!s) return false;
  try {
    const d = parsePublicOrPrivate(Buffer.from(der.raw(s.derBytes, s.spki)), 0, 2);
    const sig = s.derBytes.subarray(s.sig.start + 1, s.sig.end);
    return verifySigned(d, s.derBytes, s.alg, der.raw(s.derBytes, s.pkac), sig);
  } catch {
    return false;
  }
}

function getCurves() {
  return curves.map((c) => c.name).sort();
}

function parseX509(buf) {
  return require('internal/crypto_x509h').parseX509(buf);
}

module.exports = {
  publicEncrypt, privateDecrypt, privateEncrypt, publicDecrypt, Sign, Verify, SignJob, DiffieHellman,
  DiffieHellmanGroup, ECDH, ECDHConvertKey, statelessDH, ECDHBitsJob, DHBitsJob, RsaKeyPairGenJob,
  EcKeyPairGenJob, NidKeyPairGenJob, DhKeyPairGenJob, DsaKeyPairGenJob, AESCipherJob, RSACipherJob, HmacJob,
  RSAKeyExportJob, ECKeyExportJob, DHKeyExportJob, certExportPublicKey, certExportChallenge, certVerifySpkac,
  getCurves, parseX509, verifySigned, modpPrime,
};
