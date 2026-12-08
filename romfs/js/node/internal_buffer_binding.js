// The natives Node's buffer.js and internal/buffer.js call (its C++
// internalBinding('buffer')), written in JavaScript on nx's UTF-8 codec,
// with the same results, return codes and errors.
'use strict';

const nx = internal.nx;
const kMaxLength = Number.MAX_SAFE_INTEGER;
const kStringMaxLength = 536870888;

function bytesOf(v) {
  if (v instanceof Uint8Array) return v;
  if (ArrayBuffer.isView(v)) return new Uint8Array(v.buffer, v.byteOffset, v.byteLength);
  return new Uint8Array(v);
}

function outOfRange() {
  return internal.codeError(RangeError, 'ERR_OUT_OF_RANGE', 'Index out of range');
}
function oob(name) {
  return internal.codeError(RangeError, 'ERR_BUFFER_OUT_OF_BOUNDS',
    name ? `"${name}" is outside of buffer bounds` : 'Attempt to access memory outside buffer bounds');
}

// The start and end of a slice, as Node's ParseArrayIndex and StringSlice.
function sliceRange(buf, start, end) {
  const len = buf.length;
  start = start === undefined ? 0 : Math.trunc(+start) || 0;
  end = end === undefined ? len : Math.trunc(+end) || 0;
  if (start < 0 || end < 0) throw outOfRange();
  if (end < start) end = start;
  if (end > len) throw outOfRange();
  return [start, end];
}

// ── Strings out of bytes ──

function latin1(bytes, start, end, mask) {
  let out = '';
  for (let i = start; i < end; i += 8192) {
    const part = bytes.subarray(i, Math.min(end, i + 8192));
    out += String.fromCharCode.apply(null, mask ? part.map((b) => b & 0x7f) : part);
  }
  return out;
}

const hexTable = [];
for (let i = 0; i < 256; i++) hexTable.push((i < 16 ? '0' : '') + i.toString(16));

const b64chars = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/';
const b64urlchars = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_';
function base64Encode(bytes, start, end, url) {
  const chars = url ? b64urlchars : b64chars;
  const parts = [];
  let s = '';
  let i = start;
  for (; i + 2 < end; i += 3) {
    const n = (bytes[i] << 16) | (bytes[i + 1] << 8) | bytes[i + 2];
    s += chars[n >> 18] + chars[(n >> 12) & 63] + chars[(n >> 6) & 63] + chars[n & 63];
    if (s.length > 8192) {
      parts.push(s);
      s = '';
    }
  }
  if (end - i === 1) {
    const n = bytes[i] << 16;
    s += chars[n >> 18] + chars[(n >> 12) & 63] + (url ? '' : '==');
  } else if (end - i === 2) {
    const n = (bytes[i] << 16) | (bytes[i + 1] << 8);
    s += chars[n >> 18] + chars[(n >> 12) & 63] + chars[(n >> 6) & 63] + (url ? '' : '=');
  }
  parts.push(s);
  return parts.join('');
}

function slicer(fn) {
  return function (start, end) {
    const bytes = bytesOf(this);
    [start, end] = sliceRange(bytes, start, end);
    return fn(bytes, start, end);
  };
}

const utf8Slice = slicer((b, s, e) => (s === e ? '' : nx.utf8Decode(b.subarray(s, e))));
const latin1Slice = slicer((b, s, e) => latin1(b, s, e, false));
const asciiSlice = slicer((b, s, e) => latin1(b, s, e, true));
const hexSlice = slicer((b, s, e) => {
  let out = '';
  for (let i = s; i < e; i++) out += hexTable[b[i]];
  return out;
});
const ucs2Slice = slicer((b, s, e) => {
  let out = '';
  const n = s + ((e - s) & ~1);
  for (let i = s; i < n; i += 2) out += String.fromCharCode(b[i] | (b[i + 1] << 8));
  return out;
});
const base64Slice = slicer((b, s, e) => base64Encode(b, s, e, false));
const base64urlSlice = slicer((b, s, e) => base64Encode(b, s, e, true));

// ── Bytes out of strings ──

function utf8Bytes(str) {
  str = `${str}`;
  if (!str.isWellFormed()) str = str.toWellFormed();
  return new Uint8Array(nx.utf8Encode(str));
}

function byteLengthUtf8(str) {
  str = `${str}`;
  let n = 0;
  for (let i = 0; i < str.length; i++) {
    const c = str.charCodeAt(i);
    if (c < 0x80) n += 1;
    else if (c < 0x800) n += 2;
    else if (c >= 0xD800 && c <= 0xDBFF && i + 1 < str.length) {
      const d = str.charCodeAt(i + 1);
      if (d >= 0xDC00 && d <= 0xDFFF) {
        n += 4;
        i++;
      } else n += 3;
    } else n += 3;
  }
  return n;
}

// Where a write goes: Node's StringWrite checks.
function writeRange(buf, offset, length) {
  offset = offset === undefined ? 0 : Math.trunc(+offset) || 0;
  if (offset < 0 || offset > buf.length) throw oob('offset');
  length = length === undefined ? buf.length - offset : Math.trunc(+length) || 0;
  if (length < 0) throw oob('length');
  return [offset, Math.min(buf.length - offset, length)];
}

function utf8WriteStatic(buf, string, offset, length) {
  const bytes = bytesOf(buf);
  [offset, length] = writeRange(bytes, offset, length);
  if (length === 0) return 0;
  const enc = utf8Bytes(string);
  let n = Math.min(enc.length, length);
  // Never a part of a character.
  if (n < enc.length) while (n > 0 && (enc[n] & 0xC0) === 0x80) n--;
  bytes.set(n === enc.length ? enc : enc.subarray(0, n), offset);
  return n;
}

function latin1WriteStatic(buf, string, offset, length) {
  const bytes = bytesOf(buf);
  [offset, length] = writeRange(bytes, offset, length);
  string = `${string}`;
  const n = Math.min(string.length, length);
  for (let i = 0; i < n; i++) bytes[offset + i] = string.charCodeAt(i) & 0xff;
  return n;
}
const asciiWriteStatic = latin1WriteStatic;

function ucs2Write(string, offset, length) {
  const bytes = bytesOf(this);
  [offset, length] = writeRange(bytes, offset, length);
  string = `${string}`;
  const n = Math.min(string.length, length >>> 1);
  for (let i = 0; i < n; i++) {
    const c = string.charCodeAt(i);
    bytes[offset + 2 * i] = c & 0xff;
    bytes[offset + 2 * i + 1] = c >> 8;
  }
  return n * 2;
}

function hexValue(c) {
  if (c >= 48 && c <= 57) return c - 48;
  if (c >= 65 && c <= 70) return c - 55;
  if (c >= 97 && c <= 102) return c - 87;
  return -1;
}
function hexDecodeInto(bytes, offset, max, string) {
  let n = 0;
  for (let i = 0; n < max && i + 1 < string.length; i += 2) {
    const a = hexValue(string.charCodeAt(i)), b = hexValue(string.charCodeAt(i + 1));
    if (a < 0 || b < 0) break;
    bytes[offset + n++] = (a << 4) | b;
  }
  return n;
}
function hexWrite(string, offset, length) {
  const bytes = bytesOf(this);
  [offset, length] = writeRange(bytes, offset, length);
  return hexDecodeInto(bytes, offset, length, `${string}`);
}

// Node's base64 decoder: both alphabets, characters outside them skipped,
// stops at the first '=' padding.
const unb64 = new Int8Array(256).fill(-1);
for (let i = 0; i < 64; i++) {
  unb64[b64chars.charCodeAt(i)] = i;
  unb64[b64urlchars.charCodeAt(i)] = i;
}
function base64DecodeInto(bytes, offset, max, string) {
  let n = 0, acc = 0, bits = 0;
  for (let i = 0; i < string.length && n < max; i++) {
    const c = string.charCodeAt(i);
    if (c === 61) break;
    const v = c < 256 ? unb64[c] : -1;
    if (v < 0) continue;
    acc = (acc << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      bytes[offset + n++] = (acc >> bits) & 0xff;
    }
  }
  return n;
}
function base64Write(string, offset, length) {
  const bytes = bytesOf(this);
  [offset, length] = writeRange(bytes, offset, length);
  return base64DecodeInto(bytes, offset, length, `${string}`);
}
const base64urlWrite = base64Write;

// A string's bytes in an encoding (for fill and indexOf).
function encodeString(str, enc) {
  switch (enc) {
    case 'utf8': case 'utf-8': case 1: return utf8Bytes(str);
    case 'ucs2': case 'utf16le': case 3: {
      const b = new Uint8Array(str.length * 2);
      for (let i = 0; i < str.length; i++) {
        const c = str.charCodeAt(i);
        b[2 * i] = c & 0xff;
        b[2 * i + 1] = c >> 8;
      }
      return b;
    }
    case 'latin1': case 'binary': case 'ascii': case 0: case 4: {
      const b = new Uint8Array(str.length);
      for (let i = 0; i < str.length; i++) b[i] = str.charCodeAt(i) & 0xff;
      return b;
    }
    case 'hex': case 5: {
      const b = new Uint8Array(str.length >>> 1);
      return b.subarray(0, hexDecodeInto(b, 0, b.length, str));
    }
    case 'base64': case 'base64url': case 2: case 7: {
      const b = new Uint8Array(Math.ceil(str.length * 3 / 4));
      return b.subarray(0, base64DecodeInto(b, 0, b.length, str));
    }
    default: return utf8Bytes(str);
  }
}

// ── The rest of the binding ──

function compareBytes(a, as, ae, b, bs, be) {
  const n = Math.min(ae - as, be - bs);
  for (let i = 0; i < n; i++) {
    const d = a[as + i] - b[bs + i];
    if (d) return d > 0 ? 1 : -1;
  }
  const la = ae - as, lb = be - bs;
  return la > lb ? 1 : la < lb ? -1 : 0;
}

function compare(a, b) {
  a = bytesOf(a);
  b = bytesOf(b);
  return compareBytes(a, 0, a.length, b, 0, b.length);
}

function compareOffset(source, target, targetStart, sourceStart, targetEnd, sourceEnd) {
  source = bytesOf(source);
  target = bytesOf(target);
  if (sourceStart > source.length) throw internal.codeError(RangeError, 'ERR_OUT_OF_RANGE', 'The value of "sourceStart" is out of range.');
  if (targetStart > target.length) throw internal.codeError(RangeError, 'ERR_OUT_OF_RANGE', 'The value of "targetStart" is out of range.');
  const toCmp = Math.min(sourceEnd - sourceStart, targetEnd - targetStart, source.length - sourceStart);
  if (toCmp > 0) {
    for (let i = 0; i < toCmp; i++) {
      const d = source[sourceStart + i] - target[targetStart + i];
      if (d) return d > 0 ? 1 : -1;
    }
  }
  const la = sourceEnd - sourceStart, lb = targetEnd - targetStart;
  return la > lb ? 1 : la < lb ? -1 : 0;
}

function copy(source, target, targetStart, sourceStart, nb) {
  source = bytesOf(source);
  target = bytesOf(target);
  target.set(source.subarray(sourceStart, sourceStart + nb), targetStart);
  return nb;
}

function fill(buf, value, start, end, encoding) {
  const bytes = bytesOf(buf);
  start = start >>> 0;
  end = end >>> 0;
  const fillLength = end - start;
  if (start > end || fillLength + start > bytes.length) return -2;
  let strLength;
  if (ArrayBuffer.isView(value)) {
    const src = bytesOf(value);
    strLength = src.length;
    bytes.set(src.subarray(0, Math.min(strLength, fillLength)), start);
  } else if (typeof value !== 'string') {
    Uint8Array.prototype.fill.call(bytes, Number(value) & 255, start, end);
    return undefined;
  } else {
    const enc = encodeString(value, encoding);
    strLength = enc.length;
    bytes.set(enc.subarray(0, Math.min(strLength, fillLength)), start);
    if (encoding !== 'utf8' && encoding !== 'ucs2' && encoding !== 'utf16le') strLength = Math.min(strLength, fillLength);
  }
  if (strLength >= fillLength) return undefined;
  if (strLength === 0) return -1;
  let inThere = strLength;
  while (inThere < fillLength - inThere) {
    bytes.copyWithin(start + inThere, start, start + inThere);
    inThere *= 2;
  }
  if (inThere < fillLength) bytes.copyWithin(start + inThere, start, start + fillLength - inThere);
  return undefined;
}

function isAscii(v) {
  const b = bytesOf(v);
  for (let i = 0; i < b.length; i++) if (b[i] > 0x7f) return false;
  return true;
}

function isUtf8(v) {
  const b = bytesOf(v);
  let i = 0;
  while (i < b.length) {
    const c = b[i];
    if (c < 0x80) { i++; continue; }
    let len, min;
    if (c >= 0xC2 && c <= 0xDF) { len = 2; min = 0x80; } else if (c >= 0xE0 && c <= 0xEF) { len = 3; min = 0x800; } else if (c >= 0xF0 && c <= 0xF4) { len = 4; min = 0x10000; } else return false;
    if (i + len > b.length) return false;
    let cp = c & (0xFF >> (len + 1));
    for (let k = 1; k < len; k++) {
      if ((b[i + k] & 0xC0) !== 0x80) return false;
      cp = (cp << 6) | (b[i + k] & 0x3F);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    i += len;
  }
  return true;
}

// Node's IndexOfOffset.
function indexOfOffset(length, offset, needleLength, isForward) {
  if (offset < 0) {
    if (offset + length >= 0) return length + offset;
    if (isForward || needleLength === 0) return 0;
    return -1;
  }
  if (offset + needleLength <= length) return offset;
  if (needleLength === 0) return length;
  if (isForward) return -1;
  return length - 1;
}

function searchBytes(hay, needle, offset, isForward, step) {
  const n = needle.length;
  if (isForward) {
    for (let i = offset; i + n <= hay.length; i += step) {
      let k = 0;
      while (k < n && hay[i + k] === needle[k]) k++;
      if (k === n) return i;
    }
  } else {
    for (let i = Math.min(offset, hay.length - n); i >= 0; i -= step) {
      let k = 0;
      while (k < n && hay[i + k] === needle[k]) k++;
      if (k === n) return i;
    }
  }
  return -1;
}

function indexOfBytes(hay, needle, offset, enc, isForward) {
  const opt = indexOfOffset(hay.length, offset, needle.length, isForward);
  if (needle.length === 0) return opt;
  if (hay.length === 0 || opt <= -1) return -1;
  if ((isForward && needle.length + opt > hay.length) || needle.length > hay.length) return -1;
  if (enc === 3) {
    if (hay.length < 2 || needle.length < 2) return -1;
    const start = opt - (opt & 1);
    return searchBytes(hay, needle.subarray(0, needle.length & ~1), start, isForward, 2);
  }
  return searchBytes(hay, needle, opt, isForward, 1);
}

function indexOfString(buf, val, offset, enc, isForward) {
  return indexOfBytes(bytesOf(buf), encodeString(`${val}`, enc), Math.trunc(offset), enc, isForward);
}
function indexOfBuffer(buf, val, offset, enc, isForward) {
  return indexOfBytes(bytesOf(buf), bytesOf(val), Math.trunc(offset), enc, isForward);
}
function indexOfNumber(buf, val, offset, isForward) {
  const b = bytesOf(buf);
  const opt = indexOfOffset(b.length, Math.trunc(offset), 1, isForward);
  if (opt <= -1 || b.length === 0) return -1;
  // Uint8Array's own: a Buffer's indexOf would come back here.
  return isForward ? Uint8Array.prototype.indexOf.call(b, val & 0xff, opt) : Uint8Array.prototype.lastIndexOf.call(b, val & 0xff, opt);
}

function swap(buf, size) {
  const b = bytesOf(buf);
  for (let i = 0; i + size <= b.length; i += size) {
    for (let a = i, z = i + size - 1; a < z; a++, z--) {
      const t = b[a];
      b[a] = b[z];
      b[z] = t;
    }
  }
  return buf;
}

// WHATWG forgiving base64 (atob): a latin1 string, or Node's error codes.
function atob(input) {
  let s = input.replace(/[\t\n\f\r ]/g, '');
  if (s.length % 4 === 0) s = s.replace(/={1,2}$/, '');
  if (/[^A-Za-z0-9+/]/.test(s)) return -2;
  if (s.length % 4 === 1) return -1;
  const b = new Uint8Array(Math.floor(s.length * 3 / 4));
  base64DecodeInto(b, 0, b.length, s);
  return latin1(b, 0, b.length, false);
}

function btoa(input) {
  const b = new Uint8Array(input.length);
  for (let i = 0; i < input.length; i++) {
    const c = input.charCodeAt(i);
    if (c > 0xff) return -1;
    b[i] = c;
  }
  return base64Encode(b, 0, b.length, false);
}

module.exports = {
  kMaxLength, kStringMaxLength, byteLengthUtf8, compare, compareOffset, copy, fill, isAscii, isUtf8,
  indexOfBuffer, indexOfNumber, indexOfString, swap16: (b) => swap(b, 2), swap32: (b) => swap(b, 4),
  swap64: (b) => swap(b, 8), atob, btoa,
  asciiSlice, base64Slice, base64urlSlice, latin1Slice, hexSlice, ucs2Slice, utf8Slice,
  asciiWriteStatic, base64Write, base64urlWrite, latin1WriteStatic, hexWrite, ucs2Write, utf8WriteStatic,
  createUnsafeArrayBuffer: (size) => new ArrayBuffer(size),
  // For other modules: a string's bytes in an encoding, and back.
  encodeString, utf8Bytes,
};
