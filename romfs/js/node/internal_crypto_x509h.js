// X509Certificate's handle for the crypto binding (parseX509): Node's
// X509Certificate class in src/crypto/crypto_x509.cc, on the DER reader the
// TLS binding uses (internal_tls_cert.js) and the binding's keys.
'use strict';

const { Buffer } = require('buffer');
const der = require('internal/crypto_der');
const certs = require('internal/tls/cert');
const keys = require('internal/crypto_keyobj');

const noStartLine = () => keys.osslError('0480006C', 'PEM routines', 'no start line', 'ERR_OSSL_PEM_NO_START_LINE');

// RFC 2253 escaping, as ASN1_STRFLGS_ESC_2253 | ESC_CTRL write a value.
function escape2253(v) {
  let s = '';
  for (let i = 0; i < v.length; i++) {
    const ch = v[i];
    const c = ch.charCodeAt(0);
    if (',+"\\<>;'.includes(ch) || (i === 0 && (ch === '#' || ch === ' ')) || (i === v.length - 1 && ch === ' ')) {
      s += '\\' + ch;
    } else if (c < 0x20 || c === 0x7f) {
      s += '\\' + c.toString(16).toUpperCase().padStart(2, '0');
    } else {
      s += ch;
    }
  }
  return s;
}

// A name as X509_NAME_print_ex prints it with XN_FLAG_SEP_MULTILINE.
function nameText(buf, el) {
  const lines = [];
  for (const set of der.children(buf, el)) {
    const parts = [];
    for (const atv of der.children(buf, set)) {
      const [k, v] = certs.nameEntriesOfAtv(buf, atv);
      parts.push(`${k}=${escape2253(v)}`);
    }
    lines.push(parts.join(' + '));
  }
  return lines.join('\n');
}

function ipBytes(ip) {
  if (/^\d{1,3}(\.\d{1,3}){3}$/.test(ip)) {
    const p = ip.split('.').map(Number);
    return p.every((x) => x < 256) ? Buffer.from(p) : null;
  }
  if (!ip.includes(':')) return null;
  let [head, tail] = ip.split('::');
  if (ip.split('::').length > 2) return null;
  const words = (s) => (s ? s.split(':') : []);
  let h = words(head), t = tail === undefined ? [] : words(tail);
  if (tail === undefined && h.length !== 8) return null;
  const fill = 8 - h.length - t.length;
  if (fill < 0) return null;
  const all = [...h, ...Array(fill).fill('0'), ...t];
  const out = Buffer.alloc(16);
  for (let i = 0; i < 8; i++) {
    if (!/^[0-9a-fA-F]{1,4}$/.test(all[i])) return null;
    out.writeUInt16BE(parseInt(all[i], 16), i * 2);
  }
  return out;
}

// X509_check_host's matching of one DNS name against a pattern.
function hostMatches(pattern, host, flags) {
  const p = pattern.toLowerCase(), h = host.toLowerCase().replace(/\.$/, '');
  if (p === h) return true;
  if (flags & 2) return false;                    // NO_WILDCARDS
  const star = p.indexOf('*');
  if (star < 0 || p.indexOf('*', star + 1) >= 0) return false;
  const firstDot = p.indexOf('.');
  if (firstDot < 0 || star > firstDot) return false;
  const label = p.slice(0, firstDot), rest = p.slice(firstDot);
  if (rest.split('.').length < 3) return false;   // at least two labels after the wildcard's
  if (label !== '*' && (flags & 4)) return false; // NO_PARTIAL_WILDCARDS
  if (label.startsWith('xn--')) return false;
  if (!h.endsWith(rest)) return false;
  const hl = h.slice(0, h.length - rest.length);
  if (!hl.length || (!(flags & 8) && hl.includes('.'))) return false;
  const pre = label.slice(0, star), post = label.slice(star + 1);
  return hl.length >= pre.length + post.length && hl.startsWith(pre) && hl.endsWith(post);
}

class X509Handle {
  constructor(derBytes) {
    this._der = Buffer.from(derBytes);
    this._p = certs.parse(this._der);
    const buf = this._der;
    const [tbs, sigAlg, sig] = der.children(buf, der.whole(buf, 0x30));
    const f = der.children(buf, tbs);
    const i = f[0].tag === 0xa0 ? 1 : 0;
    this._issuerEl = f[i + 2];
    this._subjectEl = f[i + 4];
    this._tbs = der.raw(buf, tbs);
    this._sigAlg = sigAlg;
    this._sig = buf.subarray(sig.start + 1, sig.end);
  }

  subject() { return nameText(this._der, this._subjectEl); }
  issuer() { return nameText(this._der, this._issuerEl); }
  subjectAltName() { return this._p.altNames ? this._p.altNames.join(', ') : undefined; }
  infoAccess() { return this._p.infoAccess ? this._p.infoAccess.join('\n') : undefined; }
  validFrom() { return certs.timeText(this._p.notBefore); }
  validTo() { return certs.timeText(this._p.notAfter); }
  validFromDate() { return new Date(certs.timeMs(this._p.notBefore)); }
  validToDate() { return new Date(certs.timeMs(this._p.notAfter)); }
  fingerprint() { return certs.fingerprint(this._der, 'sha1'); }
  fingerprint256() { return certs.fingerprint(this._der, 'sha256'); }
  fingerprint512() { return certs.fingerprint(this._der, 'sha512'); }
  keyUsage() { return this._p.extKeyUsage ? this._p.extKeyUsage.slice() : undefined; }
  serialNumber() { return this._p.serial; }
  raw() { return Buffer.from(this._der); }
  pem() { return certs.derToPem(this._der); }
  checkCA() { return certs.isCA(this._p); }
  // A peer's certificate from TLS knows the next of its chain (_issuer).
  getIssuerCert() { return this._issuer; }
  toLegacy() { return certs.toLegacy(this._p); }

  publicKey() {
    const d = keys.parsePublicOrPrivate(Buffer.from(this._p.spki), keys.kKeyFormatDER, keys.kKeyEncodingSPKI);
    return keys.handleOf(d);
  }

  _names(tag) {
    return (this._p.altNamesRaw || []).filter((g) => g.tag === tag).map((g) => g.value);
  }

  _subjectValues(key) {
    return this._p.subject.filter(([k]) => k === key).map(([, v]) => v);
  }

  checkHost(name, flags) {
    const dns = this._names(0x82);
    for (const d of dns) if (hostMatches(d, name, flags)) return d;
    if ((flags & 32) || (dns.length && !(flags & 1))) return undefined;
    const cns = this._subjectValues('CN');
    for (let i = cns.length - 1; i >= 0; i--) {
      if (hostMatches(cns[i], name, flags)) return cns[i];
    }
    return undefined;
  }

  checkEmail(email, flags) {
    const same = (a) => {
      const at = a.lastIndexOf('@'), bt = email.lastIndexOf('@');
      if (at < 0 || bt < 0) return a === email;
      return a.slice(0, at) === email.slice(0, bt) && a.slice(at).toLowerCase() === email.slice(bt).toLowerCase();
    };
    const mails = this._names(0x81);
    for (const m of mails) if (same(m)) return m;
    if ((flags & 32) || (mails.length && !(flags & 1))) return undefined;
    for (const m of this._subjectValues('emailAddress')) if (same(m)) return m;
    return undefined;
  }

  checkIP(ip, flags) {
    const want = ipBytes(ip);
    if (!want) return undefined;
    for (const b of this._names(0x87)) if (Buffer.compare(b, want) === 0) return ip;
    return undefined;
  }

  checkIssued(other) {
    const o = other._p;
    if (!certs.sameBytes(this._p.issuerDer, o.subjectDer)) return false;
    if (o.keyUsage && !o.keyUsage.keyCertSign) return false;
    return true;
  }

  checkPrivateKey(handle) {
    const d = keys.dataOf(handle);
    const spki = keys.spkiOf(keys.publicOf(d));
    return !!spki && certs.sameBytes(Buffer.from(spki), this._p.spki);
  }

  verify(handle) {
    try {
      return require('internal/crypto_binding_pk').verifySigned(keys.dataOf(handle), this._der, this._sigAlg,
                                                                 this._tbs, this._sig);
    } catch {
      return false;
    }
  }
}

function parseX509(input) {
  let buf = keys.bytes(input);
  if (buf.length && buf[0] !== 0x30) {
    const pems = certs.pemCerts(buf.toString('latin1'));
    if (!pems.length) throw noStartLine();
    buf = pems[0];
  }
  try {
    return new X509Handle(buf);
  } catch {
    throw noStartLine();
  }
}

module.exports = { parseX509, X509Handle };
