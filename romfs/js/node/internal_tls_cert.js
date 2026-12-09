// Certificates as node:tls shows them (getPeerCertificate's object, the shape
// of Node's X509ToObject), read from the DER here so they read the same
// whichever TLS library curl was built with.
'use strict';

const { Buffer } = require('buffer');

// ── DER ──

// The element at `off`: its tag, where its content starts and ends.
function tlv(buf, off) {
  if (off + 2 > buf.length) throw new Error('bad certificate');
  const tag = buf[off];
  let len = buf[off + 1];
  let start = off + 2;
  if (len & 0x80) {
    const n = len & 0x7f;
    if (n === 0 || n > 4) throw new Error('bad certificate');
    len = 0;
    for (let i = 0; i < n; i++) len = len * 256 + buf[start + i];
    start += n;
  }
  const end = start + len;
  if (end > buf.length) throw new Error('bad certificate');
  return { tag, start, end, off };
}

// The elements inside a constructed one.
function children(buf, el) {
  const out = [];
  for (let off = el.start; off < el.end;) {
    const c = tlv(buf, off);
    out.push(c);
    off = c.end;
  }
  return out;
}

function oidText(buf, el) {
  const b = buf.subarray(el.start, el.end);
  if (!b.length) return '';
  const arcs = [];
  let v = 0n;
  for (let i = 0; i < b.length; i++) {
    v = (v << 7n) | BigInt(b[i] & 0x7f);
    if (!(b[i] & 0x80)) {
      if (!arcs.length) {
        const first = v < 40n ? 0n : v < 80n ? 1n : 2n;
        arcs.push(first, v - first * 40n);
      } else {
        arcs.push(v);
      }
      v = 0n;
    }
  }
  return arcs.join('.');
}

// The text of a string element, as ASN1_STRING_to_UTF8 gives it.
function stringOf(buf, el) {
  const b = buf.subarray(el.start, el.end);
  switch (el.tag) {
    case 0x0c: return b.toString('utf8');                       // UTF8String
    case 0x1e: {                                                // BMPString
      let s = '';
      for (let i = 0; i + 1 < b.length; i += 2) s += String.fromCharCode((b[i] << 8) | b[i + 1]);
      return s;
    }
    case 0x1c: {                                                // UniversalString
      let s = '';
      for (let i = 0; i + 3 < b.length; i += 4) s += String.fromCodePoint(((b[i] << 24) | (b[i + 1] << 16) | (b[i + 2] << 8) | b[i + 3]) >>> 0);
      return s;
    }
    default: return b.toString('latin1');                       // Printable, IA5, T61, ...
  }
}

function hexUpper(b) {
  return Buffer.from(b).toString('hex').toUpperCase();
}

// An INTEGER as BN_bn2hex prints it: whole bytes, no leading zero bytes.
function intHex(buf, el) {
  let b = buf.subarray(el.start, el.end);
  let i = 0;
  while (i < b.length - 1 && b[i] === 0) i++;
  b = b.subarray(i);
  if (b.length === 1 && b[0] === 0) return '0';
  return hexUpper(b);
}

// ── Names ──

const shortNames = {
  '2.5.4.3': 'CN', '2.5.4.4': 'SN', '2.5.4.5': 'serialNumber', '2.5.4.6': 'C', '2.5.4.7': 'L', '2.5.4.8': 'ST',
  '2.5.4.9': 'street', '2.5.4.10': 'O', '2.5.4.11': 'OU', '2.5.4.12': 'title', '2.5.4.13': 'description',
  '2.5.4.15': 'businessCategory', '2.5.4.17': 'postalCode', '2.5.4.41': 'name', '2.5.4.42': 'GN', '2.5.4.43': 'initials',
  '2.5.4.44': 'generationQualifier', '2.5.4.46': 'dnQualifier', '2.5.4.65': 'pseudonym', '2.5.4.97': 'organizationIdentifier',
  '1.2.840.113549.1.9.1': 'emailAddress', '0.9.2342.19200300.100.1.25': 'DC', '0.9.2342.19200300.100.1.1': 'UID',
  '1.3.6.1.4.1.311.60.2.1.1': 'jurisdictionL', '1.3.6.1.4.1.311.60.2.1.2': 'jurisdictionST',
  '1.3.6.1.4.1.311.60.2.1.3': 'jurisdictionC',
};

// One AttributeTypeAndValue: [key, value].
function nameEntriesOfAtv(buf, atv) {
  const [type, value] = children(buf, atv);
  const oid = oidText(buf, type);
  return [shortNames[oid] || oid, stringOf(buf, value)];
}

// [[key, value], ...] in order.
function nameEntries(buf, el) {
  const out = [];
  for (const set of children(buf, el)) {
    for (const atv of children(buf, set)) out.push(nameEntriesOfAtv(buf, atv));
  }
  return out;
}

// { __proto__: null, C: 'FR', OU: ['A', 'B'] }: a key seen twice is an array.
function nameObject(entries) {
  const o = { __proto__: null };
  for (const [k, v] of entries) {
    if (k in o) {
      if (Array.isArray(o[k])) o[k].push(v);
      else o[k] = [o[k], v];
    } else {
      o[k] = v;
    }
  }
  return o;
}

// ── Times ──

const months = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];

function timeOf(buf, el) {
  const s = buf.subarray(el.start, el.end).toString('latin1');
  let y, rest;
  if (el.tag === 0x17) {            // UTCTime: YYMMDDHHMM[SS]Z
    y = +s.slice(0, 2);
    y += y < 50 ? 2000 : 1900;
    rest = s.slice(2);
  } else {                          // GeneralizedTime: YYYYMMDDHHMM[SS]Z
    y = +s.slice(0, 4);
    rest = s.slice(4);
  }
  const mo = +rest.slice(0, 2), d = +rest.slice(2, 4), h = +rest.slice(4, 6), mi = +rest.slice(6, 8);
  const sec = /^\d\d$/.test(rest.slice(8, 10)) ? +rest.slice(8, 10) : 0;
  return { y, mo, d, h, mi, sec };
}

// ASN1_TIME_print: "Dec  8 14:05:06 2026 GMT".
function timeText(t) {
  const p = (n) => String(n).padStart(2, '0');
  return `${months[t.mo - 1]} ${String(t.d).padStart(2, ' ')} ${p(t.h)}:${p(t.mi)}:${p(t.sec)} ${t.y} GMT`;
}

function timeMs(t) {
  return Date.UTC(t.y, t.mo - 1, t.d, t.h, t.mi, t.sec);
}

// ── General names (subjectAltName, authorityInfoAccess) ──

// Node quotes a value that could be read two ways (crypto_common.cc).
function safeAltName(s, utf8) {
  for (let i = 0; i < s.length; i++) {
    const c = s.charCodeAt(i);
    if (c === 0x22 || c === 0x5c || c === 0x2c || c === 0x27) return false;
    if (utf8 ? c < 0x20 || c === 0x7f : c < 0x20 || c > 0x7e) return false;
  }
  return true;
}
function altValue(prefix, s, utf8) {
  return prefix + (safeAltName(s, utf8) ? s : JSON.stringify(s));
}

function ipText(b) {
  if (b.length === 4) return Array.from(b).join('.');
  if (b.length === 16) {
    const g = [];
    for (let i = 0; i < 16; i += 2) g.push(((b[i] << 8) | b[i + 1]).toString(16).toUpperCase());
    return g.join(':');
  }
  return '<invalid>';
}

function generalName(buf, el) {
  const b = buf.subarray(el.start, el.end);
  switch (el.tag) {
    case 0x81: return altValue('email:', b.toString('latin1'), false);
    case 0x82: return altValue('DNS:', b.toString('latin1'), false);
    case 0x86: return altValue('URI:', b.toString('latin1'), false);
    case 0x87: return 'IP Address:' + ipText(b);
    case 0x88: return 'Registered ID:' + oidText(buf, el);
    case 0xa4: {
      const entries = nameEntries(buf, children(buf, el)[0]);
      return altValue('DirName:', entries.map(([k, v]) => `${k}=${v}`).join(', '), true);
    }
    case 0xa0: return 'othername:<unsupported>';
    default: return '<unsupported>';
  }
}

const accessMethods = { '1.3.6.1.5.5.7.48.1': 'OCSP', '1.3.6.1.5.5.7.48.2': 'CA Issuers' };

// ── Keys ──

const curves = {
  '1.2.840.10045.3.1.7': ['prime256v1', 'P-256', 256],
  '1.3.132.0.34': ['secp384r1', 'P-384', 384],
  '1.3.132.0.35': ['secp521r1', 'P-521', 521],
  '1.3.132.0.10': ['secp256k1', undefined, 256],
  '1.3.132.0.33': ['secp224r1', 'P-224', 224],
  '1.2.840.10045.3.1.1': ['prime192v1', 'P-192', 192],
};

// ── The certificate ──

// What the certificate holds, read once: the pieces the object and the
// checks need.
function parse(der) {
  const buf = Buffer.from(der.buffer, der.byteOffset, der.byteLength);
  const cert = tlv(buf, 0);
  const [tbs] = children(buf, cert);
  const f = children(buf, tbs);
  let i = 0;
  let version = 0;
  if (f[i].tag === 0xa0) version = buf[children(buf, f[i++])[0].start];
  const serial = f[i++];
  i++;                                      // the signature's algorithm
  const issuer = f[i++];
  const validity = children(buf, f[i++]);
  const subject = f[i++];
  const spki = f[i++];
  let exts = null;
  for (; i < f.length; i++) if (f[i].tag === 0xa3) exts = children(buf, children(buf, f[i])[0]);

  const r = {
    der: buf.subarray(0, cert.end), version,
    serial: intHex(buf, serial),
    issuerDer: buf.subarray(issuer.off, issuer.end),
    subjectDer: buf.subarray(subject.off, subject.end),
    issuer: nameEntries(buf, issuer), subject: nameEntries(buf, subject),
    notBefore: timeOf(buf, validity[0]), notAfter: timeOf(buf, validity[1]),
    spki: buf.subarray(spki.off, spki.end),
    altNames: null, infoAccess: null, bc: null, keyUsage: null, extKeyUsage: null,
    key: null,
  };

  // The key.
  const [alg, bits] = children(buf, spki);
  const algParts = children(buf, alg);
  const algOid = oidText(buf, algParts[0]);
  const keyBytes = buf.subarray(bits.start + 1, bits.end);   // past the unused-bits byte
  if (algOid === '1.2.840.113549.1.1.1') {
    const rsa = tlv(keyBytes, 0);
    const [n, e] = children(keyBytes, rsa);
    const modulus = intHex(keyBytes, n);
    let nb = keyBytes.subarray(n.start, n.end);
    while (nb.length > 1 && nb[0] === 0) nb = nb.subarray(1);
    const bitLen = (nb.length - 1) * 8 + (32 - Math.clz32(nb[0]));
    let ev = 0n;
    for (let k = e.start; k < e.end; k++) ev = (ev << 8n) | BigInt(keyBytes[k]);
    r.key = { type: 'rsa', modulus, bits: bitLen, exponent: '0x' + ev.toString(16) };
  } else if (algOid === '1.2.840.10045.2.1' && algParts[1] && algParts[1].tag === 0x06) {
    const c = curves[oidText(buf, algParts[1])];
    r.key = { type: 'ec', point: keyBytes, curve: c };
  }

  for (const ext of exts || []) {
    const parts = children(buf, ext);
    const oid = oidText(buf, parts[0]);
    const value = parts[parts.length - 1];        // the OCTET STRING
    const inner = tlv(buf, value.start);
    if (oid === '2.5.29.17') {
      const names = children(buf, inner);
      r.altNames = names.map((g) => generalName(buf, g));
      r.altNamesRaw = names.map((g) => {
        const b = buf.subarray(g.start, g.end);
        return { tag: g.tag, value: g.tag === 0x87 ? Buffer.from(b) : b.toString('latin1') };
      });
    } else if (oid === '1.3.6.1.5.5.7.1.1') {
      r.infoAccess = children(buf, inner).map((ad) => {
        const [m, loc] = children(buf, ad);
        const mo = oidText(buf, m);
        return `${accessMethods[mo] || mo} - ${generalName(buf, loc)}`;
      });
    } else if (oid === '2.5.29.19') {
      const kids = children(buf, inner);
      r.bc = { ca: kids.length > 0 && kids[0].tag === 0x01 && buf[kids[0].start] !== 0 };
    } else if (oid === '2.5.29.15') {
      const b = buf.subarray(inner.start + 1, inner.end);
      r.keyUsage = { keyCertSign: b.length > 0 && (b[0] & 0x04) !== 0 };
    } else if (oid === '2.5.29.37') {
      r.extKeyUsage = children(buf, inner).map((o) => oidText(buf, o));
    }
  }
  return r;
}

function sameBytes(a, b) {
  return a.length === b.length && Buffer.compare(a, b) === 0;
}

// X509_check_ca, as Node's `ca` reports it.
function isCA(p) {
  if (p.keyUsage && !p.keyUsage.keyCertSign) return false;
  if (p.bc) return p.bc.ca;
  if (p.version === 0 && sameBytes(p.subjectDer, p.issuerDer)) return true;
  return !!p.keyUsage;
}

function fingerprint(der, algo) {
  const hex = require('crypto').createHash(algo).update(der).digest('hex').toUpperCase();
  return hex.match(/../g).join(':');
}

// Node's legacy certificate object (before translatePeerCertificate).
function toLegacy(p) {
  const o = {
    subject: nameObject(p.subject),
    issuer: nameObject(p.issuer),
  };
  if (p.altNames) o.subjectaltname = p.altNames.join(', ');
  if (p.infoAccess) o.infoAccess = p.infoAccess.map((l) => l + '\n').join('');
  o.ca = isCA(p);
  if (p.key && p.key.type === 'rsa') {
    o.modulus = p.key.modulus;
    o.bits = p.key.bits;
    o.exponent = p.key.exponent;
    o.pubkey = Buffer.from(p.spki);
  } else if (p.key && p.key.type === 'ec') {
    if (p.key.curve) o.bits = p.key.curve[2];
    o.pubkey = Buffer.from(p.key.point);
    if (p.key.curve) {
      o.asn1Curve = p.key.curve[0];
      if (p.key.curve[1]) o.nistCurve = p.key.curve[1];
    }
  }
  o.valid_from = timeText(p.notBefore);
  o.valid_to = timeText(p.notAfter);
  o.fingerprint = fingerprint(p.der, 'sha1');
  o.fingerprint256 = fingerprint(p.der, 'sha256');
  o.fingerprint512 = fingerprint(p.der, 'sha512');
  if (p.extKeyUsage) o.ext_key_usage = p.extKeyUsage;
  o.serialNumber = p.serial;
  o.raw = Buffer.from(p.der);
  return o;
}

// The DER of each certificate in PEM text.
function pemCerts(text) {
  const out = [];
  const re = /-----BEGIN (?:X509 |TRUSTED )?CERTIFICATE-----([\s\S]*?)-----END (?:X509 |TRUSTED )?CERTIFICATE-----/g;
  let m;
  while ((m = re.exec(String(text))) !== null) out.push(Buffer.from(m[1].replace(/\s+/g, ''), 'base64'));
  return out;
}

function derToPem(der) {
  const b64 = Buffer.from(der).toString('base64');
  return '-----BEGIN CERTIFICATE-----\n' + b64.match(/.{1,64}/g).join('\n') + '\n-----END CERTIFICATE-----\n';
}

// The chain as getPeerCertificate(detailed) links it: each certificate's
// issuerCertificate is the next, the last's is itself when it is a root, or
// the trusted root that issued it.
function chainToLegacy(ders, detailed, findRoot) {
  if (!ders.length) return null;
  const parsed = [];
  for (const d of ders) {
    try {
      parsed.push(parse(d));
    } catch {
      break;
    }
  }
  if (!parsed.length) return null;
  const leaf = toLegacy(parsed[0]);
  if (!detailed) return leaf;
  let cur = leaf, curP = parsed[0];
  for (let i = 1; i < parsed.length && !sameBytes(curP.subjectDer, curP.issuerDer); i++) {
    cur.issuerCertificate = toLegacy(parsed[i]);
    cur = cur.issuerCertificate;
    curP = parsed[i];
  }
  if (sameBytes(curP.subjectDer, curP.issuerDer)) {
    cur.issuerCertificate = cur;
  } else if (findRoot) {
    const root = findRoot(curP.issuerDer);
    if (root) {
      cur.issuerCertificate = toLegacy(root);
      cur.issuerCertificate.issuerCertificate = cur.issuerCertificate;
    }
  }
  return leaf;
}

module.exports = {
  parse, toLegacy, pemCerts, derToPem, chainToLegacy, sameBytes, timeMs, timeText, isCA, fingerprint,
  nameEntriesOfAtv,
};
