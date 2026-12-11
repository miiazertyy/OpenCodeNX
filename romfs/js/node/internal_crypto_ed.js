// Ed25519 and Ed448 (RFC 8032) for the crypto binding: Mbed TLS has no
// EdDSA, so it is done here on BigInt, with SHA-512 from Mbed TLS and
// SHAKE256 (for Ed448) from the JavaScript digests.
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

// ── Ed448: x^2 + y^2 = 1 + d x^2 y^2 over 2^448 - 2^224 - 1, points in
// projective coordinates (X, Y, Z), x = X/Z, y = Y/Z (RFC 8032 5.2) ──

const P4 = (1n << 448n) - (1n << 224n) - 1n;
const L4 = (1n << 446n) - 13818066809895115352007386748515426880336692474882178609894547503885n;
const D4 = P4 - 39081n;
const m4 = (a) => mod(a, P4);
const G4 = [
  224580040295924300187604334099896036246789641632564134246125461686950415467406032909029192869357953282578032075146446173674602635247710n,
  298819210078481492676017930443930673437544040154080242095928241372331506189835876003536878655418784733982303233503462500531545062832660n,
  1n,
];
const ZERO4 = [0n, 1n, 1n];

function add4(p, q) {
  const A = m4(p[2] * q[2]);
  const B = m4(A * A);
  const C = m4(p[0] * q[0]);
  const Dd = m4(p[1] * q[1]);
  const E = m4(D4 * C * Dd);
  const F = B - E, Gg = B + E;
  const H = m4((p[0] + p[1]) * (q[0] + q[1]));
  return [m4(A * F * (H - C - Dd)), m4(A * Gg * (Dd - C)), m4(F * Gg)];
}

function double4(p) {
  const B = m4((p[0] + p[1]) * (p[0] + p[1]));
  const C = m4(p[0] * p[0]);
  const Dd = m4(p[1] * p[1]);
  const E = C + Dd;
  const H = m4(p[2] * p[2]);
  const J = E - 2n * H;
  return [m4((B - E) * J), m4(E * (C - Dd)), m4(E * J)];
}

function mul4(s, p) {
  let r = ZERO4, q = p;
  while (s > 0n) {
    if (s & 1n) r = add4(r, q);
    q = double4(q);
    s >>= 1n;
  }
  return r;
}

function encode4(p) {
  const zi = pow(p[2], P4 - 2n, P4);
  const x = m4(p[0] * zi), y = m4(p[1] * zi);
  const out = toLe(y, 57);
  out[56] = Number(x & 1n) << 7;
  return out;
}

function decode4(b) {
  if (b.length !== 57 || (b[56] & 0x7f) !== 0) return null;
  const sign = b[56] >> 7;
  const y = le(b.subarray(0, 56));
  if (y >= P4) return null;
  const u = m4(y * y - 1n), v = m4(D4 * y * y - 1n);
  const x2 = m4(u * pow(v, P4 - 2n, P4));
  let x = pow(x2, (P4 + 1n) / 4n, P4);
  if (m4(x * x - x2) !== 0n) return null;
  if (x === 0n && sign) return null;
  if (Number(x & 1n) !== sign) x = P4 - x;
  return [x, y, 1n];
}

// SHAKE256 of dom4(0, empty context) and the parts, 114 bytes.
let jsHash;
function shake114(...parts) {
  jsHash ??= require('internal/crypto_jshash');
  const h = jsHash.makers.shake256(114);
  h.update(Buffer.from('SigEd448\0\0', 'latin1'));
  for (const p of parts) h.update(p);
  return h.digest();
}

function expand4(seed) {
  jsHash ??= require('internal/crypto_jshash');
  const h = jsHash.makers.shake256(114);
  h.update(seed);
  const d = h.digest();
  const a = Buffer.from(d.subarray(0, 57));
  a[0] &= 252;
  a[55] |= 128;
  a[56] = 0;
  return { a: le(a), prefix: d.subarray(57) };
}

function ed448Public(seed) {
  if (seed.length !== 57) return null;
  return encode4(mul4(expand4(seed).a, G4));
}

function ed448Sign(seed, msg) {
  const { a, prefix } = expand4(seed);
  const A = encode4(mul4(a, G4));
  const r = mod(le(shake114(prefix, msg)), L4);
  const R = encode4(mul4(r, G4));
  const k = mod(le(shake114(R, A, msg)), L4);
  return Buffer.concat([R, toLe(mod(r + k * a, L4), 57)]);
}

function ed448Verify(pub, msg, sig) {
  if (sig.length !== 114) return false;
  const A = decode4(pub);
  const R = decode4(sig.subarray(0, 57));
  if (!A || !R) return false;
  const S = le(sig.subarray(57));
  if (S >= L4) return false;
  const k = mod(le(shake114(sig.subarray(0, 57), pub, msg)), L4);
  return Buffer.compare(encode4(mul4(S, G4)), encode4(add4(R, mul4(k, A)))) === 0;
}

module.exports = {
  ed25519Public, ed25519Sign, ed25519Verify,
  ed448Public, ed448Sign, ed448Verify,
};
