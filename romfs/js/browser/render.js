// render.js — what the agent reads and does in the console browser: page
// snapshots with element refs (markdown, plain text or an accessibility
// tree), innerText, actions on elements (click, type, select, press...) and
// __nx, the object the C++ side (src/core/tools/browser_tool.cpp) drives.
(function (NX, host) {
'use strict';
const G = globalThis;

// ─── Refs ───────────────────────────────────────────────────────────────────

// An element the agent can act on gets a ref ("e12") the first time a
// snapshot shows it; it keeps it for the life of the page.
NX.refSeq = 0;
NX.refs = new Map();
function refOf(el) {
  if (!el._ref) { el._ref = 'e' + (++NX.refSeq); NX.refs.set(el._ref, el); }
  return el._ref;
}

const collapse = s => String(s).replace(/[\t\n\f\r ]+/g, ' ');
const clip = (s, n) => (s.length > n ? s.slice(0, n - 1) + '…' : s);
const q = s => '"' + String(s).replace(/\\/g, '\\\\').replace(/"/g, '\\"') + '"';
const isHTML = el => el.namespaceURI === NX.HTML_NS;
const shown = el => NX.styleOf(el).display !== 'none';
const seen = el => { const v = NX.styleOf(el).visibility; return v !== 'hidden' && v !== 'collapse'; };

// ─── Roles, names and states ────────────────────────────────────────────────

const TEXT_INPUT = /^(text|search|tel|url|email|password|number|date|month|week|time|datetime-local)$/;
const INTERACTIVE_ROLES = new Set(['button', 'link', 'checkbox', 'radio', 'switch', 'tab', 'menuitem', 'menuitemcheckbox', 'menuitemradio',
  'option', 'combobox', 'textbox', 'searchbox', 'slider', 'spinbutton', 'treeitem', 'listbox', 'gridcell']);
const NAME_FROM_CONTENT = new Set(['clickable', 'button', 'link', 'heading', 'cell', 'gridcell', 'columnheader', 'rowheader', 'option', 'tab', 'menuitem',
  'menuitemcheckbox', 'menuitemradio', 'treeitem', 'checkbox', 'radio', 'switch', 'tooltip', 'caption', 'term']);
const LANDMARK_PARENTS = /^(article|aside|main|nav|section)$/;

function roleOf(el) {
  const explicit = (el.getAttribute('role') || '').trim().split(/\s+/)[0].toLowerCase();
  if (explicit === 'presentation' || explicit === 'none' || explicit === 'generic') return '';
  if (explicit) return explicit;
  if (!isHTML(el)) return el.localName === 'svg' && (el.getAttribute('aria-label') || svgTitle(el)) ? 'img' : '';
  const t = el.localName;
  switch (t) {
    case 'a': case 'area': return el.hasAttribute('href') ? 'link' : '';
    case 'button': return 'button';
    case 'input': {
      const ty = el.type;
      if (ty === 'hidden') return '';
      if (ty === 'checkbox' || ty === 'radio') return ty;
      if (ty === 'range') return 'slider';
      if (ty === 'number') return 'spinbutton';
      if (ty === 'search') return 'searchbox';
      if (/^(button|submit|reset|image|file|color)$/.test(ty)) return 'button';
      return 'textbox';
    }
    case 'select': return el.hasAttribute('multiple') || +el.getAttribute('size') > 1 ? 'listbox' : 'combobox';
    case 'textarea': return 'textbox';
    case 'h1': case 'h2': case 'h3': case 'h4': case 'h5': case 'h6': return 'heading';
    case 'img': return el.getAttribute('alt') === '' ? '' : 'img';
    case 'ul': case 'ol': case 'menu': return 'list';
    case 'li': return 'listitem';
    case 'nav': return 'navigation';
    case 'main': return 'main';
    case 'aside': return 'complementary';
    case 'header': case 'footer': {
      for (let p = el.parentNode; p && p.nodeType === 1; p = p.parentNode) if (LANDMARK_PARENTS.test(p.localName)) return '';
      return t === 'header' ? 'banner' : 'contentinfo';
    }
    case 'form': return 'form';
    case 'section': return el.hasAttribute('aria-label') || el.hasAttribute('aria-labelledby') ? 'region' : '';
    case 'article': return 'article';
    case 'table': return 'table';
    case 'tr': return 'row';
    case 'th': return el.getAttribute('scope') === 'row' ? 'rowheader' : 'columnheader';
    case 'td': return 'cell';
    case 'thead': case 'tbody': case 'tfoot': return 'rowgroup';
    case 'caption': return 'caption';
    case 'dialog': return 'dialog';
    case 'details': case 'fieldset': case 'optgroup': return 'group';
    case 'summary': return 'button';
    case 'progress': return 'progressbar';
    case 'meter': return 'meter';
    case 'option': return 'option';
    case 'hr': return 'separator';
    case 'p': return 'paragraph';
    case 'blockquote': return 'blockquote';
    case 'code': return 'code';
    case 'dt': return 'term';
    case 'dd': return 'definition';
    case 'figure': return 'figure';
    case 'output': return 'status';
    case 'iframe': return 'iframe';
    case 'search': return 'search';
    case 'strong': case 'b': return 'strong';
    case 'em': case 'i': return 'emphasis';
  }
  return '';
}
function svgTitle(el) {
  const t = el.childNodes.find(c => c.nodeType === 1 && c.localName === 'title');
  return t ? collapse(t.textContent).trim() : '';
}

// The words of el as a name: its text, image alts and nested labels, not
// what is hidden.
function contentText(el, depth) {
  let out = '';
  for (const c of kids(el)) {
    if (c.nodeType === 3) out += c.data;
    else if (c.nodeType === 1) {
      if (!shown(c) || c.getAttribute('aria-hidden') === 'true') continue;
      const lab = c.getAttribute('aria-label');
      const t = c.localName;
      if (lab && lab.trim()) out += ' ' + lab + ' ';
      else if (t === 'img' || (t === 'input' && c.type === 'image')) out += ' ' + (c.getAttribute('alt') || '') + ' ';
      else if (t === 'input' && TEXT_INPUT.test(c.type)) out += ' ' + c.value + ' ';
      else if (t === 'select') { const o = c.selectedOptions[0]; out += ' ' + (o ? o.text : '') + ' '; }
      else if (t === 'svg') out += ' ' + svgTitle(c) + ' ';
      else if (t === 'br') out += ' ';
      else if (t !== 'script' && t !== 'style' && t !== 'template' && depth < 30) {
        const block = NX.styleOf(c).display !== 'inline';
        let sub = contentText(c, depth + 1);
        if (!sub.trim() && c.getAttribute('title')) sub = c.getAttribute('title');   // a tooltip names what has no text
        out += (block ? ' ' : '') + sub + (block ? ' ' : '');
      }
    }
  }
  return out;
}
const flat = s => clip(collapse(s).trim(), 160);

function labelText(el) {
  const ls = el.labels ? Array.from(el.labels) : [];
  return ls.map(l => {
    let t = '';
    for (const c of l.childNodes) {
      if (c.nodeType === 3) t += c.data;
      else if (c.nodeType === 1 && c !== el && !c.contains(el) && !/^(input|select|textarea|button)$/.test(c.localName)) t += ' ' + contentText(c, 0) + ' ';
      else if (c.nodeType === 1 && c.contains(el) && c !== el) t += ' ' + labelInside(c, el) + ' ';
    }
    return t;
  }).join(' ');
}
function labelInside(n, el) {
  let t = '';
  for (const c of n.childNodes) {
    if (c === el) continue;
    if (c.nodeType === 3) t += c.data;
    else if (c.nodeType === 1 && !/^(input|select|textarea|button)$/.test(c.localName)) t += ' ' + (c.contains(el) ? labelInside(c, el) : contentText(c, 0)) + ' ';
  }
  return t;
}

function nameOf(el, role) {
  if (role === undefined) role = roleOf(el);
  const by = el.getAttribute('aria-labelledby');
  if (by) {
    const doc = el._doc();
    const s = by.trim().split(/\s+/).map(id => { const r = doc.getElementById(id); return r ? (r.getAttribute('aria-label') || contentText(r, 0)) : ''; }).join(' ');
    if (s.trim()) return flat(s);
  }
  const al = el.getAttribute('aria-label');
  if (al && al.trim()) return flat(al);
  const t = el.localName;
  if (isHTML(el)) {
    if (t === 'input' || t === 'select' || t === 'textarea' || t === 'meter' || t === 'progress' || t === 'output') {
      const ty = el.type;
      if (t === 'input' && (ty === 'submit' || ty === 'reset' || ty === 'button')) {
        const v = el.getAttribute('value');
        if (v !== null && v.trim()) return flat(v);
        if (ty !== 'button') return ty === 'submit' ? 'Submit' : 'Reset';
      }
      if (t === 'input' && ty === 'image') return flat(el.getAttribute('alt') || el.getAttribute('value') || 'Submit');
      const l = flat(labelText(el));
      if (l) return l;
    }
    if (t === 'img' || t === 'area') { const a = el.getAttribute('alt'); if (a && a.trim()) return flat(a); }
    if (t === 'fieldset') { const lg = el.childNodes.find(c => c.nodeType === 1 && c.localName === 'legend'); if (lg) return flat(contentText(lg, 0)); }
    if (t === 'table') { const c = el.childNodes.find(x => x.nodeType === 1 && x.localName === 'caption'); if (c) return flat(contentText(c, 0)); }
    if (t === 'figure') { const c = NX.descendants(el).find(x => x.localName === 'figcaption'); if (c) return flat(contentText(c, 0)); }
    if (t === 'summary' || t === 'button' || (t === 'a' && el.hasAttribute('href'))) {
      const s = flat(contentText(el, 0));
      if (s) return s;
    }
  } else if (t === 'svg') { const s = svgTitle(el); if (s) return flat(s); }
  if (NAME_FROM_CONTENT.has(role)) { const s = flat(contentText(el, 0)); if (s) return s; }
  const ti = el.getAttribute('title');
  if (ti && ti.trim()) return flat(ti);
  const ph = el.getAttribute('placeholder') || el.getAttribute('aria-placeholder');
  if (ph && ph.trim() && (t === 'input' || t === 'textarea' || role === 'textbox' || role === 'searchbox' || role === 'combobox')) return flat(ph);
  return '';
}

// What a control is, in the agent's words: its role, or for inputs whose
// role says little, their type.
function kindOf(el, role) {
  if (el.localName === 'input' && isHTML(el)) {
    const ty = el.type;
    if (ty === 'password' || ty === 'file' || ty === 'color' || /^(date|month|week|time|datetime-local)$/.test(ty)) return ty;
  }
  if (el.isContentEditable && !role) return 'textbox';
  return role || 'clickable';
}

function valueOf(el, role) {
  const t = el.localName;
  if (t === 'input' && isHTML(el)) {
    const ty = el.type;
    if (ty === 'checkbox' || ty === 'radio' || /^(button|submit|reset|image)$/.test(ty)) return null;
    if (ty === 'password') return el.value ? '•'.repeat(Math.min(el.value.length, 12)) : '';
    if (ty === 'file') return el.files && el.files.length ? Array.from(el.files).map(f => f.name).join(', ') : '';
    return el.value;
  }
  if (t === 'textarea') return el.value;
  if (t === 'select') {
    const sel = el.selectedOptions;
    return Array.from(sel).map(o => o.text).join(', ');
  }
  if (t === 'progress' || t === 'meter') return el.getAttribute('value') || '';
  if (el.isContentEditable && !(el.parentNode && el.parentNode.isContentEditable)) return collapse(el.textContent).trim();
  const vn = el.getAttribute('aria-valuetext') || el.getAttribute('aria-valuenow');
  if (vn !== null && (role === 'slider' || role === 'spinbutton' || role === 'progressbar' || role === 'scrollbar' || role === 'meter')) return vn;
  if ((role === 'textbox' || role === 'searchbox' || role === 'combobox') && !/^(input|textarea|select)$/.test(t)) return collapse(el.textContent).trim();
  return null;
}

function statesOf(el, role) {
  const s = [];
  const t = el.localName;
  const aria = k => el.getAttribute('aria-' + k);
  if (t === 'input' && (el.type === 'checkbox' || el.type === 'radio')) s.push(el.indeterminate ? 'mixed' : el.checked ? 'checked' : 'unchecked');
  else if (role === 'checkbox' || role === 'radio' || role === 'switch' || role === 'menuitemcheckbox' || role === 'menuitemradio') {
    const c = aria('checked');
    s.push(c === 'true' ? 'checked' : c === 'mixed' ? 'mixed' : 'unchecked');
  }
  if (t === 'summary' && el.parentNode && el.parentNode.localName === 'details') s.push(el.parentNode.hasAttribute('open') ? 'expanded' : 'collapsed');
  else if (aria('expanded') === 'true') s.push('expanded');
  else if (aria('expanded') === 'false') s.push('collapsed');
  if (aria('pressed') === 'true') s.push('pressed');
  if (aria('selected') === 'true' || (t === 'option' && el.selected)) s.push('selected');
  if ((el._disabled && el._disabled()) || aria('disabled') === 'true') s.push('disabled');
  if (el.hasAttribute('readonly') && /^(input|textarea)$/.test(t)) s.push('readonly');
  if (el.hasAttribute('required') || aria('required') === 'true') s.push('required');
  if (aria('invalid') === 'true') s.push('invalid');
  if (el._doc && el._doc()._active === el) s.push('focused');
  if (role === 'heading') { const m = /^h([1-6])$/.exec(t); s.push('level=' + (m ? m[1] : aria('level') || 2)); }
  return s;
}

// Whether the agent can act on el: links, controls, interactive roles,
// editable regions, and elements a page made clickable (a click handler of
// their own, cursor: pointer of their own, or a tabindex).
function interactive(el) {
  const t = el.localName;
  if (t === 'html' || t === 'body') return false;
  if (isHTML(el)) {
    if ((t === 'a' || t === 'area') && el.hasAttribute('href')) return true;
    if (t === 'button' || t === 'select' || t === 'textarea' || t === 'summary') return true;
    if (t === 'input') return el.type !== 'hidden';
    if (t === 'label') return false;
  }
  const r = (el.getAttribute('role') || '').toLowerCase();
  if (INTERACTIVE_ROLES.has(r)) return true;
  if (el.isContentEditable && !(el.parentNode && el.parentNode.isContentEditable)) return true;
  if (el.hasAttribute('onclick') || el.hasAttribute('onmousedown')) return true;
  const ls = el._ls;
  if (ls && ((ls.click && ls.click.length) || (ls.mousedown && ls.mousedown.length) || (ls.pointerdown && ls.pointerdown.length))) return true;
  const h = el._handlers;
  if (h && (h.click || h.mousedown)) return true;
  const ti = el.getAttribute('tabindex');
  if (ti !== null && +ti >= 0) return true;
  const cur = NX.styleOf(el).cursor;
  return !!cur && /^pointer/.test(cur);
}

// ─── Children, shadow roots and slots ──────────────────────────────────────

function kids(n) {
  if (n.nodeType === 1) {
    if (n.shadowRoot) return n.shadowRoot.childNodes;
    if (n._shadow) return n._shadow.childNodes;
    if (n.localName === 'slot') {
      let host = n;
      while (host.parentNode) host = host.parentNode;
      host = host._host;
      if (host) {
        const name = n.getAttribute('name');
        const got = host.childNodes.filter(c => (name ? c.nodeType === 1 && c.getAttribute('slot') === name : !(c.nodeType === 1 && c.hasAttribute('slot'))));
        if (got.length) return got;
      }
    }
    if (n.localName === 'template') return [];
  }
  return n.childNodes;
}

// ─── The markdown and text writer ───────────────────────────────────────────

class Writer {
  constructor(md) { this.md = md; this.lines = []; this.cur = null; this.base = 0; this.need = 0; this.segs = []; }
  start() {
    let p = '';
    for (const s of this.segs) { p += s.used ? s.rest : s.first; s.used = true; }
    this.cur = p;
    this.base = p.length;
  }
  // A blank line's prefix: the quotes and lists already under way.
  restPrefix() { return this.segs.filter(s => s.used).map(s => s.rest).join('').replace(/\s+$/, ''); }
  flushBreak() {
    if (this.cur !== null) { this.lines.push(this.cur.replace(/\s+$/, '')); this.cur = null; }
    if (this.need >= 2 && this.lines.length && this.lines[this.lines.length - 1] !== this.restPrefix()) this.lines.push(this.restPrefix());
    this.need = 0;
  }
  text(s) {
    if (!s) return;
    if (this.need) {
      if (this.cur === null && !this.lines.length) this.need = 0;
      else { if (!/\S/.test(s)) return; this.flushBreak(); }
    }
    if (this.cur === null || this.cur.length === this.base) {
      s = s.replace(/^ +/, '');
      if (!s) return;
      if (this.cur === null) this.start();
    } else if (this.cur.endsWith(' ') && s[0] === ' ') s = s.slice(1);
    else if (this.tokenEnd && /^[\w"'({\[]/.test(s)) s = ' ' + s;
    this.tokenEnd = false;
    this.cur += s;
  }
  // A control's {...}: apart from the words and controls next to it.
  token(s) {
    if (this.cur !== null && this.cur.length > this.base && !this.need && !/\s$/.test(this.cur)) this.text(' ');
    this.text(s);
    this.tokenEnd = true;
  }
  // Text kept as it is (pre): each line on its own line.
  verbatim(s) {
    const ls = s.replace(/\n$/, '').split('\n');
    for (const l of ls) { this.flushBreak(); this.start(); this.cur += l; this.need = 1; }
  }
  brk(n) { if (n > this.need) this.need = n; }
  push(first, rest) { const s = { first, rest, used: false }; this.segs.push(s); return s; }
  pop(s) { const i = this.segs.lastIndexOf(s); if (i >= 0) this.segs.splice(i, 1); }
  done() {
    if (this.cur !== null) this.lines.push(this.cur.replace(/\s+$/, ''));
    this.cur = null;
    while (this.lines.length && this.lines[this.lines.length - 1].trim() === '') this.lines.pop();
    return this.lines.join('\n');
  }
}

const SKIP = new Set(['script', 'style', 'template', 'noscript', 'head', 'title', 'meta', 'link', 'base', 'datalist', 'param', 'source', 'track']);
const PARA = new Set(['p', 'h1', 'h2', 'h3', 'h4', 'h5', 'h6', 'pre', 'blockquote', 'table', 'hr', 'figure', 'dl', 'form', 'fieldset', 'section', 'article', 'header', 'footer', 'nav', 'main', 'aside', 'details']);

// A control as the agent sees it: {e7 textbox "Email": "ada@example.com"}.
function controlText(el, role) {
  const kind = kindOf(el, role);
  let s = '{' + refOf(el) + ' ' + kind;
  const name = nameOf(el, role || 'clickable');
  if (name) s += ' ' + q(name);
  const st = statesOf(el, role).filter(x => !/^level=/.test(x));
  if (st.length) s += ' ' + st.join(' ');
  const v = valueOf(el, role);
  if (v !== null && v !== '') s += ': ' + q(clip(v, 300));
  if (el.localName === 'select') {
    const opts = Array.from(el.options || []);
    const shownOpts = opts.slice(0, 30).map(o => q(clip(o.text, 60)));
    if (opts.length > 1 || (opts.length === 1 && !v)) s += ' options: ' + shownOpts.join(', ') + (opts.length > 30 ? ' (+' + (opts.length - 30) + ' more)' : '');
  }
  return s + '}';
}

function shortURL(href) {
  try {
    const u = new NX.URL(href), p = new NX.URL(NX.url);
    if (u.origin === p.origin && u.protocol !== 'about:') return (u.pathname + u.search + u.hash) || '/';
  } catch (e) {}
  return href;
}

function blockOf(el) {
  const d = NX.styleOf(el).display;
  return !/^(inline|inline-block|inline-flex|inline-grid|contents|ruby|table-cell)$/.test(d) && d !== 'none';
}

// Writes el's children (or el itself, with self) to w.
function render(node, w, ctx) {
  for (const c of kids(node)) {
    if (c.nodeType === 3) {
      if (ctx.noText || !ctx.vis) continue;
      if (ctx.pre) w.verbatim(c.data);
      else w.text(collapse(c.data));
    } else if (c.nodeType === 1) renderEl(c, w, ctx);
  }
}

function inner(el, ctx, md) {
  const sub = new Writer(md);
  render(el, sub, Object.assign({}, ctx, { pre: false, inline: true }));
  return sub.done().replace(/\s*\n\s*/g, ' ').trim();
}

function renderEl(el, w, ctx) {
  const t = el.localName;
  if (SKIP.has(t) && isHTML(el)) return;
  if (!shown(el)) return;
  const p = el.parentNode;
  if (p && p.nodeType === 1 && p.localName === 'details' && !p.hasAttribute('open') && t !== 'summary') return;
  if (t === 'dialog' && !el.hasAttribute('open')) return;
  const vis = seen(el);
  const md = w.md;
  const c2 = vis === ctx.vis ? ctx : Object.assign({}, ctx, { vis });
  const role = roleOf(el);
  const block = blockOf(el);

  if (!isHTML(el)) {
    if (t === 'svg' && vis) {
      if (!ctx.inAct && interactive(el)) w.token(controlText(el, role || 'clickable'));
      else if (ctx.inline && role === 'img') w.text(' ' + nameOf(el, 'img') + ' ');
    }
    if (t === 'math') { const s = collapse(el.textContent).trim(); if (s) w.text(' ' + s + ' '); }
    return;
  }

  // Controls and other things to act on.
  if (vis && !ctx.inAct && interactive(el)) {
    if ((t === 'a' || t === 'area') && el.hasAttribute('href')) {
      const href = el.href;
      let text = inner(el, Object.assign({}, c2, { inAct: true }), md);
      if (!text) text = nameOf(el, 'link') || shortURL(href).split(/[/?#]/).filter(Boolean).pop() || 'link';
      text = clip(text, 200);
      const js = /^javascript:/i.test(href) || el.getAttribute('href') === '#' || el.getAttribute('href') === '';
      if (block) w.brk(1);
      w.text(md && !js ? '[' + text + '](' + shortURL(href) + '){' + refOf(el) + '}' : '[' + text + ']{' + refOf(el) + '}');
      if (block) w.brk(1);
      return;
    }
    const leaf = /^(input|select|textarea|button|summary)$/.test(t) || el.isContentEditable ||
      !NX.descendants(el).some(d => d.nodeType === 1 && (interactive(d) || (blockOf(d) && shown(d) && collapse(d.textContent).trim())));
    if (leaf) {
      if (block && t !== 'button') w.brk(1);
      w.token(controlText(el, role));
      if (block && t !== 'button') w.brk(1);
      return;
    }
    // A clickable container (a card): its ref first, then what is inside.
    w.brk(1);
    w.text('{' + refOf(el) + ' ' + kindOf(el, role) + (nameOf(el, role) && role !== '' ? ' ' + q(nameOf(el, role)) : '') + '}');
    w.brk(1);
    render(el, w, c2);
    w.brk(1);
    return;
  }

  switch (t) {
    case 'br': if (ctx.inline) w.text(' '); else { w.brk(1); if (w.cur === null && w.need) w.text(''); } return;
    case 'img': {
      if (!vis) return;
      const alt = collapse(el.getAttribute('alt') || el.getAttribute('title') || '').trim();
      if (!alt) return;
      w.text(' ' + (md && !ctx.inline ? '![' + clip(alt, 120) + '](' + shortURL(el.src) + ')' : alt) + ' ');
      return;
    }
    case 'hr': w.brk(2); if (md) { w.text('---'); } w.brk(2); return;
    case 'iframe': case 'frame': case 'embed': case 'object': {
      if (!vis) return;
      const src = el.getAttribute('src') || el.getAttribute('data') || '';
      w.brk(1); w.text('[' + t + (el.getAttribute('title') ? ' ' + q(el.getAttribute('title')) : '') + (src ? ': ' + shortURL(NX.resolveURL(src, NX.baseURL()) || src) : '') + ']'); w.brk(1);
      return;
    }
    case 'video': case 'audio': {
      if (!vis) return;
      const src = el.getAttribute('src') || ((el.childNodes.find(c => c.nodeType === 1 && c.localName === 'source') || { getAttribute: () => '' }).getAttribute('src')) || '';
      w.text(' [' + t + (src ? ': ' + shortURL(NX.resolveURL(src, NX.baseURL()) || src) : '') + '] ');
      return;
    }
    case 'pre': case 'listing': case 'xmp': case 'plaintext': {
      w.brk(2);
      if (md && !ctx.inline) w.verbatim('```');
      const sub = new Writer(md);
      render(el, sub, Object.assign({}, c2, { pre: true }));
      const body = sub.done();
      if (body) w.verbatim(body);
      if (md && !ctx.inline) w.verbatim('```');
      w.brk(2);
      return;
    }
    case 'code': case 'kbd': case 'samp': {
      if (!md || ctx.pre) break;
      const s = inner(el, c2, md);
      if (s) w.text(' `' + s + '` ');
      return;
    }
    case 'h1': case 'h2': case 'h3': case 'h4': case 'h5': case 'h6': {
      if (ctx.inline) break;
      const s = inner(el, c2, md);
      if (!s) return;
      w.brk(2);
      w.text((md ? '#'.repeat(+t[1]) + ' ' : '') + s);
      w.brk(2);
      return;
    }
    case 'blockquote': {
      if (ctx.inline) break;
      w.brk(2);
      const seg = md ? w.push('> ', '> ') : null;
      render(el, w, c2);
      if (seg) w.pop(seg);
      w.brk(2);
      return;
    }
    case 'ul': case 'ol': case 'menu': {
      if (ctx.inline) break;
      const nested = ctx.list || ctx.inLi;
      w.brk(nested ? 1 : 2);
      const start = t === 'ol' ? parseInt(el.getAttribute('start'), 10) : NaN;
      render(el, w, Object.assign({}, c2, { list: { ordered: t === 'ol', n: isNaN(start) ? 1 : start }, inLi: false }));
      w.brk(nested ? 1 : 2);
      return;
    }
    case 'li': {
      if (ctx.inline) break;
      const l = ctx.list || { ordered: false, n: 1 };
      let v = parseInt(el.getAttribute('value'), 10);
      if (!isNaN(v)) l.n = v;
      const marker = l.ordered ? (l.n++) + '. ' : '- ';
      w.brk(1);
      const seg = w.push(marker, ' '.repeat(marker.length));
      render(el, w, Object.assign({}, c2, { list: null, inLi: true }));
      w.pop(seg);
      w.brk(1);
      return;
    }
    case 'dt': w.brk(1); render(el, w, c2); w.brk(1); return;
    case 'dd': {
      w.brk(1);
      const seg = w.push(md ? ': ' : '  ', '  ');
      render(el, w, c2);
      w.pop(seg);
      w.brk(1);
      return;
    }
    case 'table': if (!ctx.inline && renderTable(el, w, c2)) return; break;
    case 'label': {
      const ctl = el.control;
      if (ctl && shown(ctl) && !NX.descendants(el).some(d => d !== ctl && interactive(d))) {
        // The control says its label; the label's words would say it twice.
        if (el.contains(ctl)) render(el, w, Object.assign({}, c2, { noText: true }));
        return;
      }
      break;
    }
    case 'option': case 'optgroup': return;
  }

  if (block && !ctx.inline) {
    const n = PARA.has(t) ? 2 : 1;
    w.brk(n);
    render(el, w, c2);
    w.brk(n);
  } else {
    const d = NX.styleOf(el).display;
    if (d === 'table-cell' || d === 'inline-block') w.text(' ');
    render(el, w, c2);
    if (d === 'table-cell' || d === 'inline-block') w.text(' ');
  }
}

// A table as a markdown table, when it is one; false for a layout table.
function renderTable(el, w, ctx) {
  const rows = [];
  const walkRows = n => {
    for (const c of n.childNodes) {
      if (c.nodeType !== 1 || !shown(c)) continue;
      if (c.localName === 'tr') rows.push(c);
      else if (/^(thead|tbody|tfoot)$/.test(c.localName)) walkRows(c);
    }
  };
  walkRows(el);
  if (!rows.length) return false;
  if (NX.descendants(el).some(d => d.localName === 'table')) return false;
  // Tables used for layout read as text; a table of data has headers, a
  // caption, a border or a role that says so.
  const role = (el.getAttribute('role') || '').trim();
  if (role === 'presentation' || role === 'none') return false;
  const data = /^(table|grid|treegrid)$/.test(role) || +el.getAttribute('border') > 0 || el.hasAttribute('summary') ||
    NX.descendants(el).some(d => /^(th|thead|caption|colgroup)$/.test(d.localName) || /^(columnheader|rowheader)$/.test(d.getAttribute('role') || ''));
  if (!data) return false;
  const cells = rows.map(r => r.childNodes.filter(c => c.nodeType === 1 && (c.localName === 'td' || c.localName === 'th') && shown(c)));
  const cols = Math.max(...cells.map(r => r.reduce((a, c) => a + Math.max(1, +c.getAttribute('colspan') || 1), 0)));
  if (cols < 2 || cols > 14) return false;
  const text = cells.map(r => r.map(c => inner(c, ctx, w.md).replace(/\|/g, '\\|')));
  if (text.some(r => r.some(s => s.length > 400))) return false;
  const caption = el.childNodes.find(c => c.nodeType === 1 && c.localName === 'caption');
  w.brk(2);
  if (caption) { w.text(inner(caption, ctx, w.md)); w.brk(1); }
  text.forEach((r, i) => {
    const cellsOut = [];
    cells[i].forEach((c, k) => { cellsOut.push(r[k]); const span = Math.max(1, +c.getAttribute('colspan') || 1); for (let s = 1; s < span; s++) cellsOut.push(''); });
    while (cellsOut.length < cols) cellsOut.push('');
    w.brk(1);
    if (w.md) {
      w.text('| ' + cellsOut.join(' | ') + ' |');
      if (i === 0) { w.brk(1); w.text('|' + ' --- |'.repeat(cols)); }
    } else w.text(cellsOut.filter(s => s).join(' | '));
  });
  w.brk(2);
  return true;
}

// ─── The accessibility tree ─────────────────────────────────────────────────

function treeOf(root) {
  const out = [];
  const pad = d => '  '.repeat(d);
  let pending = '';
  let pendDepth = 0;
  const flushText = () => {
    const s = collapse(pending).trim();
    if (s) out.push(pad(pendDepth) + '- text: ' + clip(s, 500));
    pending = '';
  };
  const walk = (node, depth, vis) => {
    for (const c of kids(node)) {
      if (c.nodeType === 3) { if (vis) { if (!pending) pendDepth = depth; pending += c.data; } continue; }
      if (c.nodeType !== 1) continue;
      const t = c.localName;
      if ((SKIP.has(t) && isHTML(c)) || !shown(c) || c.getAttribute('aria-hidden') === 'true') continue;
      const p = c.parentNode;
      if (p && p.nodeType === 1 && p.localName === 'details' && !p.hasAttribute('open') && t !== 'summary') continue;
      if (t === 'dialog' && !c.hasAttribute('open')) continue;
      const v = seen(c);
      let role = roleOf(c);
      const act = v && interactive(c);
      if (!role && act) role = kindOf(c, '');
      if (/^(strong|emphasis|code|rowgroup)$/.test(role)) role = '';
      if (role === 'img' && !act && !nameOf(c, 'img')) continue;
      if (t === 'br') { if (pending) pending += ' '; continue; }
      if (t === 'label' && c.control && shown(c.control)) { walk(c, depth, false); continue; }
      if (!role || (!v && !act)) {
        const b = blockOf(c);
        if (b) flushText();
        if (t === 'img' || t === 'svg') continue;
        walk(c, depth, v);
        if (b) flushText();
        continue;
      }
      flushText();
      if (t === 'option' || t === 'optgroup') continue;
      let line = pad(depth) + '- ' + kindOf(c, role);
      const name = nameOf(c, role);
      if (name) line += ' ' + q(name);
      const st = statesOf(c, role).map(x => '[' + x + ']');
      if (st.length) line += ' ' + st.join(' ');
      if (act) line += ' {' + refOf(c) + '}';
      if (role === 'link' && c.href && !/^javascript:/i.test(c.href)) line += ' (' + shortURL(c.href) + ')';
      const val = act ? valueOf(c, role) : null;
      if (val) line += ': ' + q(clip(val, 300));
      if (t === 'select') {
        out.push(line);
        for (const o of Array.from(c.options || []).slice(0, 30)) out.push(pad(depth + 1) + '- option ' + q(clip(o.text, 60)) + (o.selected ? ' [selected]' : ''));
        continue;
      }
      const leafy = /^(input|textarea|img|hr)$/.test(t) || c.isContentEditable;
      if (leafy) { out.push(line); continue; }
      const at = out.length;
      walk(c, depth + 1, v);
      flushText();
      const childLines = out.splice(at);
      if (childLines.length === 1 && /^\s*- text: /.test(childLines[0])) {
        const text = childLines[0].replace(/^\s*- text: /, '');
        if (text !== name) line += ': ' + text;
        out.push(line);
      } else {
        out.push(line + (childLines.length ? ':' : ''));
        for (const l of childLines) out.push(l);
      }
    }
  };
  walk(root, 0, root.nodeType !== 1 || seen(root));
  flushText();
  return out.join('\n');
}

// ─── innerText ──────────────────────────────────────────────────────────────

NX.innerText = function (el) {
  if (!el.isConnected || !NX.displayed(el)) return el.textContent;
  // Items: {s, pre} text, a number of required line breaks, '\n' (br),
  // '\t' (between cells) or ATOM (a replaced element such as an input,
  // which keeps the spaces on both sides of it).
  const ATOM = 0.5;
  const items = [];
  const add = (s, pre) => { if (s) items.push({ s, pre }); };
  const walk = (n, pre) => {
    for (const c of n.childNodes) {
      if (c.nodeType === 3) {
        if (!seen(n.nodeType === 1 ? n : el)) continue;
        if (pre) add(c.data, true);
        else add(collapse(c.data), false);
      } else if (c.nodeType === 1) {
        const t = c.localName;
        if (!shown(c) || (isHTML(c) && (t === 'script' || t === 'style' || t === 'template'))) continue;
        if (n.localName === 'details' && !n.hasAttribute('open') && t !== 'summary') continue;
        if (t === 'dialog' && !c.hasAttribute('open')) continue;
        if (t === 'br') { items.push('\n'); continue; }
        if (t === 'select' && isHTML(c)) {
          items.push(ATOM);
          for (const o of c.options) { items.push(1); add(collapse(o.text).trim(), false); items.push(1); }
          items.push(ATOM);
          continue;
        }
        if (isHTML(c) && /^(input|textarea|img|video|audio|canvas|iframe|embed|object|meter|progress)$/.test(t)) { items.push(ATOM); continue; }
        const d = NX.styleOf(c).display;
        const ws = NX.styleOf(c).whiteSpace;
        const p2 = ws ? /^pre/.test(ws) : pre || /^(pre|listing|xmp|plaintext)$/.test(t);
        if (d === 'table-cell') { walk(c, p2); if (c.nextElementSibling) items.push('\t'); continue; }
        if (d === 'table-row') {
          // A row ends in a newline (one that blank rows keep), but for the table's last row.
          walk(c, p2);
          const table = c.closest('table');
          const rows = table ? table.querySelectorAll('tr') : [];
          if (!table || rows[rows.length - 1] !== c) items.push('\n');
          continue;
        }
        const req = !seen(c) ? 0 : t === 'p' ? 2 : /^(block|list-item|table|flex|grid|table-caption|flow-root)$/.test(d) ? 1 : 0;
        if (req) items.push(req);
        walk(c, p2);
        if (req) items.push(req);
      }
    }
  };
  walk(el, false);
  // Required breaks at the start and end go; next to each other, the most
  // wins. Collapsible spaces at the start and end of a line go, and runs of
  // them across elements become one.
  let out = '', breaks = 0, space = false, started = false, afterAtom = false;
  const flush = () => { if (breaks) { out += '\n'.repeat(breaks); breaks = 0; space = false; afterAtom = false; } };
  for (const it of items) {
    if (typeof it === 'number' && it !== ATOM) { if (started) breaks = Math.max(breaks, it); continue; }
    if (it === ATOM) {
      if (breaks) { space = false; afterAtom = started = true; continue; }   // breaks on both sides of it count once
      if (space) out += ' ';
      space = false;
      afterAtom = started = true;
      continue;
    }
    if (it === '\n' || it === '\t') {
      flush();
      if (it === '\t' && space && afterAtom) out += ' ';
      out += it;
      space = afterAtom = false;
      started = true;
      continue;
    }
    let s = it.s;
    if (it.pre) { flush(); if (space) out += ' '; out += s; space = afterAtom = false; started = true; continue; }
    if (s[0] === ' ') { space = true; s = s.slice(1); }
    if (!s) continue;
    flush();
    if (space && (afterAtom || (out && !/[\n\t]$/.test(out)))) out += ' ';
    space = false;
    if (s[s.length - 1] === ' ') { space = true; s = s.slice(0, -1); }
    out += s;
    afterAtom = false;
    started = true;
  }
  return out;
};

NX.describeEl = function (el) {
  const role = roleOf(el);
  const name = nameOf(el, role);
  return kindOf(el, role) + (name ? ' ' + q(name) : '') + ' {' + refOf(el) + '}';
};

NX.execCommand = function (cmd, value) {
  cmd = String(cmd).toLowerCase();
  const doc = NX.doc, el = doc && doc._active;
  if (cmd === 'inserttext' && el && editable(el)) { insertText(el, String(value === undefined ? '' : value)); return true; }
  if (cmd === 'copy' || cmd === 'cut') { NX.clipboard = el && 'value' in el ? String(el.value) : ''; return true; }
  if (cmd === 'selectall') return true;
  return false;
};

// ─── Finding elements ───────────────────────────────────────────────────────

function find(target) {
  const doc = NX.doc;
  target = String(target === undefined ? '' : target).trim();
  if (!target) return { error: 'Give a target: an element ref from the snapshot (e12), text=... or a CSS selector.' };
  if (/^e\d+$/.test(target)) {
    const el = NX.refs.get(target);
    if (!el) return { error: 'This page has no element ' + target + '. Take a new snapshot for the current refs.' };
    if (!el.isConnected) return { error: 'Element ' + target + ' is no longer on the page. Take a new snapshot for the current refs.' };
    return { el };
  }
  let m = /^text=(.*)$/s.exec(target);
  if (m) return byText(m[1]);
  m = /^(?:label|placeholder|name)=(.*)$/s.exec(target);
  if (m) return byName(m[1]);
  let el;
  try { el = doc.querySelector(target); } catch (e) {
    return { error: target + ' is not a ref (e12), text=..., label=... or a CSS selector: ' + e.message };
  }
  if (!el) return { error: 'No element matches ' + target + '.' };
  return { el };
}
function unquote(s) {
  s = s.trim();
  const m = /^"(.*)"$/s.exec(s) || /^'(.*)'$/s.exec(s);
  return m ? { s: m[1], exact: true } : { s, exact: false };
}
function byName(raw) {
  const { s, exact } = unquote(raw);
  const want = s.toLowerCase();
  const els = NX.descendants(NX.doc).filter(e => interactive(e) && NX.visible(e));
  let el = els.find(e => nameOf(e) === s) || (!exact && els.find(e => nameOf(e).toLowerCase() === want)) || (!exact && els.find(e => nameOf(e).toLowerCase().includes(want)));
  if (!el) return { error: 'No control named ' + q(s) + ' on the page.' };
  return { el };
}
function actTarget(el) {
  for (let n = el; n && n.nodeType === 1; n = n.parentNode) if (interactive(n)) return n;
  return el;
}
function byText(raw) {
  const { s, exact } = unquote(raw);
  const want = collapse(s).trim().toLowerCase();
  if (!want) return { error: 'text= needs some text.' };
  const doc = NX.doc;
  const root = doc.body || doc.documentElement;
  if (!root) return { error: 'The page is empty.' };
  // Controls named so come first.
  const named = NX.descendants(root).filter(e => interactive(e) && NX.visible(e));
  let hit = named.find(e => nameOf(e).toLowerCase() === want);
  if (hit) return { el: hit };
  // Then the smallest visible element whose text is (or holds) it.
  let best = null, bestExact = null;
  const visit = el => {
    if (!shown(el) || (isHTML(el) && SKIP.has(el.localName))) return false;
    const text = collapse(contentText(el, 0)).trim().toLowerCase();
    if (!text.includes(want)) return false;
    let inChild = false;
    for (const c of kids(el)) if (c.nodeType === 1 && visit(c)) inChild = true;
    if (!inChild && seen(el)) { if (!best) best = el; }
    if (text === want && seen(el) && !bestExact) bestExact = el;
    return true;
  };
  visit(root);
  hit = bestExact || (exact ? null : best);
  if (!hit) return { error: 'No element with the text ' + q(s) + ' on the page.' };
  return { el: actTarget(hit) };
}

// ─── Actions ────────────────────────────────────────────────────────────────

const ev = (Cls, type, init) => { const e = new Cls(type, Object.assign({ bubbles: true, cancelable: true, composed: true, view: NX.win }, init || {})); e.isTrusted = true; return e; };
const fire = (el, e) => NX.dispatch(el, e);
const plain = (type, bubbles) => { const e = new NX.Event(type, { bubbles: bubbles !== false }); e.isTrusted = true; return e; };

function editable(el) {
  if (el.localName === 'textarea') return true;
  if (el.localName === 'input') return TEXT_INPUT.test(el.type) || el.type === 'range' || el.type === 'color';
  return !!el.isContentEditable;
}
function readonly(el) { return /^(input|textarea)$/.test(el.localName) && el.hasAttribute('readonly'); }
function setValue(el, v) {
  if (el.isContentEditable && !/^(input|textarea)$/.test(el.localName)) el.textContent = v;
  else el.value = v;
}
function getValue(el) { return el.isContentEditable && !/^(input|textarea)$/.test(el.localName) ? el.textContent : String(el.value); }
function insertText(el, s) {
  if (!fire(el, ev(NX.InputEvent, 'beforeinput', { inputType: 'insertText', data: s }))) return;
  setValue(el, getValue(el) + s);
  fire(el, ev(NX.InputEvent, 'input', { inputType: 'insertText', data: s, cancelable: false }));
}

let hovered = null;
function hover(el) {
  if (hovered === el) return;
  const init = { clientX: 1, clientY: 1 };
  if (hovered && hovered.isConnected) {
    fire(hovered, ev(NX.PointerEvent, 'pointerout', Object.assign({ relatedTarget: el }, init)));
    fire(hovered, ev(NX.PointerEvent, 'pointerleave', Object.assign({ relatedTarget: el, bubbles: false, cancelable: false }, init)));
    fire(hovered, ev(NX.MouseEvent, 'mouseout', Object.assign({ relatedTarget: el }, init)));
    fire(hovered, ev(NX.MouseEvent, 'mouseleave', Object.assign({ relatedTarget: el, bubbles: false, cancelable: false }, init)));
  }
  const old = hovered;
  hovered = el;
  NX.hovered = el;
  fire(el, ev(NX.PointerEvent, 'pointerover', Object.assign({ relatedTarget: old }, init)));
  fire(el, ev(NX.PointerEvent, 'pointerenter', Object.assign({ relatedTarget: old, bubbles: false, cancelable: false }, init)));
  fire(el, ev(NX.MouseEvent, 'mouseover', Object.assign({ relatedTarget: old }, init)));
  fire(el, ev(NX.MouseEvent, 'mouseenter', Object.assign({ relatedTarget: old, bubbles: false, cancelable: false }, init)));
  fire(el, ev(NX.PointerEvent, 'pointermove', init));
  fire(el, ev(NX.MouseEvent, 'mousemove', init));
}

function usable(el, what) {
  if (!NX.visible(el)) return NX.describeEl(el) + ' is not visible, so it cannot be ' + what + '.';
  if ((el._disabled && el._disabled()) || el.getAttribute('aria-disabled') === 'true') return NX.describeEl(el) + ' is disabled.';
  return null;
}

function click(el, opts) {
  opts = opts || {};
  const bad = usable(el, 'clicked');
  if (bad) return { error: bad };
  hover(el);
  const init = { clientX: 1, clientY: 1, button: 0, buttons: 1, detail: opts.count || 1 };
  fire(el, ev(NX.PointerEvent, 'pointerdown', init));
  if (fire(el, ev(NX.MouseEvent, 'mousedown', init))) {
    let f = el;
    while (f && f.nodeType === 1 && !NX.focusable(f)) f = f.parentNode;
    NX.focus(f && f.nodeType === 1 ? f : null);
  }
  const up = Object.assign({}, init, { buttons: 0 });
  fire(el, ev(NX.PointerEvent, 'pointerup', up));
  fire(el, ev(NX.MouseEvent, 'mouseup', up));
  if (el.localName === 'option') {
    const sel = el.parentNode && (el.parentNode.localName === 'select' ? el.parentNode : el.parentNode.parentNode);
    if (sel && sel.localName === 'select') return selectOptions(sel, [el.value]);
  }
  NX.activate(el, ev(NX.MouseEvent, 'click', up));
  if (opts.count === 2) {
    NX.activate(el, ev(NX.MouseEvent, 'click', Object.assign({}, up, { detail: 2 })));
    fire(el, ev(NX.MouseEvent, 'dblclick', Object.assign({}, up, { detail: 2 })));
  }
  return { ok: true };
}

function controlOf(el) {
  if (el.localName === 'label' && el.control) return el.control;
  return el;
}

function typeInto(el, text, opts) {
  el = controlOf(el);
  if (!editable(el)) {
    const inside = NX.descendants(el).find(d => editable(d) && NX.visible(d));
    if (!inside) return { error: NX.describeEl(el) + ' is not a text field.' };
    el = inside;
  }
  const bad = usable(el, 'typed into');
  if (bad) return { error: bad };
  if (readonly(el)) return { error: NX.describeEl(el) + ' is read-only.' };
  hover(el);
  NX.focus(el);
  text = String(text === undefined ? '' : text);
  if (el.localName === 'input' && !TEXT_INPUT.test(el.type) && el.type !== 'text') {
    // date, range, color: the value at once, as a picker sets it.
    el.value = text;
    fire(el, ev(NX.InputEvent, 'input', { cancelable: false }));
    fire(el, plain('change'));
    el._valueAtFocus = el.value;
    return { ok: true };
  }
  if (!opts.append && getValue(el) !== '') {
    if (fire(el, ev(NX.InputEvent, 'beforeinput', { inputType: 'deleteContentBackward' }))) {
      setValue(el, '');
      fire(el, ev(NX.InputEvent, 'input', { inputType: 'deleteContentBackward', cancelable: false }));
    }
  }
  for (const ch of text) {
    const key = ch === '\n' ? 'Enter' : ch;
    if (ch === '\n' && el.localName !== 'textarea' && !el.isContentEditable) { pressKey(el, 'Enter'); continue; }
    const kd = ev(NX.KeyboardEvent, 'keydown', { key, code: codeOf(key) });
    if (fire(el, kd)) {
      fire(el, ev(NX.KeyboardEvent, 'keypress', { key, code: codeOf(key) }));
      const max = +el.getAttribute('maxlength');
      if (!(el.hasAttribute('maxlength') && max >= 0 && getValue(el).length >= max)) insertText(el, ch);
    }
    fire(el, ev(NX.KeyboardEvent, 'keyup', { key, code: codeOf(key) }));
  }
  if (el.isConnected && /^(input|textarea)$/.test(el.localName) && el._valueAtFocus !== el.value) {
    fire(el, plain('change'));
    el._valueAtFocus = el.value;
  }
  if (opts.submit && el.isConnected) pressKey(el, 'Enter');
  return { ok: true };
}

function selectOptions(el, values) {
  el = controlOf(el);
  if (el.localName !== 'select') return { error: NX.describeEl(el) + ' is not a <select>; click its option instead.' };
  const bad = usable(el, 'changed');
  if (bad) return { error: bad };
  const opts = Array.from(el.options);
  const picked = [];
  for (const raw of values) {
    const v = String(raw);
    const o = opts.find(x => x.value === v) || opts.find(x => x.text === v) || opts.find(x => x.label === v) ||
      opts.find(x => x.text.toLowerCase() === v.toLowerCase().trim()) || opts.find(x => x.text.toLowerCase().includes(v.toLowerCase().trim()));
    if (!o) return { error: NX.describeEl(el) + ' has no option ' + q(v) + '. Its options: ' + opts.slice(0, 40).map(x => q(x.text)).join(', ') };
    if (o._disabled && o._disabled()) return { error: 'The option ' + q(o.text) + ' is disabled.' };
    picked.push(o);
  }
  if (!el.multiple && picked.length > 1) return { error: NX.describeEl(el) + ' takes only one option.' };
  hover(el);
  NX.focus(el);
  if (el.multiple) for (const o of opts) o.selected = picked.includes(o);
  else if (picked[0]) picked[0].selected = true;
  fire(el, ev(NX.InputEvent, 'input', { cancelable: false }));
  fire(el, plain('change'));
  el._valueAtFocus = el.value;
  return { ok: true };
}

function setChecked(el, want) {
  el = controlOf(el);
  const role = roleOf(el);
  const isBox = el.localName === 'input' && (el.type === 'checkbox' || el.type === 'radio');
  if (!isBox && !/^(checkbox|radio|switch|menuitemcheckbox|menuitemradio)$/.test(role)) return { error: NX.describeEl(el) + ' is not a checkbox or radio button.' };
  const state = () => (isBox ? el.checked : el.getAttribute('aria-checked') === 'true');
  if (state() === want) return { ok: true };
  if (!want && el.type === 'radio') return { error: 'A radio button is unchecked by checking another one in its group.' };
  const r = click(el);
  if (r.error) return r;
  if (state() !== want) return { error: 'Clicking ' + NX.describeEl(el) + ' did not ' + (want ? 'check' : 'uncheck') + ' it.' };
  return { ok: true };
}

const CODES = { Enter: 'Enter', Tab: 'Tab', Escape: 'Escape', Backspace: 'Backspace', Delete: 'Delete', ' ': 'Space', ArrowUp: 'ArrowUp',
  ArrowDown: 'ArrowDown', ArrowLeft: 'ArrowLeft', ArrowRight: 'ArrowRight', Home: 'Home', End: 'End', PageUp: 'PageUp', PageDown: 'PageDown' };
function codeOf(key) {
  if (CODES[key]) return CODES[key];
  if (/^[a-z]$/i.test(key)) return 'Key' + key.toUpperCase();
  if (/^[0-9]$/.test(key)) return 'Digit' + key;
  return '';
}
const KEY_ALIASES = { enter: 'Enter', return: 'Enter', tab: 'Tab', esc: 'Escape', escape: 'Escape', backspace: 'Backspace', delete: 'Delete', del: 'Delete',
  space: ' ', spacebar: ' ', up: 'ArrowUp', down: 'ArrowDown', left: 'ArrowLeft', right: 'ArrowRight', arrowup: 'ArrowUp', arrowdown: 'ArrowDown',
  arrowleft: 'ArrowLeft', arrowright: 'ArrowRight', home: 'Home', end: 'End', pageup: 'PageUp', pagedown: 'PageDown' };

function focusables() {
  const all = NX.descendants(NX.doc).filter(e => NX.focusable(e) && !(e.getAttribute('tabindex') !== null && +e.getAttribute('tabindex') < 0));
  const pos = all.filter(e => +e.getAttribute('tabindex') > 0).sort((a, b) => +a.getAttribute('tabindex') - +b.getAttribute('tabindex'));
  return pos.concat(all.filter(e => !(+e.getAttribute('tabindex') > 0)));
}

function implicitSubmit(el) {
  const f = el.form;
  if (!f) return;
  const btn = NX.descendants(f._doc()).find(e => e.form === f && ((e.localName === 'button' && e.type === 'submit') || (e.localName === 'input' && (e.type === 'submit' || e.type === 'image'))));
  if (btn) { if (!btn._disabled()) NX.activate(btn, ev(NX.MouseEvent, 'click', { detail: 0 })); return; }
  NX.submitForm(f, null, true);
}

function pressKey(target, combo) {
  const parts = String(combo).split('+').filter((p, i, a) => p !== '' || i === a.length - 1);
  let key = parts.pop() || '+';
  const mods = { ctrlKey: false, shiftKey: false, altKey: false, metaKey: false };
  for (const m of parts) {
    const k = m.toLowerCase();
    if (k === 'control' || k === 'ctrl') mods.ctrlKey = true;
    else if (k === 'shift') mods.shiftKey = true;
    else if (k === 'alt' || k === 'option') mods.altKey = true;
    else if (k === 'meta' || k === 'cmd' || k === 'command') mods.metaKey = true;
  }
  if (KEY_ALIASES[key.toLowerCase()]) key = KEY_ALIASES[key.toLowerCase()];
  else if (key.length > 1 && /^f([1-9]|1[0-2])$/i.test(key)) key = key.toUpperCase();
  const el = target || (NX.doc._active && NX.doc._active.isConnected ? NX.doc._active : NX.doc.body || NX.doc.documentElement);
  if (!el) return { error: 'The page is empty.' };
  const init = Object.assign({ key, code: codeOf(key) }, mods);
  const ok = fire(el, ev(NX.KeyboardEvent, 'keydown', init));
  const printable = key.length === 1 || key === 'Enter';
  if (ok && printable && !mods.ctrlKey && !mods.metaKey) fire(el, ev(NX.KeyboardEvent, 'keypress', init));
  if (ok) {
    const t = el.localName;
    const textField = editable(el) && !readonly(el);
    if (key === 'Enter') {
      if (t === 'textarea' || (el.isContentEditable && t !== 'input')) insertText(el, '\n');
      else if (t === 'input') {
        if (el._valueAtFocus !== undefined && el._valueAtFocus !== el.value) { fire(el, plain('change')); el._valueAtFocus = el.value; }
        if (el.type !== 'checkbox' && el.type !== 'radio' && !/^(button|submit|reset|image)$/.test(el.type)) implicitSubmit(el);
        else el.click();
      } else if (t === 'a' || t === 'button' || t === 'summary' || roleOf(el) === 'button' || roleOf(el) === 'link') el.click();
    } else if (key === ' ' && !textField) {
      if (/^(button|summary)$/.test(t) || (t === 'input' && /^(checkbox|radio|button|submit|reset)$/.test(el.type)) || /^(button|checkbox|switch|radio)$/.test(roleOf(el))) el.click();
      else NX.scrollBy(0, NX.viewport.height - 40);
    } else if (key === 'Tab') {
      const list = focusables();
      let i = list.indexOf(el);
      i = mods.shiftKey ? (i <= 0 ? list.length - 1 : i - 1) : (i + 1) % Math.max(list.length, 1);
      if (list[i]) NX.focus(list[i]);
    } else if (key === 'Backspace' && textField) {
      const v = getValue(el);
      if (v && fire(el, ev(NX.InputEvent, 'beforeinput', { inputType: 'deleteContentBackward' }))) {
        setValue(el, mods.ctrlKey ? v.replace(/\S*\s*$/, '') : v.slice(0, -1));
        fire(el, ev(NX.InputEvent, 'input', { inputType: 'deleteContentBackward', cancelable: false }));
      }
    } else if (key === 'Escape') {
      const dlg = NX.descendants(NX.doc).reverse().find(d => d.localName === 'dialog' && d.hasAttribute('open'));
      if (dlg && typeof dlg.close === 'function') { if (fire(dlg, plain('cancel', false))) dlg.close(); }
    } else if ((key === 'ArrowDown' || key === 'ArrowUp') && t === 'select' && !el.multiple) {
      const opts = Array.from(el.options).filter(o => !o._disabled());
      const i = opts.findIndex(o => o.selected);
      const o = opts[key === 'ArrowDown' ? Math.min(opts.length - 1, i + 1) : Math.max(0, i - 1)];
      if (o && !o.selected) { o.selected = true; fire(el, ev(NX.InputEvent, 'input', { cancelable: false })); fire(el, plain('change')); el._valueAtFocus = el.value; }
    } else if (key === 'PageDown' || key === 'PageUp' || key === 'End' || key === 'Home' || ((key === 'ArrowDown' || key === 'ArrowUp') && !textField)) {
      if (!textField) scrollPage(key === 'PageDown' ? 'down' : key === 'PageUp' ? 'up' : key === 'End' ? 'bottom' : key === 'Home' ? 'top' : key === 'ArrowDown' ? 'small-down' : 'small-up');
    } else if (key.length === 1 && textField && !mods.ctrlKey && !mods.metaKey && !mods.altKey) {
      insertText(el, key);
    } else if (mods.ctrlKey && key.toLowerCase() === 'a' && textField) {
      if (el.select) el.select();
    }
  }
  fire(el, ev(NX.KeyboardEvent, 'keyup', init));
  return { ok: true };
}

function scrollPage(how, el) {
  const h = NX.viewport.height;
  if (el) {
    if (typeof el.scrollIntoView === 'function') try { el.scrollIntoView(); } catch (e) {}
    fire(el, plain('scroll', false));
  } else {
    const dy = how === 'up' ? -h + 40 : how === 'top' ? -1e9 : how === 'bottom' ? 1e9 : how === 'small-down' ? 40 : how === 'small-up' ? -40 : h - 40;
    NX.scrollBy(0, dy);
  }
  if (NX.doc) fire(NX.doc, plain('scroll'));
  fire(G, plain('scroll', false));
  fire(G, plain('scrollend', false));
  return { ok: true };
}

function upload(el, files) {
  el = controlOf(el);
  if (!(el.localName === 'input' && el.type === 'file')) {
    const inside = NX.descendants(el).find(d => d.localName === 'input' && d.type === 'file');
    if (!inside) return { error: NX.describeEl(el) + ' is not a file input.' };
    el = inside;
  }
  if (el._disabled()) return { error: NX.describeEl(el) + ' is disabled.' };
  const list = (files || []).map(f => {
    let bytes;
    if (f.base64 !== undefined) { const bin = atob(f.base64); bytes = new Uint8Array(bin.length); for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i); }
    else bytes = String(f.text || '');
    return new G.File([bytes], String(f.name || 'file'), { type: f.type || '' });
  });
  if (!el.multiple && list.length > 1) return { error: NX.describeEl(el) + ' takes one file.' };
  el._files = list;
  fire(el, ev(NX.InputEvent, 'input', { cancelable: false }));
  fire(el, plain('change'));
  return { ok: true };
}

function submit(el) {
  const f = el.localName === 'form' ? el : el.form || (el.closest && el.closest('form'));
  if (!f) return { error: NX.describeEl(el) + ' is not in a form.' };
  f.requestSubmit();
  return { ok: true };
}

// ─── Evaluating the agent's script ──────────────────────────────────────────

function show(v, depth) {
  depth = depth || 0;
  if (v === undefined) return 'undefined';
  if (v === null || typeof v === 'number' || typeof v === 'boolean') return String(v);
  if (typeof v === 'string') return depth ? JSON.stringify(v) : v;
  if (typeof v === 'bigint') return v + 'n';
  if (typeof v === 'function') return 'function ' + (v.name || '(anonymous)');
  if (typeof v === 'symbol') return v.toString();
  if (v instanceof Error) return (v.name || 'Error') + ': ' + v.message;
  if (v.nodeType === 1) return '<' + v.localName + (v.id ? '#' + v.id : '') + (v.className && typeof v.className === 'string' ? '.' + v.className.trim().split(/\s+/).join('.') : '') + '> ' + clip(collapse(v.textContent).trim(), 200);
  if (v.nodeType !== undefined) return '#' + (v.nodeName || 'node').replace(/^#/, '');
  if (depth > 4) return '…';
  if (Array.isArray(v) || (typeof v.length === 'number' && typeof v.item === 'function')) {
    const a = Array.from(v);
    return '[' + a.slice(0, 200).map(x => show(x, depth + 1)).join(', ') + (a.length > 200 ? ', … (' + a.length + ' items)' : '') + ']';
  }
  try {
    const s = JSON.stringify(v, (k, x) => (x && typeof x === 'object' && x.nodeType !== undefined ? show(x, 9) : typeof x === 'bigint' ? x + 'n' : x));
    if (s !== undefined) return s;
  } catch (e) {}
  return String(v);
}
NX.evalOut = null;
function evaluate(code, target) {
  NX.evalOut = { done: false };
  let v;
  try {
    if (target) {
      const f = find(target);
      if (f.error) { NX.evalOut = { done: true, error: f.error }; return; }
      const fn = (0, eval)('(' + code + ')');
      if (typeof fn !== 'function') { NX.evalOut = { done: true, error: 'With a target, the script is a function that gets the element, like el => el.value.' }; return; }
      v = fn(f.el);
    } else {
      code = String(code);
      try { v = (0, eval)(code); } catch (e) {
        // Statements with await or return run as the body of an async function.
        if (!(e instanceof SyntaxError) || !/\b(await|return)\b/.test(code)) throw e;
        v = (0, eval)('(async () => {\n' + code + '\n})()');
      }
      if (typeof v === 'function') v = v();
    }
  } catch (e) { NX.evalOut = { done: true, error: show(e) }; return; }
  if (v && typeof v.then === 'function') {
    v.then(r => { NX.evalOut = { done: true, value: clip(show(r), 50000) }; }, e => { NX.evalOut = { done: true, error: show(e) }; });
  } else NX.evalOut = { done: true, value: clip(show(v), 50000) };
}

// ─── Loading a page ─────────────────────────────────────────────────────────

const esc = s => String(s).replace(/&/g, '&amp;').replace(/</g, '&lt;').replace(/>/g, '&gt;').replace(/"/g, '&quot;');
let queue = [];
let loadStep = null;
let globalsDone = false;

function lastModified() {
  const d = new Date();
  const p = n => (n < 10 ? '0' : '') + n;
  return p(d.getMonth() + 1) + '/' + p(d.getDate()) + '/' + d.getFullYear() + ' ' + p(d.getHours()) + ':' + p(d.getMinutes()) + ':' + p(d.getSeconds());
}

function load(url, status, type, body, opts) {
  opts = opts || {};
  NX.url = String(url);
  NX.status = status;
  NX.historyLength = opts.historyLength || 1;
  NX.refSeq = opts.refBase || 0;
  NX.lastModified = lastModified();
  if (opts.confirm !== undefined) NX.confirmAnswer = opts.confirm;
  if (opts.prompt !== undefined) NX.promptAnswer = opts.prompt;
  if (!globalsDone) { NX.defineGlobals(); globalsDone = true; }
  const doc = NX.newDocument();
  NX.doc = doc;
  doc.referrer = opts.referrer || '';
  const mime = String(type || '').split(';')[0].trim().toLowerCase();
  doc.contentType = mime || 'text/html';
  NX.live = false;
  NX.loaded = false;
  body = body === undefined || body === null ? '' : String(body);
  if (!mime || /html/.test(mime)) NX.parseInto(doc, body);
  else if (/^text\/|json|javascript|ecmascript|xml|csv|yaml|toml|x-sh|markdown/.test(mime))
    NX.parseInto(doc, '<html><head></head><body><pre style="word-wrap: break-word; white-space: pre-wrap;">' + esc(body) + '</pre></body></html>');
  else if (/^image\//.test(mime)) {
    const name = NX.url.split(/[?#]/)[0].split('/').pop() || 'image';
    NX.parseInto(doc, '<html><head><title>' + esc(name) + '</title></head><body><img alt="' + esc(name + ' (' + mime + ')') + '" src="' + esc(NX.url) + '"></body></html>');
  } else {
    NX.parseInto(doc, '<html><head></head><body></body></html>');
    NX.notes.push('This is not a page but a ' + (mime || 'binary') + ' file' + (opts.size ? ' of ' + opts.size + ' bytes' : '') + '. Save it with the http tool (save_to) or curl.');
  }
  doc.readyState = 'loading';
  if (NX.idGlobals) NX.idGlobals();
  for (const l of NX.descendants(doc)) {
    if (l.localName === 'link' && /(^|\s)stylesheet(\s|$)/i.test(l.getAttribute('rel') || '') && !/(^|\s)alternate(\s|$)/i.test(l.getAttribute('rel') || '')) NX.fetchCSS(l);
  }
  NX.live = true;
  const scripts = NX.descendants(doc).filter(e => e.localName === 'script' && isHTML(e) && NX.scriptType(e));
  const blocking = [], asyncs = [], deferred = [];
  for (const s of scripts) {
    const mod = NX.scriptType(s) === 'module';
    if (s.hasAttribute('async') && (mod || s.hasAttribute('src'))) asyncs.push(s);
    else if (mod || (s.hasAttribute('defer') && s.hasAttribute('src'))) deferred.push(s);
    else blocking.push(s);
  }
  queue = [];
  for (const s of blocking) queue.push(() => { if (s.isConnected) NX.runScript(s); });
  for (const s of deferred) queue.push(() => { if (s.isConnected) NX.runScript(s); });
  queue.push(() => {
    doc.readyState = 'interactive';
    fire(doc, plain('readystatechange', false));
    fire(doc, plain('DOMContentLoaded'));
  });
  for (const s of asyncs) queue.push(() => { if (s.isConnected) NX.runScript(s); });
  loadStep = () => {
    for (const el of NX.descendants(doc)) {
      if ((el.localName === 'img' && el.getAttribute('src')) || el.localName === 'iframe') fire(el, plain('load', false));
    }
    NX.loaded = true;
    doc.readyState = 'complete';
    fire(doc, plain('readystatechange', false));
    const e = plain('load', false);
    e.target = doc;
    fire(G, e);
    fire(G, plain('pageshow', false));
  };
  queue.push(loadStep);
}

// One step of the load: the next script or event. Timers due now run before
// the load event, as they would while a page waits for its images.
function step() {
  if (!queue.length) return false;
  if (queue[0] === loadStep && NX.tick(NX.vnow())) return true;
  const f = queue.shift();
  try { f(); } catch (e) { NX.reportError(e); }
  return queue.length > 0;
}

// ─── __nx: what the C++ side calls ──────────────────────────────────────────

function snapshot(opts) {
  opts = opts || {};
  const doc = NX.doc;
  if (!doc) return '';
  let root = doc.body || doc.documentElement;
  if (opts.target) {
    const f = find(opts.target);
    if (f.error) return '(' + f.error + ')';
    root = f.el;
  }
  if (!root) return '';
  const format = opts.format || 'markdown';
  if (format === 'tree') return treeOf(root);
  if (format === 'html') return clip(root.outerHTML, 400000);
  const w = new Writer(format === 'markdown');
  const ctx = { vis: true, pre: false, inline: false, list: null, inAct: false, noText: false };
  if (root !== doc.body && root !== doc.documentElement) renderEl(root, w, ctx);
  else render(root, w, ctx);
  return w.done();
}

function act(json) {
  let a;
  try { a = typeof json === 'string' ? JSON.parse(json) : json; } catch (e) { return JSON.stringify({ error: 'Bad action: ' + e.message }); }
  const r = run(a || {});
  return JSON.stringify(r);
}
function run(a) {
  const doc = NX.doc;
  if (!doc) return { error: 'No page is open.' };
  const need = () => { const f = find(a.target); return f; };
  switch (a.action) {
    case 'click': case 'dblclick': { const f = need(); if (f.error) return f; return click(f.el, { count: a.action === 'dblclick' || a.count === 2 ? 2 : 1 }); }
    case 'hover': { const f = need(); if (f.error) return f; const bad = usable(f.el, 'hovered'); if (bad && !/disabled/.test(bad)) return { error: bad }; hover(f.el); return { ok: true }; }
    case 'type': case 'fill': { const f = need(); if (f.error) return f; return typeInto(f.el, a.text, { append: !!a.append, submit: !!a.submit }); }
    case 'select': { const f = need(); if (f.error) return f; const v = Array.isArray(a.values) ? a.values : a.values !== undefined ? [a.values] : a.text !== undefined ? [a.text] : []; if (!v.length) return { error: 'select needs values (option values or their text).' }; return selectOptions(f.el, v); }
    case 'check': case 'uncheck': { const f = need(); if (f.error) return f; return setChecked(f.el, a.action === 'check'); }
    case 'press': {
      let el = null;
      if (a.target) { const f = need(); if (f.error) return f; el = f.el; if (NX.focusable(el)) NX.focus(el); }
      const keys = String(a.key || '').split(/\s+/).filter(Boolean);
      if (!keys.length) return { error: 'press needs a key, like Enter, Tab, Escape, ArrowDown or Control+A.' };
      for (const k of keys) pressKey(el && el.isConnected ? el : null, k);
      return { ok: true };
    }
    case 'focus': { const f = need(); if (f.error) return f; NX.focus(f.el); return { ok: true }; }
    case 'submit': { const f = need(); if (f.error) return f; return submit(f.el); }
    case 'scroll': {
      if (a.target) { const f = need(); if (f.error) return f; return scrollPage('', f.el); }
      return scrollPage(a.text || a.direction || 'down');
    }
    case 'upload': { const f = need(); if (f.error) return f; return upload(f.el, a.files); }
    case 'find': { const f = need(); if (f.error) return f; return { ok: true, found: NX.describeEl(f.el) }; }
  }
  return { error: 'Unknown action ' + a.action + '.' };
}

function drain() {
  const out = { logs: NX.logs, dialogs: NX.dialogs, notes: NX.notes };
  NX.logs = []; NX.dialogs = []; NX.notes = [];
  return JSON.stringify(out);
}

function takeNav() {
  const n = NX.pendingNav;
  NX.pendingNav = null;
  if (!n) return '';
  const o = Object.assign({}, n);
  if (o.body !== undefined && o.body !== null && typeof o.body !== 'string') {
    const b = new Uint8Array(o.body instanceof ArrayBuffer ? o.body : o.body.buffer || o.body);
    let s = '';
    for (let i = 0; i < b.length; i++) s += String.fromCharCode(b[i]);
    o.body64 = btoa(s);
    delete o.body;
  }
  return JSON.stringify(o);
}

const nx = {
  load, step, snapshot, act, drain, takeNav, evaluate,
  tick: deadline => NX.tick(deadline),
  timers: () => NX.timerCount(),
  now: () => NX.vnow(),
  advance: ms => { if (NX.advance) NX.advance(ms); },
  has: target => { const f = find(target); return !f.error && NX.visible(f.el); },
  hasText: text => { const t = collapse(text).trim().toLowerCase(); const b = NX.doc && (NX.doc.body || NX.doc.documentElement); return !!b && collapse(NX.innerText(b)).toLowerCase().includes(t); },
  evalResult: () => JSON.stringify(NX.evalOut || { done: true, value: 'undefined' }),
  title: () => (NX.doc ? NX.doc.title : ''),
  url: () => NX.url,
  refSeq: () => NX.refSeq,
  answers: (confirm, prompt) => { NX.confirmAnswer = confirm; NX.promptAnswer = prompt === null ? undefined : prompt; },
  text: () => { const b = NX.doc && (NX.doc.body || NX.doc.documentElement); return b ? NX.innerText(b) : ''; },
};
Object.defineProperty(G, '__nx', { value: nx, enumerable: false, configurable: false, writable: false });
for (const k of ['__nxi', '__host']) {
  const d = Object.getOwnPropertyDescriptor(G, k);
  if (d && d.configurable) Object.defineProperty(G, k, { value: d.value, enumerable: false, configurable: false, writable: false });
}
})(globalThis.__nxi, globalThis.__host);
