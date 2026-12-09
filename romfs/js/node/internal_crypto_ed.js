// Ed25519 (RFC 8032) for the crypto binding: Mbed TLS has no EdDSA, so it
// is done here on BigInt, with SHA-512 from Mbed TLS. Ed448 is not here.
'use strict';

const nx = internal.nx;
const { Buffer } = require('buffer');

const P = (1n << 255n) - 19n;
const L = (1n << 252n) + 27742317777372353535851937790883648493n;

const mod = (a, m = P) => {
  const r = a % m;
  return r < 0n ? r + m : r;
};

function pow(b, e, m = P) {
  let r = 1n;
  b = mod(b, m);
  while (e > 0n) {
    if (e & 1n) r = (r * b) % m;
    b = (b * b) % m;
    e >>= 1n;
  }
  return r;
}

const inv = (a) => pow(a, P - 2n);
const D = mod(-121665n * inv(121666n));
const D2 = mod(2n * D);
const SQRT_M1 = pow(2n, (P - 1n) / 4n);

// Points in extended coordinates (X, Y, Z, T), x = X/Z, y = Y/Z, xy = T/Z.
const GY = mod(4n * inv(5n));
const GX = recoverX(GY, 0);
const G = [GX, GY, 1n, mod(GX * GY)];
const ZERO = [0n, 1n, 1n, 0n];

function add(p, q) {
  const A = mod((p[1] - p[0]) * (q[1] - q[0]));
  const B = mod((p[1] + p[0]) * (q[1] + q[0]));
  const C = mod(p[3] * D2 * q[3]);
  const Dd = mod(p[2] * 2n * q[2]);
  const E = B - A, F = Dd - C, Gg = Dd + C, H = B + A;
  return [mod(E * F), mod(Gg * H), mod(F * Gg), mod(E * H)];
}

function double(p) {
  const A = mod(p[0] * p[0]);
  const B = mod(p[1] * p[1]);
  const C = mod(2n * p[2] * p[2]);
  const H = A + B;
  const E = H - mod((p[0] + p[1]) * (p[0] + p[1]));
  const Gg = A - B;
  const F = C + Gg;
  return [mod(E * F), mod(Gg * H), mod(F * Gg), mod(E * H)];
}

function mul(s, p) {
  let r = ZERO, q = p;
  while (s > 0n) {
    if (s & 1n) r = add(r, q);
    q = double(q);
    s >>= 1n;
  }
  return r;
}

function recoverX(y, sign) {
  if (y >= P) return null;
  const x2 = mod((y * y - 1n) * inv(D * y * y + 1n));
  if (x2 === 0n) return sign ? null : 0n;
  let x = pow(x2, (P + 3n) / 8n);
  if (mod(x * x - x2) !== 0n) x = mod(x * SQRT_M1);
  if (mod(x * x - x2) !== 0n) return null;
  if (Number(x & 1n) !== sign) x = P - x;
  return x;
}

const le = (b) => {
  let v = 0n;
  for (let i = b.length - 1; i >= 0; i--) v = (v << 8n) | BigInt(b[i]);
  return v;
};

function toLe(v, n) {
  const out = Buffer.alloc(n);
  for (let i = 0; i < n; i++) {
    out[i] = Number(v & 0xffn);
    v >>= 8n;
  }
  return out;
}

function encode(p) {
  const zi = inv(p[2]);
  const x = mod(p[0] * zi), y = mod(p[1] * zi);
  const out = toLe(y, 32);
  out[31] |= Number(x & 1n) << 7;
  return out;
}

function decode(b) {
  if (b.length !== 32) return null;
  const c = Buffer.from(b);
  const sign = c[31] >> 7;
  c[31] &= 0x7f;
  const y = le(c);
  const x = recoverX(y, sign);
  if (x === null) return null;
  return [x, y, 1n, mod(x * y)];
}

function sha512(...parts) {
  const md = nx.mdNew('sha512');
  for (const p of parts) md.update(p);
  return Buffer.from(md.digest());
}

function expand(seed) {
  const h = sha512(seed);
  const a = Buffer.from(h.subarray(0, 32));
  a[0] &= 248;
  a[31] &= 127;
  a[31] |= 64;
  return { a: le(a), prefix: h.subarray(32) };
}

function ed25519Public(seed) {
  if (seed.length !== 32) return null;
  return encode(mul(expand(seed).a, G));
}

function ed25519Sign(seed, msg) {
  const { a, prefix } = expand(seed);
  const A = encode(mul(a, G));
  const r = mod(le(sha512(prefix, msg)), L);
  const R = encode(mul(r, G));
  const k = mod(le(sha512(R, A, msg)), L);
  const S = mod(r + k * a, L);
  return Buffer.concat([R, toLe(S, 32)]);
}

function ed25519Verify(pub, msg, sig) {
  if (sig.length !== 64) return false;
  const A = decode(pub);
  const R = decode(sig.subarray(0, 32));
  if (!A || !R) return false;
  const S = le(sig.subarray(32));
  if (S >= L) return false;
  const k = mod(le(sha512(sig.subarray(0, 32), pub, msg)), L);
  const left = encode(mul(S, G));
  const right = encode(add(R, mul(k, A)));
  return Buffer.compare(left, right) === 0;
}

module.exports = {
  ed25519Public, ed25519Sign, ed25519Verify,
  ed448Public: () => null,
};
