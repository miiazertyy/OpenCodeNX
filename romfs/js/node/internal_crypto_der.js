// DER and PEM for the crypto binding (internal_crypto_binding.js): the key
// formats OpenSSL reads and writes (PKCS#1, PKCS#8, SPKI, SEC1, encrypted
// PKCS#8, legacy encrypted PEM), read and written here in JS.
'use strict';

const { Buffer } = require('buffer');

class DerError extends Error {}

// The element at `off`: its tag, where its content starts and ends.
function read(buf, off = 0, limit = buf.length) {
  if (off + 2 > limit) throw new DerError('truncated');
  const tag = buf[off];
  let len = buf[off + 1];
  let start = off + 2;
  if (len & 0x80) {
    const n = len & 0x7f;
    if (n === 0 || n > 4) throw new DerError('bad length');
    len = 0;
    for (let i = 0; i < n; i++) {
      if (start + i >= limit) throw new DerError('truncated');
      len = len * 256 + buf[start + i];
    }
    start += n;
  }
  const end = start + len;
  if (end > limit) throw new DerError('truncated');
  return { tag, start, end, off };
}

// The elements inside a constructed one.
function children(buf, el) {
  const out = [];
  for (let off = el.start; off < el.end;) {
    const c = read(buf, off, el.end);
    out.push(c);
    off = c.end;
  }
  return out;
}

// The one element a buffer holds, with nothing after it.
function whole(buf, tag) {
  const el = read(buf, 0);
  if (el.end !== buf.length) throw new DerError('trailing data');
  if (tag !== undefined && el.tag !== tag) throw new DerError('wrong tag');
  return el;
}

function expect(el, tag) {
  if (!el || el.tag !== tag) throw new DerError('wrong tag');
  return el;
}

function content(buf, el) {
  return buf.subarray(el.start, el.end);
}

function raw(buf, el) {
  return buf.subarray(el.off, el.end);
}

// An INTEGER's magnitude, without the sign byte (it must be positive).
function uint(buf, el) {
  expect(el, 0x02);
  let b = content(buf, el);
  if (b.length && b[0] & 0x80) throw new DerError('negative');
  while (b.length > 1 && b[0] === 0) b = b.subarray(1);
  return b;
}

function small(buf, el) {
  const b = uint(buf, el);
  let v = 0;
  for (const x of b) v = v * 256 + x;
  return v;
}

function oid(buf, el) {
  expect(el, 0x06);
  const b = content(buf, el);
  if (!b.length) return '';
  const arcs = [];
  let v = 0;
  for (let i = 0; i < b.length; i++) {
    v = v * 128 + (b[i] & 0x7f);
    if (!(b[i] & 0x80)) {
      if (!arcs.length) {
        const first = v < 40 ? 0 : v < 80 ? 1 : 2;
        arcs.push(first, v - first * 40);
      } else {
        arcs.push(v);
      }
      v = 0;
    }
  }
  return arcs.join('.');
}

// ── Writing ──

function lengthBytes(n) {
  if (n < 0x80) return [n];
  const out = [];
  while (n > 0) {
    out.unshift(n & 0xff);
    n = Math.floor(n / 256);
  }
  return [0x80 | out.length, ...out];
}

function tlv(tag, ...parts) {
  const body = Buffer.concat(parts.map((p) => (Buffer.isBuffer(p) ? p : Buffer.from(p))));
  return Buffer.concat([Buffer.from([tag, ...lengthBytes(body.length)]), body]);
}

const seq = (...parts) => tlv(0x30, ...parts);
const octets = (b) => tlv(0x04, b);
const bits = (b) => tlv(0x03, Buffer.from([0]), b);
const nul = () => Buffer.from([0x05, 0x00]);
const ctx = (n, ...parts) => tlv(0xa0 | n, ...parts);

// A positive INTEGER from big-endian bytes, or a number.
function int(v) {
  let b;
  if (typeof v === 'number') {
    const out = [];
    do {
      out.unshift(v & 0xff);
      v = Math.floor(v / 256);
    } while (v > 0);
    b = Buffer.from(out);
  } else {
    b = Buffer.from(v);
    let i = 0;
    while (i < b.length - 1 && b[i] === 0) i++;
    b = b.subarray(i);
    if (!b.length) b = Buffer.from([0]);
  }
  if (b[0] & 0x80) b = Buffer.concat([Buffer.from([0]), b]);
  return tlv(0x02, b);
}

function oidBytes(text) {
  const arcs = text.split('.').map(Number);
  const out = [];
  const push = (v) => {
    const tmp = [v & 0x7f];
    v = Math.floor(v / 128);
    while (v > 0) {
      tmp.unshift(0x80 | (v & 0x7f));
      v = Math.floor(v / 128);
    }
    out.push(...tmp);
  };
  push(arcs[0] * 40 + arcs[1]);
  for (let i = 2; i < arcs.length; i++) push(arcs[i]);
  return tlv(0x06, Buffer.from(out));
}

// ── PEM ──

// Each block in PEM text: its label, its headers (Proc-Type, DEK-Info) and
// its bytes.
function pemBlocks(text) {
  const out = [];
  const re = /-----BEGIN ([^-\r\n]+)-----\r?\n([\s\S]*?)-----END \1-----/g;
  let m;
  while ((m = re.exec(text)) !== null) {
    const lines = m[2].split(/\r?\n/);
    const headers = {};
    let i = 0;
    if (lines.some((l) => l.includes(':'))) {
      for (; i < lines.length && lines[i].includes(':'); i++) {
        const c = lines[i].indexOf(':');
        headers[lines[i].slice(0, c).trim()] = lines[i].slice(c + 1).trim();
      }
    }
    const b64 = lines.slice(i).join('').replace(/\s+/g, '');
    if (!/^[A-Za-z0-9+/]*={0,2}$/.test(b64)) continue;
    out.push({ label: m[1], headers, der: Buffer.from(b64, 'base64') });
  }
  return out;
}

function pem(label, der, headers) {
  let s = `-----BEGIN ${label}-----\n`;
  if (headers) {
    for (const k of Object.keys(headers)) s += `${k}: ${headers[k]}\n`;
    s += '\n';
  }
  const b64 = Buffer.from(der).toString('base64');
  for (let i = 0; i < b64.length; i += 64) s += b64.slice(i, i + 64) + '\n';
  return s + `-----END ${label}-----\n`;
}

module.exports = {
  DerError, read, children, whole, expect, content, raw, uint, small, oid,
  tlv, seq, octets, bits, nul, ctx, int, oidBytes, pemBlocks, pem,
};
