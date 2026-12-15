// css.js — selectors (querySelector, matches, closest) and the part of the
// cascade the console browser needs: which elements are displayed and
// visible, and getComputedStyle for the properties a page sets.
(function (NX) {
'use strict';

// ─── Selector parsing ───────────────────────────────────────────────────────

const IDENT = /^(?:-?(?:[_a-zA-Z -￿]|\\[0-9a-fA-F]{1,6} ?|\\[^\n0-9a-fA-F])(?:[-_a-zA-Z0-9 -￿]|\\[0-9a-fA-F]{1,6} ?|\\[^\n0-9a-fA-F])*|--(?:[-_a-zA-Z0-9 -￿]|\\.)*)/;
const unescape = s => s.replace(/\\([0-9a-fA-F]{1,6}) ?|\\([^\n])/g, (m, h, c) => (h ? String.fromCodePoint(parseInt(h, 16)) : c));

class SelectorError extends Error {}

function parseSelectorList(src) {
  let i = 0;
  const s = src;
  const ws = () => { while (i < s.length && /[\t\n\f\r ]/.test(s[i])) i++; };
  const ident = () => {
    const m = IDENT.exec(s.slice(i));
    if (!m) throw new SelectorError();
    i += m[0].length;
    return unescape(m[0]);
  };
  const str = () => {
    const q = s[i++];
    let out = '';
    while (i < s.length && s[i] !== q) {
      if (s[i] === '\\') { const m = /^\\([0-9a-fA-F]{1,6}) ?|^\\([\s\S])/.exec(s.slice(i)); out += m[1] ? String.fromCodePoint(parseInt(m[1], 16)) : m[2] === '\n' ? '' : m[2]; i += m[0].length; }
      else out += s[i++];
    }
    if (s[i] !== q) throw new SelectorError();
    i++;
    return out;
  };
  // The text up to the matching ')'.
  const args = () => {
    let depth = 1, start = i;
    while (i < s.length && depth) {
      const c = s[i];
      if (c === '"' || c === "'") { str(); continue; }
      if (c === '\\') { i += 2; continue; }
      if (c === '(') depth++;
      else if (c === ')') depth--;
      i++;
    }
    if (depth) throw new SelectorError();
    return s.slice(start, i - 1);
  };
  function compound() {
    const c = { tag: null, id: null, classes: [], attrs: [], pseudos: [], comb: ' ' };
    let any = false;
    if (s[i] === '*') { i++; any = true; }
    else if (s[i] === '|' ) throw new SelectorError();
    else if (IDENT.test(s.slice(i, i + 64))) { c.tag = ident().toLowerCase(); any = true; }
    for (;;) {
      const ch = s[i];
      if (ch === '#') { i++; c.id = ident(); any = true; }
      else if (ch === '.') { i++; c.classes.push(ident()); any = true; }
      else if (ch === '[') {
        i++; ws();
        const name = ident().toLowerCase();
        ws();
        let op = null, value = null, flag = '';
        const m = /^([~|^$*]?=)/.exec(s.slice(i));
        if (m) {
          op = m[1]; i += op.length; ws();
          value = s[i] === '"' || s[i] === "'" ? str() : ident();
          ws();
          if (/[iIsS]/.test(s[i] || '') && /[\s\]]/.test(s[i + 1] || ']')) { flag = s[i].toLowerCase(); i++; ws(); }
        }
        if (s[i] !== ']') throw new SelectorError();
        i++;
        c.attrs.push({ name, op, value, flag });
        any = true;
      } else if (ch === ':') {
        i++;
        let element = false;
        if (s[i] === ':') { i++; element = true; }
        const name = ident().toLowerCase();
        let arg = null;
        if (s[i] === '(') { i++; arg = args(); }
        if (element || /^(before|after|first-line|first-letter|selection|placeholder|marker|backdrop|-webkit-.*|-moz-.*)$/.test(name) && arg === null && !/^(first-child|last-child)$/.test(name)) {
          c.pseudos.push({ name: '::' + name, arg });
        } else c.pseudos.push(compilePseudo(name, arg));
        any = true;
      } else break;
    }
    if (!any) throw new SelectorError();
    return c;
  }
  function complex() {
    const parts = [];
    ws();
    let comb = ' ';
    for (;;) {
      const c = compound();
      c.comb = comb;
      parts.push(c);
      const before = i;
      ws();
      if (i >= s.length || s[i] === ',' || s[i] === ')') break;
      if (/[>+~]/.test(s[i])) { comb = s[i]; i++; ws(); }
      else if (i > before) comb = ' ';
      else throw new SelectorError();
    }
    parts[0].comb = null;
    return parts;
  }
  const list = [];
  ws();
  // A relative selector (:has(> a)) starts with a combinator.
  for (;;) {
    ws();
    let lead = null;
    if (/[>+~]/.test(s[i] || '')) { lead = s[i]; i++; }
    const c = complex();
    if (lead) c.lead = lead;
    list.push(c);
    ws();
    if (i >= s.length) break;
    if (s[i] !== ',') throw new SelectorError();
    i++;
  }
  return list;
}

function nth(arg) {
  let a = 0, b = 0;
  let of = null;
  const m = /^\s*(odd|even|[+-]?\d*n(?:\s*[+-]\s*\d+)?|[+-]?\d+)\s*(?:of\s+([\s\S]+))?$/i.exec(arg);
  if (!m) throw new SelectorError();
  const t = m[1].toLowerCase().replace(/\s+/g, '');
  if (t === 'odd') { a = 2; b = 1; }
  else if (t === 'even') { a = 2; b = 0; }
  else if (t.includes('n')) {
    const [x, y] = t.split('n');
    a = x === '' || x === '+' ? 1 : x === '-' ? -1 : parseInt(x, 10);
    b = y ? parseInt(y, 10) : 0;
  } else b = parseInt(t, 10);
  if (m[2]) of = parseSelectorList(m[2]);
  return { a, b, of };
}
const nthMatch = (n, a, b) => (a === 0 ? n === b : (n - b) / a >= 0 && (n - b) % a === 0);

function compilePseudo(name, arg) {
  const p = { name, arg };
  switch (name) {
    case 'not': case 'is': case 'where': case 'matches': case '-webkit-any': case 'has':
      if (arg === null) throw new SelectorError();
      p.list = parseSelectorList(arg);
      break;
    case 'nth-child': case 'nth-last-child': case 'nth-of-type': case 'nth-last-of-type':
      if (arg === null) throw new SelectorError();
      Object.assign(p, nth(arg));
      break;
    case 'contains': case 'lang': case 'dir':
      p.text = arg === null ? '' : arg.trim().replace(/^(['"])([\s\S]*)\1$/, '$2');
      break;
    case 'first-child': case 'last-child': case 'only-child': case 'first-of-type': case 'last-of-type': case 'only-of-type':
    case 'checked': case 'disabled': case 'enabled': case 'required': case 'optional': case 'empty': case 'root': case 'focus':
    case 'focus-within': case 'focus-visible': case 'link': case 'any-link': case 'visited': case 'hover': case 'active': case 'target':
    case 'scope': case 'defined': case 'read-only': case 'read-write': case 'placeholder-shown': case 'indeterminate': case 'default':
    case 'valid': case 'invalid': case 'in-range': case 'out-of-range': case 'open': case 'modal': case 'popover-open': case 'autofill':
    case '-webkit-autofill': case 'fullscreen': case 'playing': case 'paused': case 'host': case 'visible': case 'user-invalid': case 'user-valid':
      break;
    default:
      throw new SelectorError();
  }
  return p;
}

// ─── Matching ───────────────────────────────────────────────────────────────

const parent = e => { const p = e.parentNode; return p && p.nodeType === 1 ? p : null; };
const prevEl = e => { for (let n = e.previousSibling; n; n = n.previousSibling) if (n.nodeType === 1) return n; return null; };
const nextEl = e => { for (let n = e.nextSibling; n; n = n.nextSibling) if (n.nodeType === 1) return n; return null; };

function attrMatch(el, a) {
  let v = el.getAttribute(a.name);
  if (v === null) return false;
  if (!a.op) return true;
  let w = a.value;
  if (a.flag === 'i' || (el.namespaceURI === NX.HTML_NS && a.flag !== 's' && /^(type|lang|dir|method|charset|rel|accept|align|checked|disabled|multiple|readonly|selected|target|valign|media|nohref|noshade|noresize|nowrap|scope|shape|axis|clear|codetype|color|compact|declare|defer|face|frame|hreflang|http-equiv|language|link|rev|rules|scrolling|text|valuetype|vlink)$/.test(a.name))) {
    v = v.toLowerCase(); w = w.toLowerCase();
  }
  switch (a.op) {
    case '=': return v === w;
    case '~=': return w !== '' && !/\s/.test(w) && v.split(/[\t\n\f\r ]+/).includes(w);
    case '|=': return v === w || v.startsWith(w + '-');
    case '^=': return w !== '' && v.startsWith(w);
    case '$=': return w !== '' && v.endsWith(w);
    case '*=': return w !== '' && v.includes(w);
  }
  return false;
}

function siblingsOf(el) { const p = el.parentNode; return p ? p.childNodes.filter(n => n.nodeType === 1) : [el]; }

function pseudoMatch(el, p, scope) {
  switch (p.name) {
    case 'not': return !p.list.some(c => matchComplex(el, c, scope));
    case 'is': case 'where': case 'matches': case '-webkit-any': return p.list.some(c => matchComplex(el, c, scope));
    case 'has': return p.list.some(c => hasMatch(el, c));
    case 'first-child': return !prevEl(el);
    case 'last-child': return !nextEl(el);
    case 'only-child': return !prevEl(el) && !nextEl(el);
    case 'first-of-type': { for (let s = prevEl(el); s; s = prevEl(s)) if (s.localName === el.localName) return false; return true; }
    case 'last-of-type': { for (let s = nextEl(el); s; s = nextEl(s)) if (s.localName === el.localName) return false; return true; }
    case 'only-of-type': return pseudoMatch(el, { name: 'first-of-type' }, scope) && pseudoMatch(el, { name: 'last-of-type' }, scope);
    case 'nth-child': case 'nth-last-child': case 'nth-of-type': case 'nth-last-of-type': {
      if (p.of && !p.of.some(c => matchComplex(el, c, scope))) return false;
      let sibs = siblingsOf(el);
      if (p.name.endsWith('of-type')) sibs = sibs.filter(s => s.localName === el.localName);
      if (p.of) sibs = sibs.filter(s => p.of.some(c => matchComplex(s, c, scope)));
      let idx = sibs.indexOf(el);
      if (p.name.includes('last')) idx = sibs.length - 1 - idx;
      return nthMatch(idx + 1, p.a, p.b);
    }
    case 'checked': {
      if (el.localName === 'input') return (el.type === 'checkbox' || el.type === 'radio') && el.checked;
      return el.localName === 'option' && el.selected;
    }
    case 'indeterminate': return el.localName === 'input' && el.type === 'checkbox' && el.indeterminate;
    case 'default': return (el.localName === 'input' && (el.type === 'checkbox' || el.type === 'radio') && el.hasAttribute('checked')) || (el.localName === 'option' && el.hasAttribute('selected'));
    case 'disabled': return NX.FORM_CONTROLS.has(el.localName) || el.localName === 'option' || el.localName === 'optgroup' ? el._disabled() : false;
    case 'enabled': return (NX.FORM_CONTROLS.has(el.localName) || el.localName === 'option' || el.localName === 'optgroup') && !el._disabled();
    case 'required': return /^(input|select|textarea)$/.test(el.localName) && el.hasAttribute('required');
    case 'optional': return /^(input|select|textarea)$/.test(el.localName) && !el.hasAttribute('required');
    case 'read-only': return !pseudoMatch(el, { name: 'read-write' }, scope);
    case 'read-write': return (/^(input|textarea)$/.test(el.localName) && !el.hasAttribute('readonly') && !el._disabled() && !(el.localName === 'input' && /^(checkbox|radio|file|submit|reset|button|image|hidden|range|color)$/.test(el.type))) || (el.isContentEditable === true);
    case 'placeholder-shown': return /^(input|textarea)$/.test(el.localName) && el.hasAttribute('placeholder') && el.value === '';
    case 'valid': return el.willValidate ? el.validity.valid : el.localName === 'form' ? el.elements.every(e => !e.willValidate || e.validity.valid) : false;
    case 'invalid': case 'user-invalid': return el.willValidate ? !el.validity.valid : false;
    case 'user-valid': return el.willValidate ? el.validity.valid : false;
    case 'in-range': case 'out-of-range': {
      if (el.localName !== 'input' || !/^(number|range|date|month|week|time|datetime-local)$/.test(el.type)) return false;
      const v = el.validity;
      return p.name === 'in-range' ? !v.rangeUnderflow && !v.rangeOverflow : v.rangeUnderflow || v.rangeOverflow;
    }
    case 'empty': return el.childNodes.every(n => n.nodeType !== 1 && !(n.nodeType === 3 && n.data !== ''));
    case 'root': return el === (el.ownerDocument && el.ownerDocument.documentElement);
    case 'scope': return scope ? el === scope : el === (el.ownerDocument && el.ownerDocument.documentElement);
    case 'focus': case 'focus-visible': return el.ownerDocument && el.ownerDocument._active === el;
    case 'focus-within': { const a = el.ownerDocument && el.ownerDocument._active; return !!a && el.contains(a); }
    case 'link': case 'any-link': return (el.localName === 'a' || el.localName === 'area') && el.hasAttribute('href');
    case 'target': { const h = NX.win && NX.win.location.hash; return !!h && el.id === decodeURIComponent(h.slice(1)); }
    case 'defined': return !el.localName.includes('-') || !!(NX.customElements && NX.customElements.get(el.localName));
    case 'open': return (el.localName === 'details' || el.localName === 'dialog') && el.hasAttribute('open');
    case 'modal': return el.localName === 'dialog' && !!el._modal;
    case 'contains': return el.textContent.includes(p.text);
    case 'lang': { for (let n = el; n && n.nodeType === 1; n = n.parentNode) { const l = n.getAttribute('lang'); if (l !== null) return l.toLowerCase() === p.text.toLowerCase() || l.toLowerCase().startsWith(p.text.toLowerCase() + '-'); } return false; }
    case 'dir': return (p.text || 'ltr') === 'ltr';
    case 'visible': return NX.visible(el);
    default: return false;   // :hover, :active, :visited, pseudo-elements
  }
}

function hasMatch(el, c) {
  const lead = c.lead || ' ';
  if (lead === '>' || lead === ' ') {
    const kids = lead === '>' ? el.childNodes.filter(n => n.nodeType === 1) : NX.descendants(el);
    return kids.some(k => matchComplex(k, c, el, el, lead));
  }
  for (let s = nextEl(el); s; s = nextEl(s)) {
    if (matchComplex(s, c, el, el, lead)) return true;
    if (lead === '+') break;
  }
  return false;
}

// The element's classes, split again only when its class attribute changes.
function classList(el) {
  const v = el.getAttribute('class') || '';
  if (el._clsKey !== v) { el._clsKey = v; el._cls = v ? v.split(/[\t\n\f\r ]+/) : []; }
  return el._cls;
}
NX.classesOf = classList;

function matchCompound(el, c, scope) {
  if (c.tag && c.tag !== '*' && el.localName !== c.tag && el.localName.toLowerCase() !== c.tag) return false;
  if (c.id !== null && el.getAttribute('id') !== c.id) return false;
  if (c.classes.length) {
    const cls = classList(el);
    for (const k of c.classes) if (!cls.includes(k)) return false;
  }
  for (const a of c.attrs) if (!attrMatch(el, a)) return false;
  for (const p of c.pseudos) if (p.name.startsWith('::') || !pseudoMatch(el, p, scope)) return false;
  return true;
}

// anchor/lead: for :has(), the element the relative selector starts from.
function matchAt(el, parts, k, scope, anchor, lead) {
  if (!matchCompound(el, parts[k], scope)) return false;
  if (k === 0) {
    if (!anchor) return true;
    if (lead === '>') return parent(el) === anchor;
    if (lead === ' ') return anchor.contains(el) && anchor !== el;
    if (lead === '+') return prevEl(el) === anchor;
    for (let s = prevEl(el); s; s = prevEl(s)) if (s === anchor) return true;
    return false;
  }
  const comb = parts[k].comb;
  if (comb === '>') { const p = parent(el); return !!p && matchAt(p, parts, k - 1, scope, anchor, lead); }
  if (comb === ' ') { for (let p = parent(el); p; p = parent(p)) if (matchAt(p, parts, k - 1, scope, anchor, lead)) return true; return false; }
  if (comb === '+') { const s = prevEl(el); return !!s && matchAt(s, parts, k - 1, scope, anchor, lead); }
  for (let s = prevEl(el); s; s = prevEl(s)) if (matchAt(s, parts, k - 1, scope, anchor, lead)) return true;
  return false;
}
function matchComplex(el, parts, scope, anchor, lead) { return matchAt(el, parts, parts.length - 1, scope, anchor, lead); }

const cache = new Map();
function compile(sel, what) {
  sel = String(sel);
  let list = cache.get(sel);
  if (list) return list;
  try { list = parseSelectorList(sel); } catch (e) {
    if (!(e instanceof SelectorError)) throw e;
    throw new NX.DOMException("Failed to execute '" + what + "': '" + sel + "' is not a valid selector.", 'SyntaxError');
  }
  if (list.some(c => c.lead)) throw new NX.DOMException("Failed to execute '" + what + "': '" + sel + "' is not a valid selector.", 'SyntaxError');
  if (cache.size > 500) cache.clear();
  cache.set(sel, list);
  return list;
}

NX.matches = function (el, sel) {
  const list = compile(sel, 'matches');
  return list.some(c => matchComplex(el, c, el));
};
NX.select = function (root, sel, first) {
  const list = compile(sel, 'querySelector' + (first ? '' : 'All'));
  const scope = root.nodeType === 1 ? root : null;
  const out = [];
  // An id selector on a document goes straight to it.
  if (root.nodeType === 9 && list.length === 1 && list[0].length === 1 && list[0][0].id !== null && first) {
    const e = root.getElementById(list[0][0].id);
    return e && matchComplex(e, list[0], scope) ? e : null;
  }
  const walk = n => {
    for (const c of n.childNodes) {
      if (c.nodeType !== 1) continue;
      if (list.some(x => matchComplex(c, x, scope))) { out.push(c); if (first) return true; }
      if (c.childNodes.length && walk(c)) return true;
    }
    return false;
  };
  walk(root);
  return first ? out[0] || null : out;
};
NX.parseSelector = sel => compile(sel, 'parse');
NX.matchComplex = matchComplex;

function specificity(parts) {
  let a = 0, b = 0, c = 0;
  for (const p of parts) {
    if (p.id !== null) a++;
    b += p.classes.length + p.attrs.length;
    for (const ps of p.pseudos) {
      if (ps.name === 'where') continue;
      if (ps.list && (ps.name === 'not' || ps.name === 'is' || ps.name === 'has' || ps.name === 'matches')) {
        const s = ps.list.map(specificity).reduce((m, x) => (x > m ? x : m), 0);
        a += Math.floor(s / 1e6); b += Math.floor(s / 1e3) % 1e3; c += s % 1e3;
      } else if (ps.name.startsWith('::')) c++;
      else b++;
    }
    if (p.tag && p.tag !== '*') c++;
  }
  return a * 1e6 + b * 1e3 + c;
}

// ─── Style sheets ───────────────────────────────────────────────────────────

const VIEW = { width: 1280, height: 720 };
NX.viewport = VIEW;

function mediaMatches(q) {
  q = q.trim().toLowerCase();
  if (!q) return true;
  return q.split(',').some(part => {
    part = part.trim();
    let neg = false;
    if (part.startsWith('not ')) { neg = true; part = part.slice(4); }
    part = part.replace(/^only\s+/, '');
    let ok = true;
    for (const term of part.split(/\s+and\s+/)) {
      const t = term.trim();
      if (!t) continue;
      if (t === 'all' || t === 'screen') continue;
      if (t === 'print' || t === 'speech' || t === 'tv' || t === 'handheld') { ok = false; break; }
      const m = /^\(\s*([a-z-]+)\s*(?::\s*([^)]+))?\)$/.exec(t);
      if (!m) {
        // Range syntax: (width >= 600px), (400px <= width <= 700px).
        const r = /^\(\s*(?:([\d.]+[a-z]*)\s*(<=|<|>=|>)\s*)?(width|height)\s*(?:(<=|<|>=|>)\s*([\d.]+[a-z]*))?\s*\)$/.exec(t);
        if (!r) { ok = false; break; }
        const v = VIEW[r[3]];
        const cmp = (x, op, y) => (op === '<' ? x < y : op === '<=' ? x <= y : op === '>' ? x > y : x >= y);
        if (r[1] && !cmp(len(r[1]), r[2], v)) { ok = false; break; }
        if (r[5] && !cmp(v, r[4], len(r[5]))) { ok = false; break; }
        continue;
      }
      const f = m[1], v = (m[2] || '').trim();
      let r;
      switch (f) {
        case 'min-width': r = VIEW.width >= len(v); break;
        case 'max-width': r = VIEW.width <= len(v); break;
        case 'width': r = VIEW.width === len(v); break;
        case 'min-height': r = VIEW.height >= len(v); break;
        case 'max-height': r = VIEW.height <= len(v); break;
        case 'orientation': r = v === 'landscape'; break;
        case 'prefers-color-scheme': r = v === 'light'; break;
        case 'prefers-reduced-motion': r = v === 'no-preference'; break;
        case 'prefers-contrast': r = v === 'no-preference'; break;
        case 'hover': case 'any-hover': r = !v || v === 'hover'; break;
        case 'pointer': case 'any-pointer': r = !v || v === 'fine'; break;
        case 'color': r = true; break;
        case 'display-mode': r = v === 'browser'; break;
        case 'min-resolution': case 'max-resolution': case '-webkit-min-device-pixel-ratio': case 'min-device-pixel-ratio':
          r = f.startsWith('max') ? true : parseFloat(v) <= 1; break;
        case 'scripting': r = v === 'enabled'; break;
        default: r = false;
      }
      if (!r) { ok = false; break; }
    }
    return neg ? !ok : ok;
  });
}
function len(v) {
  const m = /^([\d.]+)\s*(px|em|rem|vw|vh)?$/.exec(String(v).trim());
  if (!m) return NaN;
  const n = parseFloat(m[1]);
  return m[2] === 'em' || m[2] === 'rem' ? n * 16 : m[2] === 'vw' ? n * VIEW.width / 100 : m[2] === 'vh' ? n * VIEW.height / 100 : n;
}
NX.mediaMatches = mediaMatches;

// Rules from CSS text: [{selectorText, decls: Map, media}], @media expanded.
function parseCSS(text, media) {
  const rules = [];
  text = text.replace(/\/\*[\s\S]*?\*\//g, '');
  let i = 0;
  const n = text.length;
  const block = start => {
    let depth = 0, j = start;
    for (; j < n; j++) {
      const c = text[j];
      if (c === '"' || c === "'") { const e = text.indexOf(c, j + 1); j = e < 0 ? n : e; continue; }
      if (c === '{') depth++;
      else if (c === '}') { depth--; if (depth === 0) return j; }
    }
    return n;
  };
  while (i < n) {
    const open = text.indexOf('{', i);
    const semi = text.indexOf(';', i);
    if (open < 0) break;
    const prelude = text.slice(i, open).trim();
    if (prelude.startsWith('@') && semi >= 0 && semi < open) { i = semi + 1; continue; }   // @import, @charset
    const close = block(open);
    const body = text.slice(open + 1, close);
    if (prelude.startsWith('@media')) {
      const q = prelude.slice(6).trim();
      if (mediaMatches(q)) rules.push(...parseCSS(body, media));
    } else if (prelude.startsWith('@supports') || prelude.startsWith('@layer') || prelude.startsWith('@container') || prelude.startsWith('@scope')) {
      rules.push(...parseCSS(body, media));
    } else if (!prelude.startsWith('@')) {
      rules.push({ selectorText: prelude, decls: NX.parseDecls(body), cssText: prelude + ' { ' + body.trim() + ' }' });
    }
    i = close + 1;
  }
  return rules;
}
NX.parseCSS = parseCSS;

class CSSStyleSheet {
  constructor(owner, text, href) {
    this.ownerNode = owner || null;
    this.href = href || null;
    this.disabled = false;
    this.type = 'text/css';
    this._rules = parseCSS(text || '').map(r => cssRule(r));
    this.media = { mediaText: owner ? owner.getAttribute('media') || '' : '' };
  }
  get cssRules() { return this._rules; }
  get rules() { return this._rules; }
  insertRule(text, index) {
    const parsed = parseCSS(String(text));
    index = index === undefined ? 0 : index;
    this._rules.splice(index, 0, ...parsed.map(r => cssRule(r)));
    NX.styleGen++;
    return index;
  }
  deleteRule(i) { this._rules.splice(i, 1); NX.styleGen++; }
  addRule(sel, decls, i) { return this.insertRule(sel + '{' + decls + '}', i === undefined ? this._rules.length : i); }
  removeRule(i) { this.deleteRule(i); }
  replaceSync(text) { this._rules = parseCSS(String(text)).map(r => cssRule(r)); NX.styleGen++; }
  replace(text) { this.replaceSync(text); return Promise.resolve(this); }
}
function cssRule(r) {
  return {
    type: 1,
    selectorText: r.selectorText,
    cssText: r.cssText,
    _decls: r.decls,
    style: {
      getPropertyValue: k => { const d = r.decls.get(k); return d ? d.value : ''; },
      setProperty: (k, v) => { r.decls.set(k, { value: String(v), important: false }); NX.styleGen++; },
      removeProperty: k => { r.decls.delete(k); NX.styleGen++; },
      get cssText() { return Array.from(r.decls, ([k, v]) => k + ': ' + v.value + ';').join(' '); },
    },
  };
}
NX.CSSStyleSheet = CSSStyleSheet;
NX.styleGen = 1;
NX.adoptedSheets = [];

// The document's sheets, rebuilt when a <style> or <link> changes.
let sheetsGen = -1, sheetsCache = [], ruleIndex = null;
function sheets() {
  if (sheetsGen === NX.styleGen && sheetsCache) return sheetsCache;
  const doc = NX.doc;
  const out = [];
  if (doc) {
    for (const e of NX.descendants(doc)) {
      if (e.localName === 'style' && e.namespaceURI === NX.HTML_NS) {
        if (!e._sheet || e._sheetText !== e.textContent) { e._sheet = new CSSStyleSheet(e, e.textContent); e._sheetText = e.textContent; }
        if (mediaMatches(e.getAttribute('media') || '')) out.push(e._sheet);
      } else if (e.localName === 'link' && /(^|\s)stylesheet(\s|$)/i.test(e.getAttribute('rel') || '') && !/(^|\s)alternate(\s|$)/i.test(e.getAttribute('rel') || '')) {
        const href = e.href;
        const text = NX.linkedCSS.get(href);
        if (text === undefined) continue;
        if (!e._sheet || e._sheetHref !== href) { e._sheet = new CSSStyleSheet(e, text, href); e._sheetHref = href; }
        if (mediaMatches(e.getAttribute('media') || '')) out.push(e._sheet);
      }
    }
  }
  out.push(...NX.adoptedSheets);
  sheetsCache = out;
  sheetsGen = NX.styleGen;
  ruleIndex = null;
  return out;
}
NX.linkedCSS = new Map();
NX.styleSheets = () => sheets().filter(s => s.ownerNode);

// Rules indexed by the key of their rightmost compound.
// LITE: the properties styleOf needs; rules that set none of them are left
// out of its index, which makes a snapshot of a page with big stylesheets
// several times faster.
const LITE = new Set(['display', 'visibility', 'opacity', 'cursor', 'white-space', 'content-visibility']);
let liteIndex = null;
function index(lite) {
  sheets();
  if (ruleIndex) return lite ? liteIndex : ruleIndex;
  ruleIndex = new Map();
  liteIndex = new Map();
  let order = 0;
  for (const sh of sheetsCache) {
    if (sh.disabled) continue;
    for (const r of sh._rules) {
      order++;
      let list;
      try { list = parseSelectorList(r.selectorText); } catch (e) { continue; }
      for (const parts of list) {
        if (parts.some(p => p.pseudos.some(ps => ps.name.startsWith('::') || /^(hover|active|focus|focus-visible|focus-within|visited)$/.test(ps.name)))) continue;
        const last = parts[parts.length - 1];
        const key = last.id !== null ? '#' + last.id : last.classes.length ? '.' + last.classes[0] : last.tag && last.tag !== '*' ? last.tag : '*';
        const rule = { parts, spec: specificity(parts), order, decls: r._decls };
        if (!ruleIndex.has(key)) ruleIndex.set(key, []);
        ruleIndex.get(key).push(rule);
        let needed = false;
        for (const [k] of r._decls) if (LITE.has(k)) { needed = true; break; }
        if (needed) {
          if (!liteIndex.has(key)) liteIndex.set(key, []);
          liteIndex.get(key).push(rule);
        }
      }
    }
  }
  return lite ? liteIndex : ruleIndex;
}

// The declarations that apply to el, in cascade order (later wins).
function cascade(el, lite) {
  const idx = index(lite);
  const cands = [];
  const add = k => { const l = idx.get(k); if (l) cands.push(...l); };
  add('*');
  add(el.localName);
  const id = el.getAttribute('id');
  if (id) add('#' + id);
  for (const c of classList(el)) if (c) add('.' + c);
  const hits = cands.filter(r => matchComplex(el, r.parts, null));
  hits.sort((a, b) => a.spec - b.spec || a.order - b.order);
  const out = new Map(), important = new Map();
  for (const r of hits) for (const [k, v] of r.decls) (v.important ? important : out).set(k, v.value);
  const inline = el.getAttribute('style');
  if (inline) {
    if (el._inlineKey !== inline) { el._inlineKey = inline; el._inline = NX.parseDecls(inline); }
    for (const [k, v] of el._inline) (v.important ? important : out).set(k, v.value);
  }
  for (const [k, v] of important) out.set(k, v);
  return out;
}
NX.cascade = cascade;

const BLOCK = new Set('address article aside blockquote body center dd details dialog dir div dl dt fieldset figcaption figure footer form h1 h2 h3 h4 h5 h6 header hgroup hr html legend listing main menu nav ol optgroup p plaintext pre search section summary ul xmp'.split(' '));
const NONE = new Set('area base basefont datalist head link meta noembed noframes param rp script style template title noscript'.split(' '));
function defaultDisplay(el) {
  const t = el.localName;
  if (el.namespaceURI !== NX.HTML_NS) return t === 'svg' ? 'inline' : 'inline';
  if (NONE.has(t)) return 'none';
  if (BLOCK.has(t)) return 'block';
  switch (t) {
    case 'li': return 'list-item';
    case 'table': return 'table';
    case 'caption': return 'table-caption';
    case 'thead': return 'table-header-group';
    case 'tbody': return 'table-row-group';
    case 'tfoot': return 'table-footer-group';
    case 'tr': return 'table-row';
    case 'td': case 'th': return 'table-cell';
    case 'col': return 'table-column';
    case 'colgroup': return 'table-column-group';
    case 'input': return el.type === 'hidden' ? 'none' : 'inline-block';
    case 'button': case 'select': case 'textarea': case 'meter': case 'progress': case 'img': case 'video': case 'canvas': case 'iframe': return 'inline-block';
    case 'ruby': return 'ruby';
    case 'option': return 'block';
  }
  return 'inline';
}

// display and visibility for el, cached until the document or its styles change.
function styleOf(el) {
  const gen = NX.domGen * 100000 + NX.styleGen;
  if (el._cs && el._cs.gen === gen) return el._cs;
  const decl = cascade(el, true);
  let display = decl.get('display');
  let vis = decl.get('visibility');
  const p = el.parentNode && el.parentNode.nodeType === 1 ? el.parentNode : null;
  const ps = p ? styleOf(p) : null;
  if (display === undefined || display === 'initial' || display === 'revert' || display === 'unset' || display === 'revert-layer') display = defaultDisplay(el);
  else if (display === 'inherit') display = ps ? ps.display : 'block';
  display = display.split(/\s*!/)[0].trim();
  if (el.hasAttribute('hidden') && el.namespaceURI === NX.HTML_NS && !decl.has('display') && el.getAttribute('hidden') !== 'until-found') display = 'none';
  if (vis === undefined || vis === 'inherit' || vis === 'unset') vis = ps ? ps.visibility : 'visible';
  else if (vis === 'initial') vis = 'visible';
  const op = decl.get('opacity');
  const cs = { gen, display, visibility: vis, opacity: op === undefined ? 1 : parseFloat(op), cursor: decl.get('cursor'), whiteSpace: decl.get('white-space'), parent: ps };
  el._cs = cs;
  return cs;
}
NX.styleOf = styleOf;

// Whether el is shown: displayed itself and by every ancestor, and visible.
NX.displayed = function (el) {
  for (let n = el; n && n.nodeType === 1; n = n.parentNode) {
    if (styleOf(n).display === 'none') return false;
    const p = n.parentNode;
    if (p && p.nodeType === 1 && p.localName === 'details' && !p.hasAttribute('open') && n.localName !== 'summary') return false;
    if (n.localName === 'dialog' && !n.hasAttribute('open')) return false;
  }
  return el.isConnected;
};
NX.visible = function (el) {
  if (!NX.displayed(el)) return false;
  const s = styleOf(el);
  return s.visibility !== 'hidden' && s.visibility !== 'collapse';
};

NX.getComputedStyle = function (el, pseudo) {
  const decls = el && el.nodeType === 1 ? cascade(el) : new Map();
  const s = el && el.nodeType === 1 ? styleOf(el) : { display: 'none', visibility: 'visible' };
  const INHERITED = /^(color|font|font-.*|letter-spacing|line-height|text-align|text-indent|text-transform|white-space|word-spacing|cursor|direction|list-style.*|quotes|visibility|-webkit-text-.*|pointer-events|user-select)$/;
  const DEFAULTS = { color: 'rgb(0, 0, 0)', 'font-size': '16px', 'font-weight': '400', 'font-style': 'normal', 'font-family': 'Times New Roman',
    'line-height': 'normal', opacity: '1', position: 'static', 'z-index': 'auto', overflow: 'visible', 'overflow-x': 'visible', 'overflow-y': 'visible',
    'pointer-events': 'auto', cursor: 'auto', 'background-color': 'rgba(0, 0, 0, 0)', 'text-align': 'start', 'white-space': 'normal',
    width: 'auto', height: 'auto', 'box-sizing': 'content-box', float: 'none', 'text-decoration': 'none', transform: 'none', 'user-select': 'auto',
    'content': 'normal', 'animation-name': 'none', 'transition-duration': '0s', 'animation-duration': '0s', 'margin-top': '0px', 'margin-bottom': '0px',
    'margin-left': '0px', 'margin-right': '0px', 'padding-top': '0px', 'padding-bottom': '0px', 'padding-left': '0px', 'padding-right': '0px',
    'border-top-width': '0px', 'border-bottom-width': '0px', 'border-left-width': '0px', 'border-right-width': '0px', 'scroll-behavior': 'auto' };
  const get = k => {
    k = String(k).toLowerCase();
    if (pseudo) return k === 'content' ? 'none' : DEFAULTS[k] || '';
    if (k === 'display') return s.display;
    if (k === 'visibility') return s.visibility;
    if (decls.has(k)) { const v = decls.get(k); if (v !== 'inherit') return v; }
    if (INHERITED.test(k)) for (let p = el && el.parentNode; p && p.nodeType === 1; p = p.parentNode) { const d = cascade(p); if (d.has(k)) return d.get(k); }
    if (k.startsWith('--')) for (let p = el && el.parentNode; p && p.nodeType === 1; p = p.parentNode) { const d = cascade(p); if (d.has(k)) return d.get(k); }
    return DEFAULTS[k] || '';
  };
  const target = {
    getPropertyValue: get,
    getPropertyPriority: () => '',
    item: i => Array.from(decls.keys())[i] || '',
    get length() { return decls.size; },
    get cssText() { return ''; },
  };
  return new Proxy(target, {
    get(t, k) {
      if (typeof k !== 'string' || k in t) return t[k];
      if (/^\d+$/.test(k)) return t.item(+k);
      return get(k === 'cssFloat' ? 'float' : (k.startsWith('webkit') ? '-' : '') + k.replace(/[A-Z]/g, c => '-' + c.toLowerCase()));
    },
    set() { return true; },
  });
};

NX.rect = function (el) {
  const shown = NX.visible(el);
  let w = 0, h = 0;
  if (shown) {
    const t = el.localName;
    if (t === 'html' || t === 'body') { w = VIEW.width; h = VIEW.height; }
    else if (t === 'img' || t === 'video' || t === 'canvas' || t === 'iframe') { w = parseInt(el.getAttribute('width'), 10) || 100; h = parseInt(el.getAttribute('height'), 10) || 100; }
    else { const d = styleOf(el).display; w = d === 'inline' ? 80 : VIEW.width - 16; h = 20; }
  }
  return { x: 0, y: 0, left: 0, top: 0, width: w, height: h, right: w, bottom: h, toJSON() { return { x: 0, y: 0, width: w, height: h }; } };
};
})(globalThis.__nxi);
