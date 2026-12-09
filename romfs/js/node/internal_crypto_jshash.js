// node:internal/crypto_jshash — the digests OpenSSL has and Mbed TLS does
// not, in JavaScript: SHAKE128/256 (Keccak), SHA-512/224 and SHA-512/256,
// BLAKE2b-512, BLAKE2s-256 and SM3. Each is make(outLen) giving an object
// with update(bytes), digest() (a Buffer) and copy().
'use strict';

const { Buffer } = require('buffer');

// ── 64-bit words as (hi, lo) pairs of 32-bit numbers ──

// Integer roots, for the constants SHA-2 takes from the primes.
function iroot(n, k) {
  let x = 1n << BigInt(Math.ceil(n.toString(2).length / k) + 1);
  for (;;) {
    const y = ((BigInt(k) - 1n) * x + n / x ** (BigInt(k) - 1n)) / BigInt(k);
    if (y >= x) return x;
    x = y;
  }
}
const primes = (count) => {
  const out = [];
  for (let n = 2; out.length < count; n++) if (out.every((p) => n % p)) out.push(n);
  return out;
};
const M64 = (1n << 64n) - 1n;
// The first 64 bits of the fraction of each prime's k-th root.
const fracRoots = (count, k) => primes(count).map((p) => iroot(BigInt(p) << BigInt(64 * k), k) & M64);
const split = (v) => [Number(v >> 32n) | 0, Number(v & 0xffffffffn) | 0];

// ── SHA-512 with another IV (SHA-512/224 and /256) ──

const K512 = new Int32Array(160);
fracRoots(80, 3).forEach((v, i) => { [K512[2 * i], K512[2 * i + 1]] = split(v); });
const IV512 = fracRoots(8, 2);

function sha512Compress(H, b, off, W) {
  for (let i = 0; i < 32; i++) W[i] = b.readInt32BE(off + 4 * i);
  for (let i = 16; i < 80; i++) {
    const xh = W[2 * (i - 15)], xl = W[2 * (i - 15) + 1];
    // sigma0: rotr 1, rotr 8, shr 7
    const s0h = ((xh >>> 1) | (xl << 31)) ^ ((xh >>> 8) | (xl << 24)) ^ (xh >>> 7);
    const s0l = ((xl >>> 1) | (xh << 31)) ^ ((xl >>> 8) | (xh << 24)) ^ ((xl >>> 7) | (xh << 25));
    const yh = W[2 * (i - 2)], yl = W[2 * (i - 2) + 1];
    // sigma1: rotr 19, rotr 61, shr 6
    const s1h = ((yh >>> 19) | (yl << 13)) ^ ((yl >>> 29) | (yh << 3)) ^ (yh >>> 6);
    const s1l = ((yl >>> 19) | (yh << 13)) ^ ((yh >>> 29) | (yl << 3)) ^ ((yl >>> 6) | (yh << 26));
    let l = (s0l >>> 0) + (s1l >>> 0) + (W[2 * (i - 7) + 1] >>> 0) + (W[2 * (i - 16) + 1] >>> 0);
    const h = s0h + s1h + W[2 * (i - 7)] + W[2 * (i - 16)] + Math.floor(l / 0x100000000);
    W[2 * i] = h;
    W[2 * i + 1] = l;
  }
  let ah = H[0], al = H[1], bh = H[2], bl = H[3], ch = H[4], cl = H[5], dh = H[6], dl = H[7];
  let eh = H[8], el = H[9], fh = H[10], fl = H[11], gh = H[12], gl = H[13], hh = H[14], hl = H[15];
  for (let i = 0; i < 80; i++) {
    // Sigma1(e): rotr 14, 18, 41
    const S1h = ((eh >>> 14) | (el << 18)) ^ ((eh >>> 18) | (el << 14)) ^ ((el >>> 9) | (eh << 23));
    const S1l = ((el >>> 14) | (eh << 18)) ^ ((el >>> 18) | (eh << 14)) ^ ((eh >>> 9) | (el << 23));
    const chh = (eh & fh) ^ (~eh & gh), chl = (el & fl) ^ (~el & gl);
    let t1l = (hl >>> 0) + (S1l >>> 0) + (chl >>> 0) + (K512[2 * i + 1] >>> 0) + (W[2 * i + 1] >>> 0);
    const t1h = hh + S1h + chh + K512[2 * i] + W[2 * i] + Math.floor(t1l / 0x100000000);
    t1l >>>= 0;
    // Sigma0(a): rotr 28, 34, 39
    const S0h = ((ah >>> 28) | (al << 4)) ^ ((al >>> 2) | (ah << 30)) ^ ((al >>> 7) | (ah << 25));
    const S0l = ((al >>> 28) | (ah << 4)) ^ ((ah >>> 2) | (al << 30)) ^ ((ah >>> 7) | (al << 25));
    const mjh = (ah & bh) ^ (ah & ch) ^ (bh & ch), mjl = (al & bl) ^ (al & cl) ^ (bl & cl);
    const t2l = (S0l >>> 0) + (mjl >>> 0);
    const t2h = S0h + mjh + Math.floor(t2l / 0x100000000);
    hh = gh; hl = gl; gh = fh; gl = fl; fh = eh; fl = el;
    let x = (dl >>> 0) + t1l;
    eh = (dh + t1h + Math.floor(x / 0x100000000)) | 0; el = x | 0;
    dh = ch; dl = cl; ch = bh; cl = bl; bh = ah; bl = al;
    x = t1l + (t2l >>> 0);
    ah = (t1h + t2h + Math.floor(x / 0x100000000)) | 0; al = x | 0;
  }
  const v = [ah, al, bh, bl, ch, cl, dh, dl, eh, el, fh, fl, gh, gl, hh, hl];
  for (let i = 0; i < 16; i += 2) {
    const l = (H[i + 1] >>> 0) + (v[i + 1] >>> 0);
    H[i] = (H[i] + v[i] + Math.floor(l / 0x100000000)) | 0;
    H[i + 1] = l | 0;
  }
}

// Merkle–Damgård with a big-endian length (SHA-512's and SM3's).
class MdHash {
  constructor(block, lenBytes, state, compress, outLen) {
    this.block = block;
    this.lenBytes = lenBytes;
    this.H = state;
    this.compress = compress;
    this.outLen = outLen;
    this.buf = Buffer.alloc(block);
    this.pos = 0;
    this.total = 0;
    this.W = null;
  }
  update(data) {
    const d = Buffer.from(data.buffer ?? data, data.byteOffset ?? 0, data.byteLength ?? data.length);
    this.total += d.length;
    let i = 0;
    if (this.pos) {
      const n = Math.min(this.block - this.pos, d.length);
      d.copy(this.buf, this.pos, 0, n);
      this.pos += n;
      i = n;
      if (this.pos < this.block) return true;
      this.compress(this.H, this.buf, 0, this.W);
      this.pos = 0;
    }
    for (; i + this.block <= d.length; i += this.block) this.compress(this.H, d, i, this.W);
    if (i < d.length) {
      d.copy(this.buf, 0, i);
      this.pos = d.length - i;
    }
    return true;
  }
  digest() {
    const pad = Buffer.alloc(((this.pos + 1 + this.lenBytes + this.block - 1) & ~(this.block - 1)) - this.pos);
    pad[0] = 0x80;
    const bits = BigInt(this.total) * 8n;
    for (let i = 0; i < 8; i++) pad[pad.length - 1 - i] = Number((bits >> BigInt(8 * i)) & 0xffn);
    this.update(pad);
    const out = Buffer.alloc(this.H.length * 4);
    for (let i = 0; i < this.H.length; i++) out.writeInt32BE(this.H[i], 4 * i);
    return out.subarray(0, this.outLen);
  }
  copy() {
    const c = Object.create(Object.getPrototypeOf(this));
    Object.assign(c, this);
    c.H = this.H.slice();
    c.buf = Buffer.from(this.buf);
    return c;
  }
}

function sha512With(iv, outLen) {
  const h = new MdHash(128, 16, Int32Array.from(iv.flatMap(split)), sha512Compress, outLen);
  h.W = new Int32Array(160);
  return h;
}
// FIPS 180-4's SHA-512/t IVs: SHA-512 (with its IV xor a5..) of "SHA-512/t".
function sha512tIv(t) {
  const h = sha512With(IV512.map((v) => v ^ 0xa5a5a5a5a5a5a5a5n), 64);
  h.update(Buffer.from(`SHA-512/${t}`));
  const d = h.digest();
  return Array.from({ length: 8 }, (_, i) => d.readBigUInt64BE(8 * i));
}
let iv224, iv256;

// ── SM3 (GB/T 32905-2016) ──

const rotl = (x, n) => (x << n) | (x >>> (32 - n));
const SM3_IV = [0x7380166f, 0x4914b2b9, 0x172442d7, 0xda8a0600, 0xa96f30bc, 0x163138aa, 0xe38dee4d, 0xb0fb0e4e];
const P0 = (x) => x ^ rotl(x, 9) ^ rotl(x, 17);
const P1 = (x) => x ^ rotl(x, 15) ^ rotl(x, 23);

function sm3Compress(V, b, off, W) {
  for (let j = 0; j < 16; j++) W[j] = b.readInt32BE(off + 4 * j);
  for (let j = 16; j < 68; j++) {
    W[j] = P1(W[j - 16] ^ W[j - 9] ^ rotl(W[j - 3], 15)) ^ rotl(W[j - 13], 7) ^ W[j - 6];
  }
  let [A, B, C, D, E, F, G, H] = V;
  for (let j = 0; j < 64; j++) {
    const T = j < 16 ? 0x79cc4519 : 0x7a879d8a;
    const a12 = rotl(A, 12);
    const SS1 = rotl((a12 + E + rotl(T, j % 32)) | 0, 7);
    const SS2 = SS1 ^ a12;
    const FF = j < 16 ? A ^ B ^ C : (A & B) | (A & C) | (B & C);
    const GG = j < 16 ? E ^ F ^ G : (E & F) | (~E & G);
    const TT1 = (FF + D + SS2 + (W[j] ^ W[j + 4])) | 0;
    const TT2 = (GG + H + SS1 + W[j]) | 0;
    D = C; C = rotl(B, 9); B = A; A = TT1;
    H = G; G = rotl(F, 19); F = E; E = P0(TT2);
  }
  const v = [A, B, C, D, E, F, G, H];
  for (let i = 0; i < 8; i++) V[i] ^= v[i];
}

function sm3() {
  const h = new MdHash(64, 8, Int32Array.from(SM3_IV), sm3Compress, 32);
  h.W = new Int32Array(68);
  return h;
}

// ── BLAKE2 (RFC 7693) ──

const SIGMA = [
  [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15],
  [14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3],
  [11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4],
  [7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8],
  [9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13],
  [2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9],
  [12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11],
  [13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10],
  [6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5],
  [10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0],
];

// BLAKE2s: 32-bit words, IV of SHA-256 (SHA-512's high halves).
const IV2S = IV512.map((v) => Number(v >> 32n) | 0);
function blake2sCompress(h, b, off, t, last, v, m) {
  for (let i = 0; i < 16; i++) m[i] = b.readInt32LE(off + 4 * i);
  for (let i = 0; i < 8; i++) { v[i] = h[i]; v[i + 8] = IV2S[i]; }
  v[12] ^= t % 0x100000000;
  v[13] ^= Math.floor(t / 0x100000000);
  if (last) v[14] = ~v[14];
  const G = (a, b2, c, d, x, y) => {
    v[a] = (v[a] + v[b2] + x) | 0; v[d] = rotl(v[d] ^ v[a], 16);
    v[c] = (v[c] + v[d]) | 0; v[b2] = rotl(v[b2] ^ v[c], 20);
    v[a] = (v[a] + v[b2] + y) | 0; v[d] = rotl(v[d] ^ v[a], 24);
    v[c] = (v[c] + v[d]) | 0; v[b2] = rotl(v[b2] ^ v[c], 25);
  };
  for (let r = 0; r < 10; r++) {
    const s = SIGMA[r];
    G(0, 4, 8, 12, m[s[0]], m[s[1]]); G(1, 5, 9, 13, m[s[2]], m[s[3]]);
    G(2, 6, 10, 14, m[s[4]], m[s[5]]); G(3, 7, 11, 15, m[s[6]], m[s[7]]);
    G(0, 5, 10, 15, m[s[8]], m[s[9]]); G(1, 6, 11, 12, m[s[10]], m[s[11]]);
    G(2, 7, 8, 13, m[s[12]], m[s[13]]); G(3, 4, 9, 14, m[s[14]], m[s[15]]);
  }
  for (let i = 0; i < 8; i++) h[i] ^= v[i] ^ v[i + 8];
}

// BLAKE2b: 64-bit words as pairs (v[2i] high, v[2i+1] low).
const IV2B = Int32Array.from(IV512.flatMap(split));
function blake2bCompress(h, b, off, t, last, v, m) {
  for (let i = 0; i < 16; i++) { m[2 * i] = b.readInt32LE(off + 8 * i + 4); m[2 * i + 1] = b.readInt32LE(off + 8 * i); }
  for (let i = 0; i < 16; i++) { v[i] = h[i]; v[i + 16] = IV2B[i]; }
  v[25] ^= t % 0x100000000;
  v[24] ^= Math.floor(t / 0x100000000);
  if (last) { v[28] = ~v[28]; v[29] = ~v[29]; }
  const add = (a, b2) => {   // v[a] += v[b2]
    const l = (v[a + 1] >>> 0) + (v[b2 + 1] >>> 0);
    v[a] = (v[a] + v[b2] + Math.floor(l / 0x100000000)) | 0;
    v[a + 1] = l | 0;
  };
  const addm = (a, x) => {   // v[a] += m[x]
    const l = (v[a + 1] >>> 0) + (m[x + 1] >>> 0);
    v[a] = (v[a] + m[x] + Math.floor(l / 0x100000000)) | 0;
    v[a + 1] = l | 0;
  };
  const xorRot = (d, a, n) => {   // v[d] = rotr(v[d] ^ v[a], n)
    const hi = v[d] ^ v[a], lo = v[d + 1] ^ v[a + 1];
    if (n === 32) { v[d] = lo; v[d + 1] = hi; return; }
    if (n < 32) { v[d] = (hi >>> n) | (lo << (32 - n)); v[d + 1] = (lo >>> n) | (hi << (32 - n)); return; }
    const k = n - 32;
    v[d] = (lo >>> k) | (hi << (32 - k)); v[d + 1] = (hi >>> k) | (lo << (32 - k));
  };
  const G = (a, b2, c, d, x, y) => {
    a *= 2; b2 *= 2; c *= 2; d *= 2;
    add(a, b2); addm(a, 2 * x); xorRot(d, a, 32);
    add(c, d); xorRot(b2, c, 24);
    add(a, b2); addm(a, 2 * y); xorRot(d, a, 16);
    add(c, d); xorRot(b2, c, 63);
  };
  for (let r = 0; r < 12; r++) {
    const s = SIGMA[r % 10];
    G(0, 4, 8, 12, s[0], s[1]); G(1, 5, 9, 13, s[2], s[3]);
    G(2, 6, 10, 14, s[4], s[5]); G(3, 7, 11, 15, s[6], s[7]);
    G(0, 5, 10, 15, s[8], s[9]); G(1, 6, 11, 12, s[10], s[11]);
    G(2, 7, 8, 13, s[12], s[13]); G(3, 4, 9, 14, s[14], s[15]);
  }
  for (let i = 0; i < 16; i++) h[i] ^= v[i] ^ v[i + 16];
}

class Blake2 {
  constructor(wide, outLen) {
    this.wide = wide;
    this.block = wide ? 128 : 64;
    this.outLen = outLen;
    if (wide) {
      this.h = IV2B.slice();
      this.h[1] ^= 0x01010000 ^ outLen;
      this.v = new Int32Array(32);
      this.m = new Int32Array(32);
    } else {
      this.h = Int32Array.from(IV2S);
      this.h[0] ^= 0x01010000 ^ outLen;
      this.v = new Int32Array(16);
      this.m = new Int32Array(16);
    }
    this.buf = Buffer.alloc(this.block);
    this.pos = 0;
    this.t = 0;
  }
  compress(b, off, last) {
    (this.wide ? blake2bCompress : blake2sCompress)(this.h, b, off, this.t, last, this.v, this.m);
  }
  update(data) {
    const d = Buffer.from(data.buffer ?? data, data.byteOffset ?? 0, data.byteLength ?? data.length);
    // The last block is compressed in digest(), so a full one waits.
    for (let i = 0; i < d.length;) {
      if (this.pos === this.block) {
        this.t += this.block;
        this.compress(this.buf, 0, false);
        this.pos = 0;
      }
      const n = Math.min(this.block - this.pos, d.length - i);
      d.copy(this.buf, this.pos, i, i + n);
      this.pos += n;
      i += n;
    }
    return true;
  }
  digest() {
    this.t += this.pos;
    this.buf.fill(0, this.pos);
    this.compress(this.buf, 0, true);
    const out = Buffer.alloc(this.h.length * 4);
    if (this.wide) {
      for (let i = 0; i < 8; i++) { out.writeInt32LE(this.h[2 * i + 1], 8 * i); out.writeInt32LE(this.h[2 * i], 8 * i + 4); }
    } else {
      for (let i = 0; i < 8; i++) out.writeInt32LE(this.h[i], 4 * i);
    }
    return out.subarray(0, this.outLen);
  }
  copy() {
    const c = Object.create(Blake2.prototype);
    Object.assign(c, this);
    c.h = this.h.slice();
    c.buf = Buffer.from(this.buf);
    c.v = this.v.slice();
    c.m = this.m.slice();
    return c;
  }
}

// ── Keccak (FIPS 202): SHAKE128 and SHAKE256 ──

const RC = [];
{
  // The round constants from FIPS 202's LFSR.
  let r = 1;
  const bit = () => {
    const out = r & 1;
    r = (r & 0x80) ? ((r << 1) ^ 0x71) & 0xff : (r << 1) & 0xff;
    return out;
  };
  for (let i = 0; i < 24; i++) {
    let v = 0n;
    for (let j = 0; j < 7; j++) if (bit()) v |= 1n << BigInt((1 << j) - 1);
    RC.push(split(v));
  }
}
// rho offsets, by lane x + 5y.
const RHO = [0, 1, 62, 28, 27, 36, 44, 6, 55, 20, 3, 10, 43, 25, 39, 41, 45, 15, 21, 8, 18, 2, 61, 56, 14];

// s: lanes as pairs, s[2i] low and s[2i+1] high.
function keccakF(s) {
  const C = new Int32Array(10), B = new Int32Array(50);
  for (let round = 0; round < 24; round++) {
    for (let x = 0; x < 5; x++) {
      C[2 * x] = s[2 * x] ^ s[2 * x + 10] ^ s[2 * x + 20] ^ s[2 * x + 30] ^ s[2 * x + 40];
      C[2 * x + 1] = s[2 * x + 1] ^ s[2 * x + 11] ^ s[2 * x + 21] ^ s[2 * x + 31] ^ s[2 * x + 41];
    }
    for (let x = 0; x < 5; x++) {
      const p = (x + 4) % 5, n = (x + 1) % 5;
      const dl = C[2 * p] ^ ((C[2 * n] << 1) | (C[2 * n + 1] >>> 31));
      const dh = C[2 * p + 1] ^ ((C[2 * n + 1] << 1) | (C[2 * n] >>> 31));
      for (let y = 0; y < 25; y += 5) { s[2 * (x + y)] ^= dl; s[2 * (x + y) + 1] ^= dh; }
    }
    for (let x = 0; x < 5; x++) {
      for (let y = 0; y < 5; y++) {
        const i = x + 5 * y, to = y + 5 * ((2 * x + 3 * y) % 5), r = RHO[i];
        const lo = s[2 * i], hi = s[2 * i + 1];
        let nl, nh;
        if (r === 0) { nl = lo; nh = hi; } else if (r < 32) {
          nl = (lo << r) | (hi >>> (32 - r)); nh = (hi << r) | (lo >>> (32 - r));
        } else if (r === 32) { nl = hi; nh = lo; } else {
          const k = r - 32;
          nl = (hi << k) | (lo >>> (32 - k)); nh = (lo << k) | (hi >>> (32 - k));
        }
        B[2 * to] = nl; B[2 * to + 1] = nh;
      }
    }
    for (let y = 0; y < 25; y += 5) {
      for (let x = 0; x < 5; x++) {
        const a = 2 * (y + x), b = 2 * (y + (x + 1) % 5), c = 2 * (y + (x + 2) % 5);
        s[a] = B[a] ^ (~B[b] & B[c]);
        s[a + 1] = B[a + 1] ^ (~B[b + 1] & B[c + 1]);
      }
    }
    s[0] ^= RC[round][1];
    s[1] ^= RC[round][0];
  }
}

class Shake {
  constructor(rate, outLen) {
    this.rate = rate;
    this.outLen = outLen;
    this.s = new Int32Array(50);
    this.pos = 0;
  }
  xorByte(i, b) {
    const lane = i >> 3, k = i & 7;
    this.s[2 * lane + (k >> 2)] ^= b << (8 * (k & 3));
  }
  update(data) {
    const d = Buffer.from(data.buffer ?? data, data.byteOffset ?? 0, data.byteLength ?? data.length);
    for (let i = 0; i < d.length; i++) {
      this.xorByte(this.pos++, d[i]);
      if (this.pos === this.rate) { keccakF(this.s); this.pos = 0; }
    }
    return true;
  }
  digest() {
    this.xorByte(this.pos, 0x1f);
    this.xorByte(this.rate - 1, 0x80);
    keccakF(this.s);
    const out = Buffer.alloc(this.outLen);
    for (let i = 0, p = 0; i < this.outLen; i++, p++) {
      if (p === this.rate) { keccakF(this.s); p = 0; }
      out[i] = (this.s[2 * (p >> 3) + ((p & 7) >> 2)] >>> (8 * (p & 3))) & 0xff;
    }
    return out;
  }
  copy() {
    const c = new Shake(this.rate, this.outLen);
    c.s = this.s.slice();
    c.pos = this.pos;
    return c;
  }
}

// name -> (outLen) => digest
const makers = {
  'shake128': (n = 16) => new Shake(168, n),
  'shake256': (n = 32) => new Shake(136, n),
  'sha512-224': () => sha512With(iv224 ??= sha512tIv(224), 28),
  'sha512-256': () => sha512With(iv256 ??= sha512tIv(256), 32),
  'blake2b512': () => new Blake2(true, 64),
  'blake2s256': () => new Blake2(false, 32),
  'sm3': () => sm3(),
};

module.exports = { makers };
