// The natives of Node's internal/url.js (its C++ internalBinding('url'), on
// the ada library), in JavaScript: the WHATWG URL Standard's parser, with
// its setters (state overrides), and the components ada reports.
'use strict';

const OMITTED = 4294967295;
const special = { __proto__: null, ftp: 21, file: null, http: 80, https: 443, ws: 80, wss: 443 };
const schemeTypes = { __proto__: null, http: 0, https: 2, ws: 3, ftp: 4, wss: 5, file: 6 };

// ── Percent-encoding ──

const isC0 = (c) => c < 0x20 || c > 0x7E;
const isFragmentSet = (c) => isC0(c) || c === 0x20 || c === 0x22 || c === 0x3C || c === 0x3E || c === 0x60;
const isQuerySet = (c) => isC0(c) || c === 0x20 || c === 0x22 || c === 0x23 || c === 0x3C || c === 0x3E;
const isSpecialQuerySet = (c) => isQuerySet(c) || c === 0x27;
const isPathSet = (c) => isQuerySet(c) || c === 0x3F || c === 0x60 || c === 0x7B || c === 0x7D;
const isUserinfoSet = (c) => isPathSet(c) || c === 0x2F || c === 0x3A || c === 0x3B || c === 0x3D || c === 0x40 ||
  (c >= 0x5B && c <= 0x5E) || c === 0x7C;
const isComponentSet = (c) => isUserinfoSet(c) || (c >= 0x24 && c <= 0x26) || c === 0x2B || c === 0x2C;
const isUrlencodedSet = (c) => isComponentSet(c) || c === 0x21 || (c >= 0x27 && c <= 0x29) || c === 0x7E;

const hex = '0123456789ABCDEF';
function utf8Of(cp) {
  if (cp < 0x80) return [cp];
  if (cp < 0x800) return [0xC0 | (cp >> 6), 0x80 | (cp & 63)];
  if (cp < 0x10000) return [0xE0 | (cp >> 12), 0x80 | ((cp >> 6) & 63), 0x80 | (cp & 63)];
  return [0xF0 | (cp >> 18), 0x80 | ((cp >> 12) & 63), 0x80 | ((cp >> 6) & 63), 0x80 | (cp & 63)];
}
function encodeCp(cp, inSet) {
  if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
  if (!inSet(cp)) return String.fromCodePoint(cp);
  let s = '';
  for (const b of utf8Of(cp)) s += '%' + hex[b >> 4] + hex[b & 15];
  return s;
}
function encodeString(str, inSet, spaceAsPlus = false) {
  let out = '';
  for (const ch of str) {
    const cp = ch.codePointAt(0);
    if (spaceAsPlus && cp === 0x20) out += '+';
    else out += encodeCp(cp, inSet);
  }
  return out;
}

function isHex(c) {
  return (c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x46) || (c >= 0x61 && c <= 0x66);
}
// Percent-decoding into bytes.
function percentDecodeBytes(bytes) {
  const out = [];
  for (let i = 0; i < bytes.length; i++) {
    const b = bytes[i];
    if (b === 0x25 && i + 2 < bytes.length && isHex(bytes[i + 1]) && isHex(bytes[i + 2])) {
      out.push(parseInt(String.fromCharCode(bytes[i + 1], bytes[i + 2]), 16));
      i += 2;
    } else out.push(b);
  }
  return new Uint8Array(out);
}
function utf8Encode(s) {
  const out = [];
  for (const ch of s) {
    let cp = ch.codePointAt(0);
    if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
    out.push(...utf8Of(cp));
  }
  return out;
}
function utf8DecodeNoBOM(bytes) {
  return internal.nx.utf8Decode(bytes);
}

// ── Hosts ──

const forbiddenHost = new Set([0x00, 0x09, 0x0A, 0x0D, 0x20, 0x23, 0x2F, 0x3A, 0x3C, 0x3E, 0x3F, 0x40, 0x5B, 0x5C, 0x5D, 0x5E, 0x7C]);
function isForbiddenHost(c) { return forbiddenHost.has(c); }
function isForbiddenDomain(c) { return isForbiddenHost(c) || (c >= 0 && c <= 0x1F) || c === 0x25 || c === 0x7F; }

function parseIPv4Number(s) {
  if (s === '') return NaN;
  let R = 10;
  if (s.length >= 2 && (s.startsWith('0x') || s.startsWith('0X'))) {
    s = s.slice(2);
    R = 16;
  } else if (s.length >= 2 && s[0] === '0') {
    s = s.slice(1);
    R = 8;
  }
  if (s === '') return 0;
  const re = R === 10 ? /^[0-9]+$/ : R === 16 ? /^[0-9A-Fa-f]+$/ : /^[0-7]+$/;
  if (!re.test(s)) return NaN;
  return parseInt(s, R);
}

function endsInNumber(input) {
  const parts = input.split('.');
  if (parts[parts.length - 1] === '') {
    if (parts.length === 1) return false;
    parts.pop();
  }
  const last = parts[parts.length - 1];
  if (last !== '' && /^[0-9]+$/.test(last)) return true;
  return !Number.isNaN(parseIPv4Number(last));
}

function parseIPv4(input) {
  const parts = input.split('.');
  if (parts[parts.length - 1] === '' && parts.length > 1) parts.pop();
  if (parts.length > 4) return null;
  const nums = [];
  for (const p of parts) {
    const n = parseIPv4Number(p);
    if (Number.isNaN(n)) return null;
    nums.push(n);
  }
  for (let i = 0; i < nums.length - 1; i++) if (nums[i] > 255) return null;
  if (nums[nums.length - 1] >= 256 ** (5 - nums.length)) return null;
  let ipv4 = nums[nums.length - 1];
  for (let i = 0; i < nums.length - 1; i++) ipv4 += nums[i] * 256 ** (3 - i);
  return ipv4;
}
function serializeIPv4(n) {
  const out = [];
  for (let i = 0; i < 4; i++) {
    out.unshift(String(n % 256));
    n = Math.floor(n / 256);
  }
  return out.join('.');
}

function parseIPv6(input) {
  const address = [0, 0, 0, 0, 0, 0, 0, 0];
  let pieceIndex = 0, compress = null, pointer = 0;
  const cps = Array.from(input, (c) => c.codePointAt(0));
  const c = () => cps[pointer];
  if (c() === 0x3A) {
    if (cps[pointer + 1] !== 0x3A) return null;
    pointer += 2;
    pieceIndex++;
    compress = pieceIndex;
  }
  while (c() !== undefined) {
    if (pieceIndex === 8) return null;
    if (c() === 0x3A) {
      if (compress !== null) return null;
      pointer++;
      pieceIndex++;
      compress = pieceIndex;
      continue;
    }
    let value = 0, length = 0;
    while (length < 4 && c() !== undefined && isHex(c())) {
      value = value * 16 + parseInt(String.fromCharCode(c()), 16);
      pointer++;
      length++;
    }
    if (c() === 0x2E) {
      if (length === 0) return null;
      pointer -= length;
      if (pieceIndex > 6) return null;
      let numbersSeen = 0;
      while (c() !== undefined) {
        let ipv4Piece = null;
        if (numbersSeen > 0) {
          if (c() === 0x2E && numbersSeen < 4) pointer++;
          else return null;
        }
        if (c() === undefined || !(c() >= 0x30 && c() <= 0x39)) return null;
        while (c() !== undefined && c() >= 0x30 && c() <= 0x39) {
          const number = c() - 0x30;
          if (ipv4Piece === null) ipv4Piece = number;
          else if (ipv4Piece === 0) return null;
          else ipv4Piece = ipv4Piece * 10 + number;
          if (ipv4Piece > 255) return null;
          pointer++;
        }
        address[pieceIndex] = address[pieceIndex] * 0x100 + ipv4Piece;
        numbersSeen++;
        if (numbersSeen === 2 || numbersSeen === 4) pieceIndex++;
      }
      if (numbersSeen !== 4) return null;
      break;
    } else if (c() === 0x3A) {
      pointer++;
      if (c() === undefined) return null;
    } else if (c() !== undefined) return null;
    address[pieceIndex] = value;
    pieceIndex++;
  }
  if (compress !== null) {
    let swaps = pieceIndex - compress;
    pieceIndex = 7;
    while (pieceIndex !== 0 && swaps > 0) {
      const t = address[pieceIndex];
      address[pieceIndex] = address[compress + swaps - 1];
      address[compress + swaps - 1] = t;
      pieceIndex--;
      swaps--;
    }
  } else if (pieceIndex !== 8) return null;
  return address;
}
function serializeIPv6(address) {
  // The longest run of zeros (at least two) is compressed.
  let best = -1, bestLen = 1;
  for (let i = 0; i < 8;) {
    if (address[i] !== 0) { i++; continue; }
    let j = i;
    while (j < 8 && address[j] === 0) j++;
    if (j - i > bestLen) {
      best = i;
      bestLen = j - i;
    }
    i = j;
  }
  let out = '';
  let ignore0 = false;
  for (let i = 0; i < 8; i++) {
    if (ignore0 && address[i] === 0) continue;
    ignore0 = false;
    if (best === i) {
      out += i === 0 ? '::' : ':';
      ignore0 = true;
      continue;
    }
    out += address[i].toString(16);
    if (i !== 7) out += ':';
  }
  return `[${out}]`;
}

// Punycode (RFC 3492), for the labels of international domain names.
const pBase = 36, tMin = 1, tMax = 26, skew = 38, damp = 700;
function adapt(delta, numPoints, first) {
  delta = first ? Math.floor(delta / damp) : delta >> 1;
  delta += Math.floor(delta / numPoints);
  let k = 0;
  while (delta > ((pBase - tMin) * tMax) >> 1) {
    delta = Math.floor(delta / (pBase - tMin));
    k += pBase;
  }
  return k + Math.floor(((pBase - tMin + 1) * delta) / (delta + skew));
}
const digit = (d) => String.fromCharCode(d + 22 + 75 * (d < 26));
function punyEncode(input) {
  const cps = Array.from(input, (c) => c.codePointAt(0));
  let n = 128, delta = 0, bias = 72;
  let out = cps.filter((c) => c < 0x80).map((c) => String.fromCharCode(c)).join('');
  const b = out.length;
  let h = b;
  if (b) out += '-';
  while (h < cps.length) {
    let m = Infinity;
    for (const c of cps) if (c >= n && c < m) m = c;
    delta += (m - n) * (h + 1);
    n = m;
    for (const c of cps) {
      if (c < n) delta++;
      if (c === n) {
        let q = delta;
        for (let k = pBase; ; k += pBase) {
          const t = k <= bias ? tMin : k >= bias + tMax ? tMax : k - bias;
          if (q < t) break;
          out += digit(t + ((q - t) % (pBase - t)));
          q = Math.floor((q - t) / (pBase - t));
        }
        out += digit(q);
        bias = adapt(delta, h + 1, h === b);
        delta = 0;
        h++;
      }
    }
    delta++;
    n++;
  }
  return out;
}
function punyDecode(input) {
  const out = [];
  let i = 0, n = 128, bias = 72;
  let basic = input.lastIndexOf('-');
  if (basic < 0) basic = 0;
  for (let j = 0; j < basic; j++) {
    if (input.charCodeAt(j) >= 0x80) return null;
    out.push(input.charCodeAt(j));
  }
  for (let idx = basic > 0 ? basic + 1 : 0; idx < input.length;) {
    const oldi = i;
    for (let w = 1, k = pBase; ; k += pBase) {
      if (idx >= input.length) return null;
      const cp = input.charCodeAt(idx++);
      const d = cp - 48 < 10 ? cp - 22 : cp - 65 < 26 ? cp - 65 : cp - 97 < 26 ? cp - 97 : pBase;
      if (d >= pBase) return null;
      i += d * w;
      const t = k <= bias ? tMin : k >= bias + tMax ? tMax : k - bias;
      if (d < t) break;
      w *= pBase - t;
    }
    bias = adapt(i - oldi, out.length + 1, oldi === 0);
    n += Math.floor(i / (out.length + 1));
    i %= out.length + 1;
    out.splice(i++, 0, n);
  }
  return String.fromCodePoint(...out);
}

// UTS #46 in short: case folded, NFC, the dot variants as dots, labels with
// other characters than ASCII as xn--.
function domainToASCIIInternal(domain, beStrict = false) {
  let d = domain.normalize('NFC').replace(/[。．｡]/g, '.').toLowerCase();
  d = d.replace(/[­​-‍⁠﻿]/g, '');   // mapped to nothing
  const labels = d.split('.');
  const out = [];
  for (const label of labels) {
    if (/^[\x00-\x7f]*$/.test(label)) {
      if (label.startsWith('xn--')) {
        const dec = punyDecode(label.slice(4));
        if (dec === null || dec === '' || /^[\x00-\x7f]*$/.test(dec)) return null;
      }
      out.push(label);
    } else {
      out.push('xn--' + punyEncode(label));
    }
  }
  const result = out.join('.');
  if (beStrict && (result.length > 253 || out.some((l) => l.length > 63))) return null;
  if (result === '') return null;
  return result;
}
function domainToUnicodeInternal(domain) {
  return domain.split('.').map((label) => {
    if (label.toLowerCase().startsWith('xn--')) {
      const dec = punyDecode(label.slice(4));
      return dec === null ? label : dec;
    }
    return label.toLowerCase();
  }).join('.');
}

function parseOpaqueHost(input) {
  for (const ch of input) if (isForbiddenHost(ch.codePointAt(0))) return null;
  return encodeString(input, isC0);
}

// The host parser: the serialized host, or null on failure.
function parseHost(input, isOpaque) {
  if (input.startsWith('[')) {
    if (!input.endsWith(']')) return null;
    const a = parseIPv6(input.slice(1, -1));
    return a ? serializeIPv6(a) : null;
  }
  if (isOpaque) return parseOpaqueHost(input);
  const domain = utf8DecodeNoBOM(percentDecodeBytes(utf8Encode(input)));
  const ascii = domainToASCIIInternal(domain);
  if (ascii === null) return null;
  for (let i = 0; i < ascii.length; i++) if (isForbiddenDomain(ascii.charCodeAt(i))) return null;
  if (endsInNumber(ascii)) {
    const v4 = parseIPv4(ascii);
    return v4 === null ? null : serializeIPv4(v4);
  }
  return ascii;
}

// ── The URL parser ──

const isAlpha = (c) => (c >= 0x41 && c <= 0x5A) || (c >= 0x61 && c <= 0x7A);
const isDigit = (c) => c >= 0x30 && c <= 0x39;
const isWinLetter = (cps, i, normalized) =>
  cps[i] !== undefined && isAlpha(cps[i]) && (cps[i + 1] === 0x3A || (!normalized && cps[i + 1] === 0x7C));
function startsWithWinLetter(cps, p) {
  if (cps.length - p < 2) return false;
  if (!isWinLetter(cps, p, false)) return false;
  if (cps.length - p === 2) return true;
  const c = cps[p + 2];
  return c === 0x2F || c === 0x5C || c === 0x3F || c === 0x23;
}
const isNormalizedWinLetter = (s) => s.length === 2 && isAlpha(s.charCodeAt(0)) && s[1] === ':';
const isSingleDot = (s) => s === '.' || s.toLowerCase() === '%2e';
const isDoubleDot = (s) => ['..', '.%2e', '%2e.', '%2e%2e'].includes(s.toLowerCase());

function shortenPath(url) {
  const path = url.path;
  if (url.scheme === 'file' && path.length === 1 && isNormalizedWinLetter(path[0])) return;
  path.pop();
}

function newURL() {
  return { scheme: '', username: '', password: '', host: null, port: null, path: [], query: null, fragment: null };
}
function cloneURL(u) {
  return { ...u, path: Array.isArray(u.path) ? u.path.slice() : u.path };
}
const hasOpaquePath = (u) => typeof u.path === 'string';
const includesCredentials = (u) => u.username !== '' || u.password !== '';
const cannotHaveCreds = (u) => u.host === null || u.host === '' || u.scheme === 'file';

const FAILURE = null;

function basicParse(input, base, url, stateOverride) {
  if (!url) {
    url = newURL();
    input = input.replace(/^[\u0000- ]+|[\u0000- ]+$/g, '');
  }
  input = input.replace(/[\t\n\r]/g, '');
  const cps = Array.from(input, (ch) => ch.codePointAt(0));
  let state = stateOverride || 'scheme start';
  let buffer = '';
  let atSignSeen = false, insideBrackets = false, passwordTokenSeen = false;
  let pointer = 0;
  const isSpecial = () => url.scheme in special;

  for (; ; pointer++) {
    const c = cps[pointer];   // undefined: EOF
    const ch = c === undefined ? '' : String.fromCodePoint(c);
    switch (state) {
      case 'scheme start':
        if (c !== undefined && isAlpha(c)) {
          buffer += ch.toLowerCase();
          state = 'scheme';
        } else if (!stateOverride) {
          state = 'no scheme';
          pointer--;
        } else return FAILURE;
        break;
      case 'scheme':
        if (c !== undefined && (isAlpha(c) || isDigit(c) || c === 0x2B || c === 0x2D || c === 0x2E)) {
          buffer += ch.toLowerCase();
        } else if (c === 0x3A) {
          if (stateOverride) {
            if ((url.scheme in special) !== (buffer in special)) return url;
            if ((includesCredentials(url) || url.port !== null) && buffer === 'file') return url;
            if (url.scheme === 'file' && url.host === '') return url;
          }
          url.scheme = buffer;
          if (stateOverride) {
            if (url.port === special[url.scheme]) url.port = null;
            return url;
          }
          buffer = '';
          if (url.scheme === 'file') {
            state = 'file';
          } else if (isSpecial() && base && base.scheme === url.scheme) {
            state = 'special relative or authority';
          } else if (isSpecial()) {
            state = 'special authority slashes';
          } else if (cps[pointer + 1] === 0x2F) {
            state = 'path or authority';
            pointer++;
          } else {
            url.path = '';
            state = 'opaque path';
          }
        } else if (!stateOverride) {
          buffer = '';
          state = 'no scheme';
          pointer = -1;
        } else return FAILURE;
        break;
      case 'no scheme':
        if (!base || (hasOpaquePath(base) && c !== 0x23)) return FAILURE;
        if (hasOpaquePath(base) && c === 0x23) {
          url.scheme = base.scheme;
          url.path = base.path;
          url.query = base.query;
          url.fragment = '';
          state = 'fragment';
        } else if (base.scheme !== 'file') {
          state = 'relative';
          pointer--;
        } else {
          state = 'file';
          pointer--;
        }
        break;
      case 'special relative or authority':
        if (c === 0x2F && cps[pointer + 1] === 0x2F) {
          state = 'special authority ignore slashes';
          pointer++;
        } else {
          state = 'relative';
          pointer--;
        }
        break;
      case 'path or authority':
        if (c === 0x2F) state = 'authority';
        else {
          state = 'path';
          pointer--;
        }
        break;
      case 'relative':
        url.scheme = base.scheme;
        if (c === 0x2F) state = 'relative slash';
        else if (isSpecial() && c === 0x5C) state = 'relative slash';
        else {
          url.username = base.username;
          url.password = base.password;
          url.host = base.host;
          url.port = base.port;
          url.path = base.path.slice();
          url.query = base.query;
          if (c === 0x3F) {
            url.query = '';
            state = 'query';
          } else if (c === 0x23) {
            url.fragment = '';
            state = 'fragment';
          } else if (c !== undefined) {
            url.query = null;
            shortenPath(url);
            state = 'path';
            pointer--;
          }
        }
        break;
      case 'relative slash':
        if (isSpecial() && (c === 0x2F || c === 0x5C)) state = 'special authority ignore slashes';
        else if (c === 0x2F) state = 'authority';
        else {
          url.username = base.username;
          url.password = base.password;
          url.host = base.host;
          url.port = base.port;
          state = 'path';
          pointer--;
        }
        break;
      case 'special authority slashes':
        if (c === 0x2F && cps[pointer + 1] === 0x2F) {
          state = 'special authority ignore slashes';
          pointer++;
        } else {
          state = 'special authority ignore slashes';
          pointer--;
        }
        break;
      case 'special authority ignore slashes':
        if (c !== 0x2F && c !== 0x5C) {
          state = 'authority';
          pointer--;
        }
        break;
      case 'authority':
        if (c === 0x40) {
          if (atSignSeen) buffer = '%40' + buffer;
          atSignSeen = true;
          for (const bc of buffer) {
            const cp = bc.codePointAt(0);
            if (cp === 0x3A && !passwordTokenSeen) {
              passwordTokenSeen = true;
              continue;
            }
            const enc = encodeCp(cp, isUserinfoSet);
            if (passwordTokenSeen) url.password += enc;
            else url.username += enc;
          }
          buffer = '';
        } else if (c === undefined || c === 0x2F || c === 0x3F || c === 0x23 || (isSpecial() && c === 0x5C)) {
          if (atSignSeen && buffer === '') return FAILURE;
          pointer -= Array.from(buffer).length + 1;
          buffer = '';
          state = 'host';
        } else buffer += ch;
        break;
      case 'host':
      case 'hostname':
        if (stateOverride && url.scheme === 'file') {
          pointer--;
          state = 'file host';
        } else if (c === 0x3A && !insideBrackets) {
          if (buffer === '') return FAILURE;
          if (stateOverride === 'hostname') return FAILURE;
          const host = parseHost(buffer, !isSpecial());
          if (host === null) return FAILURE;
          url.host = host;
          buffer = '';
          state = 'port';
        } else if (c === undefined || c === 0x2F || c === 0x3F || c === 0x23 || (isSpecial() && c === 0x5C)) {
          pointer--;
          if (isSpecial() && buffer === '') return FAILURE;
          if (stateOverride && buffer === '' && (includesCredentials(url) || url.port !== null)) return FAILURE;
          const host = parseHost(buffer, !isSpecial());
          if (host === null) return FAILURE;
          url.host = host;
          buffer = '';
          state = 'path start';
          if (stateOverride) return url;
        } else {
          if (c === 0x5B) insideBrackets = true;
          if (c === 0x5D) insideBrackets = false;
          buffer += ch;
        }
        break;
      case 'port':
        if (c !== undefined && isDigit(c)) buffer += ch;
        else if (c === undefined || c === 0x2F || c === 0x3F || c === 0x23 || (isSpecial() && c === 0x5C) || stateOverride) {
          if (buffer !== '') {
            const port = parseInt(buffer, 10);
            if (port > 65535) return FAILURE;
            url.port = special[url.scheme] === port ? null : port;
            buffer = '';
            if (stateOverride) return url;
          }
          if (stateOverride) return FAILURE;
          state = 'path start';
          pointer--;
        } else return FAILURE;
        break;
      case 'file':
        url.scheme = 'file';
        url.host = '';
        if (c === 0x2F || c === 0x5C) state = 'file slash';
        else if (base && base.scheme === 'file') {
          url.host = base.host;
          url.path = base.path.slice();
          url.query = base.query;
          if (c === 0x3F) {
            url.query = '';
            state = 'query';
          } else if (c === 0x23) {
            url.fragment = '';
            state = 'fragment';
          } else if (c !== undefined) {
            url.query = null;
            if (!startsWithWinLetter(cps, pointer)) shortenPath(url);
            else url.path = [];
            state = 'path';
            pointer--;
          }
        } else {
          state = 'path';
          pointer--;
        }
        break;
      case 'file slash':
        if (c === 0x2F || c === 0x5C) state = 'file host';
        else {
          if (base && base.scheme === 'file') {
            url.host = base.host;
            if (!startsWithWinLetter(cps, pointer) && Array.isArray(base.path) && base.path.length && isNormalizedWinLetter(base.path[0])) {
              url.path.push(base.path[0]);
            }
          }
          state = 'path';
          pointer--;
        }
        break;
      case 'file host':
        if (c === undefined || c === 0x2F || c === 0x5C || c === 0x3F || c === 0x23) {
          pointer--;
          if (!stateOverride && buffer.length === 2 && isWinLetter(Array.from(buffer, (x) => x.codePointAt(0)), 0, false)) {
            state = 'path';
          } else if (buffer === '') {
            url.host = '';
            if (stateOverride) return url;
            state = 'path start';
          } else {
            let host = parseHost(buffer, false);
            if (host === null) return FAILURE;
            if (host === 'localhost') host = '';
            url.host = host;
            if (stateOverride) return url;
            buffer = '';
            state = 'path start';
          }
        } else buffer += ch;
        break;
      case 'path start':
        if (isSpecial()) {
          state = 'path';
          if (c !== 0x2F && c !== 0x5C) pointer--;
        } else if (!stateOverride && c === 0x3F) {
          url.query = '';
          state = 'query';
        } else if (!stateOverride && c === 0x23) {
          url.fragment = '';
          state = 'fragment';
        } else if (c !== undefined) {
          state = 'path';
          if (c !== 0x2F) pointer--;
        } else if (stateOverride && url.host === null) {
          url.path.push('');
        }
        break;
      case 'path':
        if (c === undefined || c === 0x2F || (isSpecial() && c === 0x5C) || (!stateOverride && (c === 0x3F || c === 0x23))) {
          if (isDoubleDot(buffer)) {
            shortenPath(url);
            if (c !== 0x2F && !(isSpecial() && c === 0x5C)) url.path.push('');
          } else if (isSingleDot(buffer) && c !== 0x2F && !(isSpecial() && c === 0x5C)) {
            url.path.push('');
          } else if (!isSingleDot(buffer)) {
            if (url.scheme === 'file' && url.path.length === 0 && buffer.length === 2 &&
                isAlpha(buffer.charCodeAt(0)) && (buffer[1] === ':' || buffer[1] === '|')) {
              buffer = buffer[0] + ':';
            }
            url.path.push(buffer);
          }
          buffer = '';
          if (c === 0x3F) {
            url.query = '';
            state = 'query';
          }
          if (c === 0x23) {
            url.fragment = '';
            state = 'fragment';
          }
        } else {
          buffer += encodeCp(c, isPathSet);
        }
        break;
      case 'opaque path':
        if (c === 0x3F) {
          url.query = '';
          state = 'query';
        } else if (c === 0x23) {
          url.fragment = '';
          state = 'fragment';
        } else if (c === 0x20) {
          const next = cps[pointer + 1];
          if (next === 0x3F || next === 0x23) url.path += '%20';
          else url.path += ' ';
        } else if (c !== undefined) {
          url.path += encodeCp(c, isC0);
        }
        break;
      case 'query':
        if ((!stateOverride && c === 0x23) || c === undefined) {
          url.query += encodeString(buffer, isSpecial() ? isSpecialQuerySet : isQuerySet);
          buffer = '';
          if (c === 0x23) {
            url.fragment = '';
            state = 'fragment';
          }
        } else if (c !== undefined) {
          buffer += ch;
        }
        break;
      case 'fragment':
        if (c !== undefined) url.fragment += encodeCp(c, isFragmentSet);
        break;
      default:
        throw new Error(`url: state ${state}`);
    }
    if (pointer >= cps.length) break;
  }
  return url;
}

// The serialized URL, and the components ada reports for it.
function serialize(url, excludeFragment = false) {
  const comp = new Array(9).fill(0);
  let out = url.scheme + ':';
  comp[0] = out.length;    // protocol_end
  comp[4] = OMITTED;       // port
  comp[6] = OMITTED;       // search_start
  comp[7] = OMITTED;       // hash_start
  comp[8] = url.scheme in schemeTypes ? schemeTypes[url.scheme] : 1;
  if (url.host !== null) {
    out += '//';
    comp[1] = out.length;
    if (includesCredentials(url)) {
      out += url.username;
      comp[1] = out.length;
      if (url.password !== '') out += ':' + url.password;
      comp[2] = out.length;
      out += '@';
    } else {
      comp[2] = out.length;
    }
    out += url.host;
    comp[3] = out.length;
    if (url.port !== null) {
      out += ':' + url.port;
      comp[4] = url.port;
    }
  } else {
    comp[1] = comp[2] = comp[3] = out.length;
  }
  if (hasOpaquePath(url)) {
    comp[5] = out.length;
    out += url.path;
  } else {
    if (url.host === null && url.path.length > 1 && url.path[0] === '') out += '/.';
    comp[5] = out.length;
    for (const seg of url.path) out += '/' + seg;
  }
  if (url.query !== null) {
    comp[6] = out.length;
    out += '?' + url.query;
  }
  if (!excludeFragment && url.fragment !== null) {
    comp[7] = out.length;
    out += '#' + url.fragment;
  }
  return { href: out, comp };
}

const urlComponents = new Uint32Array(9);
function report(url) {
  const { href, comp } = serialize(url);
  urlComponents.set(comp);
  return href;
}

function invalidURL(input, base) {
  // Thrown by Node's C++: the code is a property, not in the message.
  const err = new TypeError('Invalid URL');
  err.code = 'ERR_INVALID_URL';
  err.input = input;
  if (base !== undefined) err.base = base;
  return err;
}

function parseRecord(input, base) {
  let baseRecord;
  if (base !== undefined) {
    baseRecord = basicParse(`${base}`);
    if (!baseRecord) return null;
  }
  return basicParse(`${input}`, baseRecord);
}

function parse(input, base, raiseException) {
  const url = parseRecord(input, base);
  if (!url) {
    if (raiseException) throw invalidURL(input, base);
    return undefined;
  }
  return report(url);
}

function canParse(input, base) {
  return parseRecord(input, base) !== null;
}

// The setters (updateActions of internal/url.js).
const kProtocol = 0, kHost = 1, kHostname = 2, kPort = 3, kUsername = 4, kPassword = 5, kPathname = 6, kSearch = 7, kHash = 8, kHref = 9;
function update(href, action, value) {
  let url = basicParse(href);
  if (!url) return false;
  switch (action) {
    case kHref: {
      const u = basicParse(value);
      if (!u) return false;
      url = u;
      break;
    }
    case kProtocol:
      basicParse(value + ':', undefined, url, 'scheme start');
      break;
    case kUsername:
      if (cannotHaveCreds(url)) return false;
      url.username = encodeString(value, isUserinfoSet);
      break;
    case kPassword:
      if (cannotHaveCreds(url)) return false;
      url.password = encodeString(value, isUserinfoSet);
      break;
    case kHost: {
      if (hasOpaquePath(url)) return false;
      const copy = cloneURL(url);
      if (basicParse(value, undefined, copy, 'host') === null) return false;
      url = copy;
      break;
    }
    case kHostname: {
      if (hasOpaquePath(url)) return false;
      const copy = cloneURL(url);
      if (basicParse(value, undefined, copy, 'hostname') === null) return false;
      url = copy;
      break;
    }
    case kPort: {
      if (cannotHaveCreds(url)) return false;
      if (value === '') url.port = null;
      else {
        const copy = cloneURL(url);
        if (basicParse(value, undefined, copy, 'port') === null) return false;
        url = copy;
      }
      break;
    }
    case kPathname:
      if (hasOpaquePath(url)) return false;
      url.path = [];
      basicParse(value, undefined, url, 'path start');
      break;
    case kSearch: {
      if (value === '') {
        url.query = null;
        break;
      }
      const input = value[0] === '?' ? value.slice(1) : value;
      url.query = '';
      basicParse(input, undefined, url, 'query');
      break;
    }
    case kHash: {
      if (value === '') {
        url.fragment = null;
        break;
      }
      const input = value[0] === '#' ? value.slice(1) : value;
      url.fragment = '';
      basicParse(input, undefined, url, 'fragment');
      break;
    }
    default:
      return false;
  }
  // An opaque path's trailing spaces go when nothing follows them.
  if (hasOpaquePath(url) && url.fragment === null && url.query === null) url.path = url.path.replace(/ +$/, '');
  return report(url);
}

function getOrigin(href) {
  const url = basicParse(href);
  if (!url) return 'null';
  if (url.scheme === 'blob') {
    const inner = basicParse(hasOpaquePath(url) ? url.path : url.path.join('/'));
    if (inner && (inner.scheme === 'http' || inner.scheme === 'https')) return getOrigin(serialize(inner).href);
    return 'null';
  }
  if (url.scheme in special && url.scheme !== 'file') {
    return `${url.scheme}://${url.host}${url.port !== null ? ':' + url.port : ''}`;
  }
  return 'null';
}

function pathToFileURL(filepath, windows, base) {
  const url = newURL();
  url.scheme = 'file';
  url.host = '';
  let p = filepath;
  if (windows) p = p.replace(/\\/g, '/');
  // Every character that would mean something else in a URL is escaped.
  const enc = p.replace(/%/g, '%25').replace(/\\/g, windows ? '/' : '%5C').replace(/\n/g, '%0A').replace(/\r/g, '%0D')
    .replace(/\t/g, '%09').replace(/#/g, '%23').replace(/\?/g, '%3F');
  basicParse(enc.startsWith('/') ? enc : '/' + enc, undefined, url, 'path start');
  void base;
  return report(url);
}

// url.format(URL, options): the href without what was asked away.
function format(href, fragment, unicode, search, auth) {
  const url = basicParse(href);
  if (!url) return href;
  if (!fragment) url.fragment = null;
  if (unicode && url.host) url.host = domainToUnicodeInternal(url.host);
  if (!search) url.query = null;
  if (!auth) {
    url.username = '';
    url.password = '';
  }
  return serialize(url).href;
}

function domainToASCII(domain) {
  if (domain === '') return '';
  const h = parseHost(domain, false);
  return h === null ? '' : h;
}
function domainToUnicode(domain) {
  if (domain === '') return '';
  const h = parseHost(domain, false);
  return h === null ? '' : domainToUnicodeInternal(h);
}

module.exports = {
  urlComponents, parse, canParse, update, getOrigin, pathToFileURL, format, domainToASCII, domainToUnicode,
  // For other modules.
  encodeString, isUrlencodedSet, isComponentSet, isUserinfoSet, isPathSet, isFragmentSet, isQuerySet, isC0,
  percentDecodeBytes, basicParse, serialize, punyEncode, punyDecode, domainToASCIIInternal,
};
