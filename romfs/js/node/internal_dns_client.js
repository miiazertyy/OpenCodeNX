// node:internal/dns_client — the DNS client behind dns.resolve*() and
// dns.reverse(), in place of Node's cares_wrap.cc on c-ares. Queries go over
// UDP to the channel's servers, and again over TCP when a reply comes back
// truncated, with c-ares's tries and timeouts; replies are read as c-ares's
// ares_dns_parse() and ares_parse_*_reply() read them, then shaped as
// cares_wrap.cc shapes them.
'use strict';

const nx = internal.nx;
const { setTimeout, clearTimeout, setImmediate } = internal.timers;

let binding;
const lazyBinding = () => (binding ??= require('internal/net_binding'));

const T_A = 1;
const T_NS = 2;
const T_CNAME = 5;
const T_SOA = 6;
const T_PTR = 12;
const T_MX = 15;
const T_TXT = 16;
const T_AAAA = 28;
const T_SRV = 33;
const T_NAPTR = 35;
const T_TLSA = 52;
const T_ANY = 255;
const T_CAA = 257;
const C_IN = 1;
const C_CHAOS = 3;

const DNS_ESETSRVPENDING = -1000;
const DEFAULT_TIMEOUT = 2000;   // c-ares's, when the system names none
const DEFAULT_TRIES = 3;

// ── The wire format ──

class BadResponse extends Error {}
function bad() { throw new BadResponse('EBADRESP'); }

function u16(b, o) {
  if (o + 2 > b.length) bad();
  return (b[o] << 8) | b[o + 1];
}
function u32(b, o) {
  if (o + 4 > b.length) bad();
  return b[o] * 0x1000000 + ((b[o + 1] << 16) | (b[o + 2] << 8) | b[o + 3]);
}

function latin1(b, start = 0, end = b.length) {
  let s = '';
  for (let i = start; i < end; i += 8192) s += String.fromCharCode.apply(null, b.subarray(i, Math.min(end, i + 8192)));
  return s;
}
// A C string from bytes, as OneByteString(char*) reads one: up to a NUL.
function cString(b) {
  const nul = b.indexOf(0);
  return latin1(b, 0, nul < 0 ? b.length : nul);
}

// A label as c-ares writes it out: its reserved characters escaped with a
// backslash, the ones it cannot print as \DDD.
const RESERVED = new Set([0x22, 0x2e, 0x3b, 0x5c, 0x28, 0x29, 0x40, 0x24]);
function labelText(b, start, len) {
  let s = '';
  for (let i = start; i < start + len; i++) {
    const c = b[i];
    if (c < 0x20 || c > 0x7e) {
      s += `\\${String(c).padStart(3, '0')}`;
    } else {
      if (RESERVED.has(c)) s += '\\';
      s += String.fromCharCode(c);
    }
  }
  return s;
}

// A name at b[off]: [name, the offset after it]. Compression pointers must
// point back, as c-ares asks.
function readName(b, off) {
  const labels = [];
  let after = -1;
  let pos = off;
  for (;;) {
    if (pos >= b.length) bad();
    const len = b[pos];
    if ((len & 0xc0) === 0xc0) {
      if (pos + 1 >= b.length) bad();
      const ptr = ((len & 0x3f) << 8) | b[pos + 1];
      if (after < 0) after = pos + 2;
      if (ptr >= pos) bad();
      pos = ptr;
      continue;
    }
    if (len & 0xc0) bad();
    pos++;
    if (len === 0) break;
    if (pos + len > b.length) bad();
    labels.push(labelText(b, pos, len));
    pos += len;
  }
  return [labels.join('.'), after < 0 ? pos : after];
}

function ip4(b, o) { return `${b[o]}.${b[o + 1]}.${b[o + 2]}.${b[o + 3]}`; }

// An IPv6 address as uv_inet_ntop writes it (BIND's inet_ntop6).
function ip6(b, o) {
  const w = [];
  for (let i = 0; i < 8; i++) w.push((b[o + 2 * i] << 8) | b[o + 2 * i + 1]);
  let best = -1;
  let bestLen = 0;
  for (let i = 0; i < 8;) {
    if (w[i] !== 0) {
      i++;
      continue;
    }
    let j = i;
    while (j < 8 && w[j] === 0) j++;
    if (j - i > bestLen) {
      best = i;
      bestLen = j - i;
    }
    i = j;
  }
  if (bestLen < 2) best = -1;
  let s = '';
  for (let i = 0; i < 8; i++) {
    if (best >= 0 && i >= best && i < best + bestLen) {
      if (i === best) s += ':';
      continue;
    }
    if (i !== 0) s += ':';
    if (i === 6 && best === 0 && (bestLen === 6 || (bestLen === 7 && w[7] !== 1) || (bestLen === 5 && w[5] === 0xffff))) {
      s += ip4(b, o + 12);
      break;
    }
    s += w[i].toString(16);
  }
  if (best >= 0 && best + bestLen === 8) s += ':';
  return s;
}

// The record data c-ares knows how to read, from b[start, end).
function rdata(b, type, start, end) {
  let o = start;
  const need = (n) => { if (o + n > end) bad(); };
  const name = () => {
    const [n, next] = readName(b, o);
    if (next > end) bad();
    o = next;
    return n;
  };
  const str = () => {
    need(1);
    const len = b[o];
    need(1 + len);
    const s = b.subarray(o + 1, o + 1 + len);
    o += 1 + len;
    return s;
  };
  switch (type) {
    case T_A: need(4); return ip4(b, o);
    case T_AAAA: need(16); return ip6(b, o);
    case T_NS:
    case T_CNAME:
    case T_PTR:
      return name();
    case T_MX: {
      need(2);
      const priority = u16(b, o);
      o += 2;
      return { priority, exchange: name() };
    }
    case T_TXT: {
      if (o === end) bad();   // c-ares wants one string at least
      const parts = [];
      while (o < end) parts.push(str());
      return parts;
    }
    case T_SRV: {
      need(6);
      const r = { priority: u16(b, o), weight: u16(b, o + 2), port: u16(b, o + 4), name: '' };
      o += 6;
      r.name = name();
      return r;
    }
    case T_NAPTR: {
      need(4);
      const order = u16(b, o);
      const preference = u16(b, o + 2);
      o += 4;
      const flags = str();
      const service = str();
      const regexp = str();
      return { order, preference, flags, service, regexp, replacement: name() };
    }
    case T_SOA: {
      const nsname = name();
      const hostmaster = name();
      need(20);
      return {
        nsname, hostmaster,
        serial: u32(b, o), refresh: u32(b, o + 4), retry: u32(b, o + 8), expire: u32(b, o + 12), minttl: u32(b, o + 16),
      };
    }
    case T_CAA: {
      need(2);
      const flags = b[o];
      const tagLen = b[o + 1];
      o += 2;
      if (tagLen === 0) bad();
      need(tagLen);
      const tag = b.subarray(o, o + tagLen);
      return { critical: flags, tag, value: b.subarray(o + tagLen, end) };
    }
    case T_TLSA:
      need(4);   // and some data
      return { certUsage: b[o], selector: b[o + 1], match: b[o + 2], data: b.subarray(o + 3, end) };
    default:
      return null;
  }
}

// A whole message, every section read, or BadResponse.
function parseMessage(b) {
  if (b.length < 12) bad();
  const m = { id: u16(b, 0), rcode: b[3] & 15, qd: [], an: [], ns: [], ar: [] };
  const counts = [u16(b, 4), u16(b, 6), u16(b, 8), u16(b, 10)];
  let off = 12;
  for (let i = 0; i < counts[0]; i++) {
    const [name, o] = readName(b, off);
    m.qd.push({ name, type: u16(b, o), cls: u16(b, o + 2) });
    off = o + 4;
  }
  const sections = [m.an, m.ns, m.ar];
  for (let k = 0; k < 3; k++) {
    for (let i = 0; i < counts[k + 1]; i++) {
      const [name, o] = readName(b, off);
      const type = u16(b, o);
      const cls = u16(b, o + 2);
      const ttl = u32(b, o + 4);
      const start = o + 10;
      const end = start + u16(b, o + 8);
      if (end > b.length) bad();
      sections[k].push({ name, type, cls, ttl, data: rdata(b, type, start, end) });
      off = end;
    }
  }
  return m;
}

// The question's name in wire form, or null when c-ares would call it a bad
// name: \c and \DDD escapes, a trailing dot, labels of 1 to 63 bytes.
function encodeName(name) {
  if (name === '' || name === '.') return [0];   // the root
  const bytes = lazyBuffer().from(name, 'utf8');
  const out = [];
  let label = [];
  let any = false;
  const endLabel = () => {
    if (!label.length || label.length > 63) return false;
    out.push(label.length, ...label);
    label = [];
    return true;
  };
  for (let i = 0; i < bytes.length; i++) {
    let c = bytes[i];
    if (c === 0x5c) {   // backslash
      if (i + 1 >= bytes.length) return null;
      const d = bytes.subarray(i + 1, i + 4);
      if (d.length === 3 && d.every((x) => x >= 0x30 && x <= 0x39)) {
        c = (d[0] - 48) * 100 + (d[1] - 48) * 10 + (d[2] - 48);
        if (c > 255) return null;
        i += 3;
      } else {
        c = bytes[++i];
      }
      label.push(c);
      any = true;
      continue;
    }
    if (c === 0x2e) {   // a dot
      if (i === bytes.length - 1 && any) break;   // the trailing one
      if (!endLabel()) return null;
      continue;
    }
    label.push(c);
    any = true;
  }
  if (label.length && !endLabel()) return null;
  out.push(0);
  if (out.length > 255) return null;
  return out;
}

let Buffer;
function lazyBuffer() {
  Buffer ??= require('buffer').Buffer;
  return Buffer;
}

function buildQuery(id, qname, type) {
  const B = lazyBuffer();
  const b = B.alloc(12 + qname.length + 4);
  b.writeUInt16BE(id, 0);
  b.writeUInt16BE(0x0100, 2);   // recursion desired
  b.writeUInt16BE(1, 4);
  B.from(qname).copy(b, 12);
  b.writeUInt16BE(type, 12 + qname.length);
  b.writeUInt16BE(C_IN, 14 + qname.length);
  return b;
}

// What ares_query() makes of a reply's code and answer count.
function replyStatus(m) {
  switch (m.rcode) {
    case 0: return m.an.length ? null : 'ENODATA';
    case 1: return 'EFORMERR';
    case 2: return 'ESERVFAIL';
    case 3: return 'ENOTFOUND';
    case 4: return 'ENOTIMP';
    case 5: return 'EREFUSED';
    default: return null;
  }
}

// ── Replies read as ares_parse_*_reply() reads them ──

class Status {
  constructor(code) { this.code = code; }
}
const fail = (code) => { throw new Status(code); };

// ares_parse_into_addrinfo(): the A and AAAA answers, following CNAMEs.
function addrInfo(m) {
  if (m.qd.length !== 1) fail('EBADRESP');
  if (!m.an.length) fail('ENODATA');
  let name = m.qd[0].name;
  const cnames = [];
  const nodes = [];
  for (const rr of m.an) {
    if (rr.type === T_CNAME) {
      name = rr.data;
      cnames.push({ alias: rr.name, name: rr.data, ttl: rr.ttl });
    } else if (rr.type === T_A || rr.type === T_AAAA) {
      nodes.push({ family: rr.type === T_A ? 4 : 6, address: rr.data, ttl: rr.ttl });
    }
  }
  if (!nodes.length && !cnames.length) fail('ENODATA');
  return { name, cnames, nodes };
}

// The hostent's name: the first CNAME's target, else the name asked about.
const officialName = (ai) => (ai.cnames.length ? ai.cnames[0].name : ai.name);

// The addresses of a family and their TTLs, each no longer than the CNAMEs'
// on the way (ares_addrinfo2addrttl()).
function addresses(ai, family) {
  let cnameTtl = Infinity;
  for (const c of ai.cnames) cnameTtl = Math.min(cnameTtl, c.ttl);
  const list = [];
  const ttls = [];
  for (const n of ai.nodes) {
    if (n.family !== family) continue;
    list.push(n.address);
    ttls.push(Math.min(n.ttl, cnameTtl));
  }
  return { list, ttls };
}

function nsNames(m) {
  if (m.qd.length !== 1) fail('EBADRESP');
  if (!m.an.length) fail('ENODATA');
  const names = m.an.filter((rr) => rr.cls === C_IN && rr.type === T_NS).map((rr) => rr.data);
  if (!names.length) fail('ENODATA');
  return names;
}

function ptrNames(m) {
  if (m.qd.length !== 1) fail('EBADRESP');
  if (!m.an.length) fail('ENODATA');
  const names = m.an.filter((rr) => rr.type === T_PTR).map((rr) => rr.data);
  if (!names.length) fail('ENODATA');
  return names;
}

// The MX, SRV, NAPTR, TXT and CAA readers: the answers of the type, in IN
// or CHAOS class.
function records(m, type) {
  if (!m.an.length) fail('ENODATA');
  return m.an.filter((rr) => (rr.cls === C_IN || rr.cls === C_CHAOS) && rr.type === type).map((rr) => rr.data);
}

const mxObject = (r, typed) => (typed ? { exchange: r.exchange, priority: r.priority, type: 'MX' } : { exchange: r.exchange, priority: r.priority });
function srvObject(r, typed) {
  const o = { name: r.name, port: r.port, priority: r.priority, weight: r.weight };
  if (typed) o.type = 'SRV';
  return o;
}
function naptrObject(r, typed) {
  const o = {
    flags: cString(r.flags), service: cString(r.service), regexp: cString(r.regexp),
    replacement: r.replacement, order: r.order, preference: r.preference,
  };
  if (typed) o.type = 'NAPTR';
  return o;
}
function caaObject(r, typed) {
  const o = { critical: r.critical };
  o[cString(r.tag)] = cString(r.value);
  if (typed) o.type = 'CAA';
  return o;
}
function soaObject(r, typed) {
  const o = {
    nsname: r.nsname, hostmaster: r.hostmaster, serial: r.serial,
    refresh: r.refresh | 0, retry: r.retry | 0, expire: r.expire | 0, minttl: r.minttl,
  };
  if (typed) o.type = 'SOA';
  return o;
}
// TLSA records into ret, each at its answer's index past ret's end (holes
// where other answers were), as cares_wrap.cc's ParseTlsaReply puts them.
function tlsaInto(m, ret) {
  const offset = ret.length;
  m.an.forEach((rr, i) => {
    if (rr.type !== T_TLSA || !rr.data.data.length) return;
    const d = rr.data.data;
    const ab = new ArrayBuffer(d.length);
    new Uint8Array(ab).set(d);
    ret[offset + i] = { certUsage: rr.data.certUsage, selector: rr.data.selector, match: rr.data.match, data: ab };
  });
  return ret;
}
// TXT records: each an array of its strings (in latin1).
function txtRecords(m, typed) {
  const out = [];
  for (const parts of records(m, T_TXT)) {
    if (!parts.length) continue;
    const entries = parts.map((p) => latin1(p));
    out.push(typed ? { entries, type: 'TXT' } : entries);
  }
  return out;
}

// Each query type: the reply read into what cares_wrap.cc hands oncomplete,
// as [answer] or [answer, ttls].
const parsers = {
  [T_A](m) {
    const { list, ttls } = addresses(addrInfo(m), 4);
    return [list, ttls];
  },
  [T_AAAA](m) {
    const { list, ttls } = addresses(addrInfo(m), 6);
    return [list, ttls];
  },
  [T_CNAME](m) { return [[officialName(addrInfo(m))]]; },
  [T_NS](m) { return [nsNames(m)]; },
  [T_PTR](m) { return [ptrNames(m)]; },
  [T_MX](m) { return [records(m, T_MX).map((r) => mxObject(r, false))]; },
  [T_TXT](m) { return [txtRecords(m, false)]; },
  [T_SRV](m) { return [records(m, T_SRV).map((r) => srvObject(r, false))]; },
  [T_NAPTR](m) { return [records(m, T_NAPTR).map((r) => naptrObject(r, false))]; },
  [T_CAA](m) { return [records(m, T_CAA).map((r) => caaObject(r, false))]; },
  [T_TLSA](m) { return [tlsaInto(m, [])]; },
  [T_SOA](m) {
    if (!m.qd.length) fail('EBADRESP');
    const rr = m.an.find((x) => x.cls === C_IN && x.type === T_SOA);
    if (!rr) fail('EBADRESP');
    return [soaObject(rr.data, false)];
  },
  [T_ANY](m) {
    const ret = [];
    // Each reader's ENODATA only means none of its records.
    const each = (fn) => {
      try {
        fn();
      } catch (e) {
        if (!(e instanceof Status) || e.code !== 'ENODATA') throw e;
      }
    };
    each(() => {
      const ai = addrInfo(m);
      if (ai.cnames.length) {
        ret.push({ value: officialName(ai), type: 'CNAME' });
      } else {
        const { list, ttls } = addresses(ai, 4);
        list.forEach((address, i) => ret.push({ address, ttl: ttls[i], type: 'A' }));
      }
    });
    each(() => {
      const { list, ttls } = addresses(addrInfo(m), 6);
      list.forEach((address, i) => ret.push({ address, ttl: ttls[i], type: 'AAAA' }));
    });
    each(() => { for (const r of records(m, T_MX)) ret.push(mxObject(r, true)); });
    each(() => { for (const value of nsNames(m)) ret.push({ value, type: 'NS' }); });
    each(() => { ret.push(...txtRecords(m, true)); });
    each(() => { for (const r of records(m, T_SRV)) ret.push(srvObject(r, true)); });
    each(() => { for (const value of ptrNames(m)) ret.push({ value, type: 'PTR' }); });
    each(() => { for (const r of records(m, T_NAPTR)) ret.push(naptrObject(r, true)); });
    const soa = m.an.find((x) => x.type === T_SOA);
    if (soa) ret.push(soaObject(soa.data, true));
    tlsaInto(m, ret);
    each(() => { for (const r of records(m, T_CAA)) ret.push(caaObject(r, true)); });
    return [ret];
  },
};

// ── The hosts file, which reverse lookups read first ──

let hostsCache;
function hostsByAddress() {
  if (hostsCache) return hostsCache;
  hostsCache = new Map();
  const text = nx.dnsServers()[2] || '';
  for (let line of text.split('\n')) {
    const hash = line.indexOf('#');
    if (hash >= 0) line = line.slice(0, hash);
    const words = line.trim().split(/[ \t]+/).filter(Boolean);
    if (words.length < 2) continue;
    const key = addressKey(words[0]);
    if (!key) continue;
    const names = hostsCache.get(key) || [];
    for (const w of words.slice(1)) if (!names.some((n) => n.toLowerCase() === w.toLowerCase())) names.push(w);
    hostsCache.set(key, names);
  }
  return hostsCache;
}

function addressKey(ip) {
  const { cares_wrap } = lazyBinding();
  if (/^\d+\.\d+\.\d+\.\d+$/.test(ip)) {
    const canon = cares_wrap.canonicalizeIP(ip);
    return canon ? `4:${canon}` : null;
  }
  const b = cares_wrap.convertIpv6StringToBuffer(ip.split('%')[0]);
  return b ? `6:${b.toString('hex')}` : null;
}

function reverseName(ip) {
  if (/^\d+\.\d+\.\d+\.\d+$/.test(ip)) return `${ip.split('.').map(Number).reverse().join('.')}.in-addr.arpa`;
  const b = lazyBinding().cares_wrap.convertIpv6StringToBuffer(ip);
  if (!b) return null;
  return `${[...b.toString('hex')].reverse().join('.')}.ip6.arpa`;
}

// ── The channel ──

// The question's name as Node sends it: IDNA's ASCII form.
function asciiName(name) {
  if (/^[\x00-\x7f]*$/.test(name)) return name.replace(/[A-Z]+/g, (s) => s.toLowerCase());
  const ascii = require('internal/url_binding').domainToASCIIInternal(name);
  return ascii === null ? '' : ascii;
}

function randomId() {
  const b = new Uint8Array(nx.randomBytes(2));
  return (b[0] << 8) | b[1];
}

class Channel {
  constructor(timeout, tries, maxTimeout) {
    const [servers, sysTimeout] = nx.dnsServers();
    this.servers = (servers.length ? servers : ['127.0.0.1']).map((ip) => [ip, 53]);
    this.timeout = timeout > 0 ? timeout : (sysTimeout > 0 ? sysTimeout : DEFAULT_TIMEOUT);
    this.tries = tries > 0 ? tries : DEFAULT_TRIES;
    this.maxTimeout = maxTimeout > 0 ? maxTimeout : 0;
    this.local4 = '';
    this.local6 = '';
    this.active = new Set();
  }

  getServers() { return this.servers.map((s) => [s[0], s[1]]); }

  setServers(list) {
    if (this.active.size) return DNS_ESETSRVPENDING;
    const { cares_wrap } = lazyBinding();
    const next = [];
    for (const [family, ip, port] of list) {
      const ok = family === 6 ? cares_wrap.convertIpv6StringToBuffer(ip) : cares_wrap.canonicalizeIP(ip);
      if (!ok) return 17;   // ARES_EBADSTR
      next.push([ip, port]);
    }
    this.servers = next;
    return 0;
  }

  setLocalAddress(ipv4, ipv6) {
    this.local4 = ipv4 || '';
    this.local6 = ipv6 || '';
  }

  cancel() {
    for (const q of [...this.active]) finish(q, 'ECANCELLED');
  }

  // query(name, type, callback(code | null, message)): a question sent.
  query(name, type, callback) {
    const q = {
      channel: this, type, callback, tries: 0, error: 'ETIMEOUT',
      id: 0, packet: null, sock: null, tcp: null, timer: null, done: false,
    };
    if (!this.servers.length) {
      setImmediate(() => callback('UNKNOWN_ARES_ERROR'));
      return;
    }
    const qname = encodeName(asciiName(name));
    if (!qname) {
      setImmediate(() => callback('EBADNAME'));
      return;
    }
    q.id = randomId();
    q.qname = qname;
    q.packet = buildQuery(q.id, qname, type);
    this.active.add(q);
    attempt(q);
  }
}

function closeTransport(q) {
  if (q.timer) clearTimeout(q.timer);
  q.timer = null;
  if (q.sock) {
    q.sock.onmessage = null;
    q.sock.close();
    q.sock = null;
  }
  if (q.tcp) {
    q.tcp.removeAllListeners();
    q.tcp.on('error', () => {});
    q.tcp.destroy();
    q.tcp = null;
  }
}

function finish(q, code, message) {
  if (q.done) return;
  q.done = true;
  closeTransport(q);
  q.channel.active.delete(q);
  setImmediate(() => q.callback(code, message));
}

// The try after this one, or the last error once every try was made.
function retry(q, code) {
  q.error = code;
  closeTransport(q);
  if (q.done) return;
  if (q.tries >= q.channel.tries * q.channel.servers.length) {
    finish(q, q.error);
    return;
  }
  attempt(q);
}

// A try's timeout: doubled for each round through the servers (c-ares's
// ares_calc_query_timeout(), without its jitter).
function tryTimeout(q) {
  const ch = q.channel;
  const rounds = Math.floor((q.tries - 1) / ch.servers.length);
  let ms = ch.timeout * 2 ** rounds;
  if (ch.maxTimeout && ms > ch.maxTimeout) ms = ch.maxTimeout;
  return Math.max(ms, ch.timeout);
}

function attempt(q) {
  const ch = q.channel;
  const server = ch.servers[q.tries % ch.servers.length];
  q.tries++;
  q.server = server;
  const { UDP } = lazyBinding().udp_wrap;
  const family = server[0].includes(':') ? 6 : 4;
  const sock = new UDP();
  q.sock = sock;
  const local = family === 6 ? ch.local6 : ch.local4;
  let err = local ? (family === 6 ? sock.bind6(local, 0, 0) : sock.bind(local, 0, 0)) : 0;
  if (!err) err = family === 6 ? sock.connect6(server[0], server[1]) : sock.connect(server[0], server[1]);
  if (!err) {
    sock.onmessage = (nread, handle, buf) => onReply(q, nread, buf, false);
    sock.recvStart();
    const sent = sock.send(null, [q.packet], 1);
    if (sent < 0) err = sent;
  }
  if (err) {
    retry(q, 'ECONNREFUSED');
    return;
  }
  q.timer = setTimeout(() => retry(q, 'ETIMEOUT'), tryTimeout(q));
}

// The question over TCP to the same server, after a truncated reply.
function attemptTcp(q) {
  closeTransport(q);
  const net = require('net');
  const B = lazyBuffer();
  const [ip, port] = q.server;
  const sock = net.connect({ host: ip, port, family: ip.includes(':') ? 6 : 4, localAddress: (ip.includes(':') ? q.channel.local6 : q.channel.local4) || undefined });
  q.tcp = sock;
  const len = B.alloc(2);
  len.writeUInt16BE(q.packet.length, 0);
  sock.write(B.concat([len, q.packet]));
  let data = B.alloc(0);
  sock.on('data', (chunk) => {
    data = B.concat([data, chunk]);
    while (data.length >= 2 && q.tcp === sock) {
      const n = data.readUInt16BE(0);
      if (data.length < 2 + n) break;
      const msg = data.subarray(2, 2 + n);
      data = data.subarray(2 + n);
      onReply(q, msg.length, msg, true);
    }
  });
  sock.on('error', () => { if (q.tcp === sock) retry(q, 'ECONNREFUSED'); });
  sock.on('close', () => { if (q.tcp === sock) retry(q, 'ECONNREFUSED'); });
  q.timer = setTimeout(() => retry(q, 'ETIMEOUT'), tryTimeout(q));
}

function onReply(q, nread, buf, viaTcp) {
  if (q.done) return;
  if (nread < 0) {
    retry(q, 'ECONNREFUSED');
    return;
  }
  if (buf.length < 12 || ((buf[0] << 8) | buf[1]) !== q.id) return;   // not ours
  if (!viaTcp && (buf[2] & 2)) {   // truncated
    attemptTcp(q);
    return;
  }
  let m;
  try {
    m = parseMessage(buf);
  } catch {
    retry(q, 'EBADRESP');
    return;
  }
  // A reply to another question (a late one, say) is not ours either.
  const qd = m.qd[0];
  const asked = readName(q.packet, 12)[0];
  if (m.qd.length !== 1 || qd.type !== q.type || qd.cls !== C_IN || qd.name.toLowerCase() !== asked.toLowerCase()) return;
  finish(q, null, m);
}

// ── What ChannelWrap's query methods do ──

function runQuery(channel, req, name, type) {
  channel.query(name, type, (code, m) => {
    if (code) {
      req.oncomplete(code);
      return;
    }
    const status = replyStatus(m);
    if (status) {
      req.oncomplete(status);
      return;
    }
    let out;
    try {
      out = parsers[type](m);
    } catch (e) {
      if (e instanceof Status || e instanceof BadResponse) {
        req.oncomplete(e instanceof Status ? e.code : 'EBADRESP');
        return;
      }
      throw e;
    }
    req.oncomplete(0, ...out);
  });
  return 0;
}

// dns.reverse(): the hosts file, then a PTR question; Node answers with the
// hostent's aliases.
function reverse(channel, req, ip) {
  const key = addressKey(ip);
  const ptr = reverseName(ip);
  if (!key || !ptr) return -22;   // UV_EINVAL
  const names = hostsByAddress().get(key);
  if (names) {
    setImmediate(() => req.oncomplete(0, names.slice(1)));
    return 0;
  }
  channel.query(ptr, T_PTR, (code, m) => {
    if (code === 'ECANCELLED' || code === 'EDESTRUCTION') {
      req.oncomplete(code);
      return;
    }
    if (code || replyStatus(m)) {
      req.oncomplete('ENOTFOUND');
      return;
    }
    try {
      req.oncomplete(0, ptrNames(m));
    } catch (e) {
      req.oncomplete(e instanceof Status ? e.code : 'EBADRESP');
    }
  });
  return 0;
}

const queryTypes = {
  queryAny: T_ANY, queryA: T_A, queryAaaa: T_AAAA, queryCaa: T_CAA, queryCname: T_CNAME, queryMx: T_MX,
  queryNs: T_NS, queryTlsa: T_TLSA, queryTxt: T_TXT, querySrv: T_SRV, queryPtr: T_PTR, queryNaptr: T_NAPTR, querySoa: T_SOA,
};

module.exports = { Channel, runQuery, reverse, queryTypes, parseMessage, encodeName };
