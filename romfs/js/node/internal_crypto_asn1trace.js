'use strict';

// OpenCodeNX: what OpenSSL says of a private key it won't read, as Node
// passes it on in opensslErrorStack: the errors its ASN.1 decoder
// (crypto/asn1/tasn_dec.c, run on the same templates) and then its key
// decoders raise, newest first, for the structures it tries (PKCS#8's
// PrivateKeyInfo, then the key type's own). Where that can't be told from
// the encoding alone (an explicit curve, an RSA key that reads but doesn't
// add up) the caller keeps its own error.

const asn1 = (hex, reason) => `error:${hex}:asn1 encoding routines::${reason}`;
const N = asn1('0688010A', 'nested asn1 error');
const BAD_HEADER = asn1('06800066', 'bad object header');
const TOO_LONG = asn1('0680009B', 'too long');
const HEADER_TOO_LONG = asn1('0680007B', 'header too long');
const WRONG_TAG = asn1('068000A8', 'wrong tag');
const FIELD_MISSING = asn1('06800079', 'field missing');
const NOT_CONSTRUCTED = asn1('06800095', 'sequence not constructed');
const LENGTH_MISMATCH = asn1('06800094', 'sequence length mismatch');
const MISSING_EOC = asn1('06800089', 'missing eoc');
const UNSUPPORTED = 'error:1E08010C:DECODER routines::unsupported';
const EC_LIB = 'error:08080010:elliptic curve routines::EC lib';
const DSA_LIB = 'error:0508000A:dsa routines::DSA lib';
const PKCS12_DECODE = 'error:11800065:PKCS12 routines::decode error';

class Unknown extends Error {}

// ASN1_get_object: the header at p, with max bytes there.
function header(b, p, max) {
  const omax = max, p0 = p;
  const cons = (b[p] & 0x20) !== 0, cls = b[p] & 0xc0;
  let tag = b[p] & 0x1f;
  if (tag === 0x1f) {
    p++;
    if (--max === 0) return { err: HEADER_TOO_LONG };
    let l = 0;
    while (b[p] & 0x80) {
      l = l * 128 + (b[p++] & 0x7f);
      if (--max === 0 || l > (0x7fffffff >> 7)) return { err: HEADER_TOO_LONG };
    }
    tag = l * 128 + (b[p++] & 0x7f);
    if (--max === 0) return { err: HEADER_TOO_LONG };
  } else {
    p++;
    if (--max === 0) return { err: HEADER_TOO_LONG };
  }
  if (max-- < 1) return { err: HEADER_TOO_LONG };
  let len = 0, inf = false;
  if (b[p] === 0x80) {
    inf = true;
    p++;
  } else {
    let i = b[p] & 0x7f;
    if (b[p++] & 0x80) {
      if (max < i) return { err: HEADER_TOO_LONG };
      while (i > 0 && b[p] === 0) {
        p++;
        i--;
      }
      // A long's worth at most, and no more than LONG_MAX (only how it
      // compares with what's there matters, so a double will do).
      if (i > 8 || (i === 8 && b[p] & 0x80)) return { err: HEADER_TOO_LONG };
      while (i > 0) {
        len = len * 256 + b[p++];
        i--;
      }
    } else {
      len = i;
    }
  }
  if (inf && !cons) return { err: HEADER_TOO_LONG };
  if (len > omax - (p - p0)) return { err: TOO_LONG };
  return { tag, cls, cons, len, inf, start: p, end: p + len };
}

// The items and templates of OpenSSL's ASN.1 tables (ASN1_ITEM and
// ASN1_TEMPLATE) for the structures tried. A primitive's c names the rules
// its contents go by: int (ASN1_INTEGER), int32 (INT32), bn (BIGNUM).
const ANY_T = -4, OTHER = -3;
const prim = (utype, c = '') => ({ type: 'prim', utype, c });
const INTEGER = prim(2, 'int'), INT32 = prim(2, 'int32'), BIGNUM = prim(2, 'bn');
const OCTETS = prim(4), OBJECT = prim(6), NUL = prim(5), BITS = prim(3), ANY = prim(ANY_T);
const seq = (fields, post) => ({ type: 'seq', fields, post });
const choice = (options) => ({ type: 'choice', options });
const tpl = (item, o = {}) => ({ item, ...o });

const TOO_SMALL = asn1('068000E0', 'too small');
const NO_MATCHING_CHOICE = asn1('0680008F', 'no matching choice type');
const EXPLICIT_NOT_CONSTRUCTED = asn1('06800078', 'explicit tag not constructed');
const EXPLICIT_LENGTH_MISMATCH = asn1('06800077', 'explicit length mismatch');
const TYPE_NOT_PRIMITIVE = asn1('068000C3', 'type not primitive');
const INVALID_OBJECT = asn1('068000D8', 'invalid object encoding');
const NULL_LENGTH = asn1('06800090', 'null is wrong length');
const STRING_TOO_SHORT = asn1('06800098', 'string too short');
const BITS_LEFT = asn1('068000DC', 'invalid bit string bits left');
const ZERO_CONTENT = asn1('068000DE', 'illegal zero content');
const PADDING = asn1('068000DD', 'illegal padding');
const AUX = asn1('06800064', 'aux error');
const TOO_LARGE = asn1('068000DF', 'too large');
const BOOLEAN_LENGTH = asn1('0680006A', 'boolean is wrong length');
const TYPE_NOT_CONSTRUCTED = asn1('0680009C', 'type not constructed');
const UNEXPECTED_EOC = asn1('0680009F', 'unexpected eoc');
const UTCTIME_SHORT = asn1('068000E9', 'utctime is too short');
const GENERALIZEDTIME_SHORT = asn1('068000E8', 'generalizedtime is too short');
const UNIVERSALSTRING_LENGTH = asn1('068000D7', 'universalstring is wrong length');
const BMPSTRING_LENGTH = asn1('068000D6', 'bmpstring is wrong length');

// asn1_check_tlen: the header, or why not.
function checkTlen(b, p, len, tag, cls, opt) {
  const h = header(b, p, len);
  if (h.err) return { err: [BAD_HEADER, h.err] };
  if (tag >= 0 && (h.tag !== tag || h.cls !== cls)) return opt ? { absent: true } : { err: [WRONG_TAG] };
  return { h };
}

// c2i_ibuf's checks on an INTEGER's contents.
function ibuf(c) {
  return ibufLength(c).err || null;
}

// c2i_ibuf: the contents' length less any padding, or why they won't do.
function ibufLength(c) {
  if (!c.length) return { err: ZERO_CONTENT };
  if (c.length === 1) return { n: 1 };
  const neg = c[0] & 0x80;
  let pad = 0;
  if (c[0] === 0) {
    pad = 1;
  } else if (c[0] === 0xff) {
    for (let i = 1; i < c.length; i++) pad |= c[i];
    pad = pad ? 1 : 0;
  }
  return pad && neg === (c[1] & 0x80) ? { err: PADDING } : { n: c.length - pad };
}

// asn1_ex_c2i: null if the contents do for the type, else the reason.
function c2i(c, utype, kind) {
  switch (utype) {
    case 1: if (c.length !== 1) return BOOLEAN_LENGTH; break;
    case 2: case 10:
      if (kind === 'bn') break;
      if (kind === 'int32') {
        // uint32_c2i: nothing at all reads as 0.
        if (!c.length) break;
        const r = ibufLength(c);
        if (r.err) return r.err;
        if (r.n > 8) return TOO_LARGE;
        let v = BigInt('0x' + c.toString('hex'));
        if (c[0] & 0x80) v -= 1n << BigInt(8 * c.length);
        if (v > 0x7fffffffn) return TOO_LARGE;
        if (v < -0x80000000n) return TOO_SMALL;
        break;
      }
      return ibuf(c);
    case 3:
      if (c.length < 1) return STRING_TOO_SHORT;
      if (c[0] > 7) return BITS_LEFT;
      break;
    case 5: if (c.length) return NULL_LENGTH; break;
    case 6:
      if (!c.length || c[c.length - 1] & 0x80) return INVALID_OBJECT;
      for (let i = 0; i < c.length; i++) if (c[i] === 0x80 && (!i || !(c[i - 1] & 0x80))) return INVALID_OBJECT;
      break;
    case 23: if (c.length < 13) return UTCTIME_SHORT; break;
    case 24: if (c.length < 15) return GENERALIZEDTIME_SHORT; break;
    case 28: if (c.length & 3) return UNIVERSALSTRING_LENGTH; break;
    case 30: if (c.length & 1) return BMPSTRING_LENGTH; break;
  }
  return null;
}

// asn1_collect: a constructed string's pieces, end to end, and where it
// ends (after its end-of-contents, if of indefinite length).
function collect(b, p, end, depth, inf) {
  const parts = [];
  while (p < end) {
    if (end - p >= 2 && b[p] === 0 && b[p + 1] === 0) {
      if (!inf) return { err: [UNEXPECTED_EOC] };
      p += 2;
      inf = false;
      break;
    }
    const c = checkTlen(b, p, end - p, -1, 0, false);
    if (c.err) return { err: [N, ...c.err] };
    const h = c.h;
    if (h.cons) {
      if (depth >= 5) throw new Unknown();
      const r = collect(b, h.start, h.inf ? end : h.end, depth + 1, h.inf);
      if (r.err) return r;
      parts.push(r.data);
      p = r.end;
    } else {
      parts.push(b.subarray(h.start, h.end));
      p = h.end;
    }
  }
  if (inf) return { err: [MISSING_EOC] };
  return { data: Buffer.concat(parts), end: p };
}

// asn1_find_end: where an indefinite length object ends, after as many
// end-of-contents as it opened.
function findEnd(b, p, len) {
  let expected = 1;
  while (len > 0) {
    if (len >= 2 && b[p] === 0 && b[p + 1] === 0) {
      p += 2;
      if (--expected === 0) return { end: p };
      len -= 2;
      continue;
    }
    const c = checkTlen(b, p, len, -1, 0, false);
    if (c.err) return { err: [N, ...c.err] };
    const q = p;
    if (c.h.inf) {
      expected++;
      p = c.h.start;
    } else {
      p = c.h.end;
    }
    len -= p - q;
  }
  return { err: [MISSING_EOC] };
}

// asn1_d2i_ex_primitive.
function primD2i(b, p, len, it, tag, cls, opt) {
  let utype = it.utype;
  if (utype === ANY_T) {
    const c = checkTlen(b, p, len, -1, 0, false);
    if (c.err) return { err: [N, ...c.err] };
    utype = c.h.cls !== 0 ? OTHER : c.h.tag;
    // Past 255 a tag would be read as one of OpenSSL's own types.
    if (utype > 255) throw new Unknown();
  }
  if (tag === -1) {
    tag = utype;
    cls = 0;
  }
  const c = checkTlen(b, p, len, tag, cls, opt);
  if (c.err) return { err: [N, ...c.err] };
  if (c.absent) return c;
  const h = c.h;
  if (utype === 16 || utype === 17 || utype === OTHER) {
    if (utype !== OTHER && !h.cons) return { err: [TYPE_NOT_CONSTRUCTED] };
    if (h.inf) {
      const r = findEnd(b, h.start, len - (h.start - p));
      return r.err ? r : { start: p, end: r.end, h };
    }
    return { start: p, end: h.end, h };
  }
  let content = b.subarray(h.start, h.end), end = h.end;
  if (h.cons) {
    if (utype === 1 || utype === 2 || utype === 5 || utype === 6 || utype === 10) return { err: [TYPE_NOT_PRIMITIVE] };
    const r = collect(b, h.start, h.inf ? p + len : h.end, 0, h.inf);
    if (r.err) return r;
    content = r.data;
    end = r.end;
  }
  const e = c2i(content, utype, it.c);
  if (e) return { err: [e] };
  return { start: p, end, h, content };
}

// asn1_item_embed_d2i on a SEQUENCE. A field's selector (ADB) is a
// function of the fields read so far.
function seqD2i(b, p, len, it, tag, cls, opt) {
  if (tag === -1) {
    tag = 16;
    cls = 0;
  }
  const c = checkTlen(b, p, len, tag, cls, opt);
  if (c.err) return { err: [N, ...c.err] };
  if (c.absent) return c;
  const h = c.h;
  if (!h.cons) return { err: [NOT_CONSTRUCTED] };
  let q = h.start;
  let l = h.inf ? len - (h.start - p) : h.len;
  let eoc = h.inf;
  const fields = it.fields, vals = [];
  const pick = (f) => (typeof f === 'function' ? f(vals) : f);
  let i = 0;
  for (; i < fields.length; i++) {
    const tt = pick(fields[i]);
    if (!l) break;
    if (l >= 2 && b[q] === 0 && b[q + 1] === 0) {
      if (!eoc) return { err: [UNEXPECTED_EOC] };
      q += 2;
      l -= 2;
      eoc = false;
      break;
    }
    // The last field can't be left out while there is more to read.
    const r = templateD2i(b, q, l, tt, i === fields.length - 1 ? false : !!tt.opt);
    if (r.err) return r;
    if (r.absent) continue;
    vals[i] = r;
    l -= r.end - q;
    q = r.end;
  }
  if (eoc) {
    if (l >= 2 && b[q] === 0 && b[q + 1] === 0) {
      l -= 2;
      q += 2;
    } else {
      return { err: [MISSING_EOC] };
    }
  }
  if (!h.inf && l) return { err: [LENGTH_MISMATCH] };
  for (; i < fields.length; i++) if (!pick(fields[i]).opt) return { err: [FIELD_MISSING] };
  if (it.post) {
    const e = it.post(vals);
    if (e) return { err: e };
  }
  return { end: h.inf ? q : h.end, vals };
}

function choiceD2i(b, p, len, it, opt) {
  for (let i = 0; i < it.options.length; i++) {
    const r = templateD2i(b, p, len, it.options[i], true);
    if (r.absent) continue;
    if (r.err) return { err: [N, ...r.err] };
    return { end: r.end, choice: i, val: r };
  }
  return opt ? { absent: true } : { err: [NO_MATCHING_CHOICE] };
}

function itemD2i(b, p, len, it, tag, cls, opt) {
  if (len <= 0) return { err: [TOO_SMALL] };
  if (it.type === 'prim') return primD2i(b, p, len, it, tag, cls, opt);
  if (it.type === 'seq') return seqD2i(b, p, len, it, tag, cls, opt);
  return choiceD2i(b, p, len, it, opt);
}

// asn1_template_noexp_d2i: SET OF, SEQUENCE OF, IMPLICIT or plain.
function noexpD2i(b, p, len, tt, opt) {
  const imp = tt.imp !== undefined;
  if (tt.sk) {
    const c = checkTlen(b, p, len, imp ? tt.imp : tt.sk === 'set' ? 17 : 16, imp ? 0x80 : 0, opt);
    if (c.err) return { err: [N, ...c.err] };
    if (c.absent) return c;
    const h = c.h;
    if (h.inf) throw new Unknown();
    const items = [];
    for (let q = h.start; q < h.end;) {
      if (h.end - q >= 2 && b[q] === 0 && b[q + 1] === 0) return { err: [UNEXPECTED_EOC] };
      const r = itemD2i(b, q, h.end - q, tt.item, -1, 0, false);
      if (r.err) return { err: [N, ...r.err] };
      items.push(r);
      q = r.end;
    }
    return { end: h.end, items };
  }
  const r = itemD2i(b, p, len, tt.item, imp ? tt.imp : -1, imp ? 0x80 : 0, opt);
  if (r.err) return { err: [N, ...r.err] };
  return r;
}

// asn1_template_ex_d2i.
function templateD2i(b, p, len, tt, opt) {
  if (tt.exp === undefined) return noexpD2i(b, p, len, tt, opt);
  const c = checkTlen(b, p, len, tt.exp, 0x80, opt);
  if (c.err) return { err: [N, ...c.err] };
  if (c.absent) return c;
  const h = c.h;
  if (!h.cons) return { err: [EXPLICIT_NOT_CONSTRUCTED] };
  if (h.inf) throw new Unknown();
  const r = noexpD2i(b, h.start, h.len, tt, false);
  if (r.err) return { err: [N, ...r.err] };
  if (r.end !== h.end) return { err: [EXPLICIT_LENGTH_MISMATCH] };
  return { end: h.end, val: r };
}

const intValue = (r) => (r && r.content && r.content.length === 1 ? r.content[0] : r && r.content && !r.content.length ? 0 : -1);

const ALGOR = seq([tpl(OBJECT), tpl(ANY, { opt: true })]);
const ATTRIBUTE = seq([tpl(OBJECT), tpl(ANY, { sk: 'set' })]);
// Version 1 (v2 of RFC 5958) may carry the public key; no other will do.
const PKCS8 = seq([tpl(INTEGER), tpl(ALGOR), tpl(OCTETS), tpl(ATTRIBUTE, { sk: 'set', imp: 0, opt: true }), tpl(BITS, { imp: 1, opt: true })],
                  (v) => { const n = intValue(v[0]); return n === 1 || (n === 0 && !v[4]) ? null : [AUX]; });
const PRIME_FIELD = '2a8648ce3d0101';
const FIELDID = seq([tpl(OBJECT), (v) => {
  const oid = v[0].content.toString('hex');
  if (oid === PRIME_FIELD) return tpl(INTEGER);
  if (oid === '2a8648ce3d0102') throw new Unknown();
  return tpl(ANY);
}]);
const CURVE = seq([tpl(OCTETS), tpl(OCTETS), tpl(BITS, { opt: true })]);
const ECPARAMETERS = seq([tpl(INT32), tpl(FIELDID), tpl(CURVE), tpl(OCTETS), tpl(INTEGER), tpl(INTEGER, { opt: true })]);
const ECPKPARAMETERS = choice([tpl(OBJECT), tpl(ECPARAMETERS), tpl(NUL)]);
const EC = seq([tpl(INT32), tpl(OCTETS), tpl(ECPKPARAMETERS, { exp: 0, opt: true }), tpl(BITS, { exp: 1, opt: true })]);
const PRIME_INFO = seq([tpl(BIGNUM), tpl(BIGNUM), tpl(BIGNUM)]);
// A two-prime key is version 0; version 1 needs the other primes.
const RSA = seq([tpl(INT32), ...Array.from({ length: 8 }, () => tpl(BIGNUM)), tpl(PRIME_INFO, { sk: 'seq', opt: true })],
                (v) => (intValue(v[0]) === 1 && !(v[9] && v[9].items.length) ? [AUX] : null));
const DSA = seq([tpl(INT32), ...Array.from({ length: 5 }, () => tpl(BIGNUM))]);

function trace(b, it) {
  const r = itemD2i(b, 0, b.length, it, -1, 0, false);
  return r.err ? { err: r.err } : { val: r };
}

// The curves OpenSSL knows by name, by the arcs they sit under.
// 1.2.840.10045.3 (X9.62), 1.3.132.0 (SEC 2), 1.3.36.3.3.2.8.1.1 (Brainpool),
// 2.23.43.1.4 (WAP), 1.2.156.10197.1.301 (SM2).
const CURVE_ARCS = ['2a8648ce3d03', '2b810400', '2b24030302080101', '672b0104', '2a811ccf5501822d'];
const GROUP_BY_NAME = 'error:08000077:elliptic curve routines::ec group new by name failure';
const UNKNOWN_GROUP = 'error:08000081:elliptic curve routines::unknown group';

// What d2i_ECPrivateKey says of an EC_PRIVATEKEY that reads, or null when
// that isn't for here to say.
function ecVerdict(v) {
  const params = v.vals[2];
  if (!params) return [EC_LIB];
  const ch = params.val;
  if (ch.choice === 2) return [EC_LIB];
  if (ch.choice === 1) return null;
  const oid = ch.val.content.toString('hex');
  if (CURVE_ARCS.some((a) => oid.startsWith(a))) return null;
  return [EC_LIB, GROUP_BY_NAME, UNKNOWN_GROUP];
}

const evp = (hex, reason) => `error:${hex}:digital envelope routines::${reason}`;
const UNSUPPORTED_PKEY = evp('03000076', 'unsupported private key algorithm');
const UNSUPPORTED_ALG = evp('0300009C', 'unsupported algorithm');
const PKEY_DECODE = evp('03000091', 'private key decode error');
const RSA_LIB = 'error:02080004:rsa routines::RSA lib';
const EC_INVALID = 'error:08000066:elliptic curve routines::invalid encoding';
const EC_DECODE = 'error:0800008E:elliptic curve routines::decode error';
const DSA_DECODE = 'error:05000068:dsa routines::decode error';
const DH_DECODE = 'error:02800068:Diffie-Hellman routines::decode error';

const d2i = (buf, it) => itemD2i(buf, 0, buf.length, it, -1, 0, false);
const DOMAIN = seq([tpl(BIGNUM), tpl(BIGNUM), tpl(BIGNUM)]);
const DHPARAMS = seq([tpl(BIGNUM), tpl(BIGNUM), tpl(INT32, { opt: true })]);
const isSeq = (r) => r && r.h.cls === 0 && r.h.tag === 16;
// The algorithms OpenSSL may know beyond those told of here.
const OTHER_ALGS = ['2a8648ce3e0201', '2b0e03020c', '2b0e03021b', '2a811ccf5501822d', '55080101'];
const OTHER_ARCS = ['6086480165030403', '6086480165030404'];

// What OpenSSL's key decoders say of a PrivateKeyInfo that reads: null
// when the key does (or that isn't for here to say).
function pkcs8Verdict(v) {
  const alg = v[1].vals, oid = alg[0].content.toString('hex'), params = alg[1], key = v[2].content;
  const ecx = { '2b656e': 32, '2b6570': 32, '2b656f': 56, '2b6571': 57 }[oid];
  if (ecx) {
    // The key is an OCTET STRING of its own, and there are no parameters.
    const r = d2i(key, OCTETS);
    if (params || r.err || r.content.length !== ecx) return [EC_INVALID, ...(r.err || [])];
    return null;
  }
  switch (oid) {
    case '2a864886f70d010101': case '2a864886f70d01010a': {
      const r = d2i(key, RSA);
      return r.err ? [PKEY_DECODE, RSA_LIB, ...r.err] : null;
    }
    case '2a8648ce3d0201': {
      if (params && params.h.cls === 0 && params.h.tag === 6) {
        if (!CURVE_ARCS.some((a) => params.content.toString('hex').startsWith(a))) return [UNKNOWN_GROUP];
      } else if (isSeq(params)) {
        return null;
      } else {
        return [EC_DECODE];
      }
      const r = d2i(key, EC);
      return r.err ? [EC_DECODE, ...r.err] : null;
    }
    case '2a8648ce380401': case '2a864886f70d010301': {
      const lib = oid === '2a8648ce380401' ? DSA_DECODE : DH_DECODE;
      const r = d2i(key, INTEGER);
      if (r.err) return [PKEY_DECODE, lib, ...r.err];
      if (r.content[0] & 0x80 || !isSeq(params)) return [PKEY_DECODE, lib];
      const pr = d2i(v[1].buf.subarray(params.start, params.end), oid === '2a8648ce380401' ? DOMAIN : DHPARAMS);
      return pr.err ? [PKEY_DECODE, lib, ...pr.err] : null;
    }
  }
  if (OTHER_ALGS.includes(oid) || OTHER_ARCS.some((a) => oid.startsWith(a))) return null;
  return [UNSUPPORTED_PKEY, UNSUPPORTED_ALG];
}

// EncryptedPrivateKeyInfo (X509_SIG): what OpenSSL says when it doesn't
// read, before any passphrase is asked for; null when it does.
const X509_SIG = seq([tpl(ALGOR), tpl(OCTETS)]);
function encryptedKeyStack(b) {
  try {
    if (!b.length) return null;
    const r = trace(b, X509_SIG);
    return r.err ? [...r.err, UNSUPPORTED] : null;
  } catch (e) {
    if (e instanceof Unknown) return null;
    throw e;
  }
}

// The opensslErrorStack of a private key that doesn't read, by its PEM
// label, or null when it can't be told from the encoding.
function privateKeyStack(label, b) {
  try {
    if (!b.length) return null;
    const p8 = trace(b, PKCS8);
    if (!p8.err) {
      if (label === 'ENCRYPTED PRIVATE KEY') return null;
      p8.val.vals[1].buf = b;
      p8.err = pkcs8Verdict(p8.val.vals);
      if (!p8.err) return null;
    } else if (label === 'ENCRYPTED PRIVATE KEY') {
      return [PKCS12_DECODE, ...p8.err, UNSUPPORTED];
    }
    if (label === 'PRIVATE KEY') return [...p8.err, UNSUPPORTED];
    const own = { 'EC PRIVATE KEY': EC, 'RSA PRIVATE KEY': RSA, 'DSA PRIVATE KEY': DSA }[label];
    if (!own) return null;
    const t = trace(b, own);
    let second;
    if (label === 'DSA PRIVATE KEY') {
      if (!t.err) return null;
      second = [DSA_LIB, ...t.err];
    } else if (label === 'EC PRIVATE KEY') {
      second = t.err || ecVerdict(t.val);
      if (!second) return null;
    } else {
      if (!t.err) return null;
      second = t.err;
    }
    return [...p8.err, ...second, UNSUPPORTED];
  } catch (e) {
    if (e instanceof Unknown) return null;
    throw e;
  }
}

// The contents of the OCTET STRING at the start of b, as d2i reads them
// (constructed or not, whatever follows), or null.
function octets(b) {
  try {
    const r = d2i(b, OCTETS);
    return r.err ? null : r.content;
  } catch (e) {
    if (e instanceof Unknown) return null;
    throw e;
  }
}

const NOT_ENOUGH_DATA = asn1('0680008E', 'not enough data');
const DECODER_102 = 'error:1E000066:DECODER routines::reason(102)';
const UNSUPPORTED_PUBKEY_TYPE = asn1('068000A7', 'unsupported public key type');

// asn1_d2i_read_bio, which Node reads a DER key through: the length of
// the first object (the whole of an indefinite one), or why it won't read.
function bioRead(b) {
  let p = 0, eos = 0;
  for (;;) {
    if (p >= b.length) return { err: NOT_ENOUGH_DATA };
    let q = p;
    if ((b[q++] & 0x1f) === 0x1f) {
      while (q < b.length && b[q] & 0x80) q++;
      if (q >= b.length) return { err: NOT_ENOUGH_DATA };
      if (q - p > 5) throw new Unknown();
      q++;
    }
    if (q >= b.length) return { err: NOT_ENOUGH_DATA };
    const cons = (b[p] & 0x20) !== 0, tag0 = b[p];
    let len = 0;
    if (b[q] === 0x80) {
      if (!cons) throw new Unknown();
      q++;
      eos++;
      p = q;
      continue;
    }
    if (b[q] & 0x80) {
      let n = b[q++] & 0x7f;
      if (n > 8) return { err: TOO_LONG };
      if (q + n > b.length) return { err: NOT_ENOUGH_DATA };
      for (; n > 0; n--) len = len * 256 + b[q++];
      if (len > 0x7fffffff) return { err: TOO_LONG };
    } else {
      len = b[q++];
    }
    if (eos && len === 0 && tag0 === 0) {
      p = q;
      if (--eos === 0) return { len: p };
      continue;
    }
    if (q + len > b.length) return { err: NOT_ENOUGH_DATA };
    p = q + len;
    if (!eos) return { len: p };
  }
}

const SEQUENCE_ANY = tpl(ANY, { sk: 'seq' });

// d2i_AutoPrivateKey once the decoders have given up: its legacy path,
// which counts the SEQUENCE's elements to guess the key type (DSA for six,
// EC for four, PKCS#8 for three, RSA otherwise).
function autoStack(b) {
  // The decoders take any key that reads, of whichever type.
  const ec = trace(b, EC);
  if ((!ec.err && !ecVerdict(ec.val)) || !trace(b, RSA).err || !trace(b, DSA).err) return null;
  const sa = noexpD2i(b, 0, b.length, SEQUENCE_ANY, false);
  const count = sa.err ? -1 : sa.items.length;
  const p8 = trace(b, PKCS8);
  let first, end = UNSUPPORTED;
  if (p8.err) {
    if (count === 3) return [UNSUPPORTED_PUBKEY_TYPE, ...p8.err, UNSUPPORTED];
    first = p8.err;
  } else {
    p8.val.vals[1].buf = b;
    first = pkcs8Verdict(p8.val.vals);
    if (!first) return null;
    if (first[0] === UNSUPPORTED_PKEY) end = DECODER_102;
    if (count === 3) return [...first, end];
  }
  if (count === 4) {
    const second = ec.err || ecVerdict(ec.val);
    return second ? [...first, ...second, end] : null;
  }
  if (count === 6) {
    const t = trace(b, DSA);
    return t.err ? [...first, DSA_LIB, ...t.err, end] : null;
  }
  const t = trace(b, RSA);
  return t.err ? [...first, ...t.err, ...(sa.err || []), end] : null;
}

// The opensslErrorStack of a DER private key that doesn't read: of a
// PKCS#8 one (type 'pkcs8') or a PKCS#1 or SEC1 one (type 'auto'), or null
// when it can't be told. Node's error then is the stack's last entry.
function derPrivateKeyStack(type, buf) {
  try {
    if (!buf.length) return null;
    const r = bioRead(buf);
    if (r.err) return [r.err];
    const b = buf.subarray(0, r.len);
    if (type === 'auto') return autoStack(b);
    const p8 = trace(b, PKCS8);
    if (p8.err) return p8.err;
    p8.val.vals[1].buf = b;
    const v = pkcs8Verdict(p8.val.vals);
    return v ? [...v, UNSUPPORTED] : null;
  } catch (e) {
    if (e instanceof Unknown) return null;
    throw e;
  }
}

// Node's IsEncryptedPrivateKeyInfo: a SEQUENCE whose first element isn't
// an INTEGER (as a PrivateKeyInfo's is).
function looksEncrypted(b) {
  if (b.length < 2 || b[0] !== 0x30) return false;
  let off = 2, size = b[1];
  if (b[1] & 0x80) {
    const n = b[1] & 0x7f;
    if (n + 2 > b.length || n > 8) return false;
    size = 0;
    for (let i = 0; i < n; i++) size = size * 256 + b[i + 2];
    off = 2 + n;
  }
  return Math.min(b.length - off, size) >= 1 && b[off] !== 2;
}

// What d2i_PKCS8PrivateKey_bio says of an EncryptedPrivateKeyInfo that
// doesn't read, before any passphrase; null when it does.
function derEncryptedStack(buf) {
  try {
    const r = bioRead(buf);
    if (r.err) return [r.err];
    const t = trace(buf.subarray(0, r.len), X509_SIG);
    return t.err || null;
  } catch (e) {
    if (e instanceof Unknown) return null;
    throw e;
  }
}

// The bytes of buf a DER key is read from, or null when it won't read.
function derLength(buf) {
  try {
    const r = bioRead(buf);
    return r.err ? null : r.len;
  } catch (e) {
    if (e instanceof Unknown) return null;
    throw e;
  }
}

module.exports = { privateKeyStack, encryptedKeyStack, derPrivateKeyStack, derEncryptedStack, looksEncrypted, derLength, octets };
