// html.js — the console browser's HTML parser: a tokenizer and a tree builder
// that follow HTML5 for what pages rely on (implied end tags, tables and
// foster parenting, raw text elements, entities, SVG), without the full
// adoption agency.
(function (NX) {
'use strict';

// ─── Entities ───────────────────────────────────────────────────────────────

const ENT = Object.create(null);
const LEGACY = new Set(['amp', 'lt', 'gt', 'quot', 'AMP', 'LT', 'GT', 'QUOT']);
'nbsp iexcl cent pound curren yen brvbar sect uml copy ordf laquo not shy reg macr deg plusmn sup2 sup3 acute micro para middot cedil sup1 ordm raquo frac14 frac12 frac34 iquest Agrave Aacute Acirc Atilde Auml Aring AElig Ccedil Egrave Eacute Ecirc Euml Igrave Iacute Icirc Iuml ETH Ntilde Ograve Oacute Ocirc Otilde Ouml times Oslash Ugrave Uacute Ucirc Uuml Yacute THORN szlig agrave aacute acirc atilde auml aring aelig ccedil egrave eacute ecirc euml igrave iacute icirc iuml eth ntilde ograve oacute ocirc otilde ouml divide oslash ugrave uacute ucirc uuml yacute thorn yuml'
  .split(' ').forEach((n, i) => { ENT[n] = String.fromCharCode(160 + i); LEGACY.add(n); });
Object.assign(ENT, { amp: '&', lt: '<', gt: '>', quot: '"', apos: "'", AMP: '&', LT: '<', GT: '>', QUOT: '"', Tab: '\t', NewLine: '\n' });
('OElig:338 oelig:339 Scaron:352 scaron:353 Yuml:376 fnof:402 circ:710 tilde:732 ensp:8194 emsp:8195 thinsp:8201 zwnj:8204 zwj:8205 ' +
 'lrm:8206 rlm:8207 ndash:8211 mdash:8212 lsquo:8216 rsquo:8217 sbquo:8218 ldquo:8220 rdquo:8221 bdquo:8222 dagger:8224 Dagger:8225 ' +
 'bull:8226 hellip:8230 permil:8240 prime:8242 Prime:8243 lsaquo:8249 rsaquo:8250 oline:8254 frasl:8260 euro:8364 trade:8482 ' +
 'larr:8592 uarr:8593 rarr:8594 darr:8595 harr:8596 crarr:8629 lArr:8656 uArr:8657 rArr:8658 dArr:8659 hArr:8660 forall:8704 part:8706 ' +
 'exist:8707 empty:8709 nabla:8711 isin:8712 notin:8713 ni:8715 prod:8719 sum:8721 minus:8722 lowast:8727 radic:8730 prop:8733 ' +
 'infin:8734 ang:8736 and:8743 or:8744 cap:8745 cup:8746 int:8747 there4:8756 sim:8764 cong:8773 asymp:8776 ne:8800 equiv:8801 le:8804 ' +
 'ge:8805 sub:8834 sup:8835 nsub:8836 sube:8838 supe:8839 oplus:8853 otimes:8855 perp:8869 sdot:8901 lceil:8968 rceil:8969 lfloor:8970 ' +
 'rfloor:8971 lang:10216 rang:10217 loz:9674 spades:9824 clubs:9827 hearts:9829 diams:9830 check:10003 checkmark:10003 cross:10007 ' +
 'star:9734 starf:9733 bigstar:9733 phone:9742 female:9792 male:9794 hyphen:8208 dash:8208 nbhy:8209 half:189 dollar:36 num:35 ' +
 'percnt:37 lpar:40 rpar:41 ast:42 plus:43 comma:44 period:46 sol:47 colon:58 semi:59 equals:61 quest:63 commat:64 lsqb:91 bsol:92 ' +
 'rsqb:93 lowbar:95 grave:96 lcub:123 verbar:124 vert:124 rcub:125 excl:33 laquo:171 raquo:187 rsquor:8217 ldquor:8222 apos:39 ' +
 'Alpha:913 Beta:914 Gamma:915 Delta:916 Epsilon:917 Zeta:918 Eta:919 Theta:920 Iota:921 Kappa:922 Lambda:923 Mu:924 Nu:925 Xi:926 ' +
 'Omicron:927 Pi:928 Rho:929 Sigma:931 Tau:932 Upsilon:933 Phi:934 Chi:935 Psi:936 Omega:937 alpha:945 beta:946 gamma:947 delta:948 ' +
 'epsilon:949 zeta:950 eta:951 theta:952 iota:953 kappa:954 lambda:955 mu:956 nu:957 xi:958 omicron:959 pi:960 rho:961 sigmaf:962 ' +
 'sigma:963 tau:964 upsilon:965 phi:966 chi:967 psi:968 omega:969 thetasym:977 upsih:978 piv:982 middot:183 centerdot:183 ' +
 'copysr:8471 incare:8453 numero:8470 ohm:937 angst:197 hbar:8463 ell:8467 weierp:8472 image:8465 real:8476 alefsym:8501 ' +
 'nearr:8599 nwarr:8598 searr:8600 swarr:8601 ldots:8230 mldr:8230 nldr:8229 setminus:8726 cdot:267 times:215 div:247 pm:177')
  .split(' ').forEach(p => { const c = p.indexOf(':'); ENT[p.slice(0, c)] = String.fromCodePoint(+p.slice(c + 1)); });
// &#128;..&#159; mean what windows-1252 has there.
const W1252 = [8364, 129, 8218, 402, 8222, 8230, 8224, 8225, 710, 8240, 352, 8249, 338, 141, 381, 143, 144, 8216, 8217, 8220, 8221, 8226,
  8211, 8212, 732, 8482, 353, 8250, 339, 157, 382, 376];

function codePoint(n) {
  if (n === 0 || n > 0x10ffff || (n >= 0xd800 && n <= 0xdfff)) return '�';
  if (n >= 128 && n <= 159) return String.fromCharCode(W1252[n - 128]);
  return String.fromCodePoint(n);
}

const ENT_RE = /&(?:#[xX]([0-9a-fA-F]+);?|#([0-9]+);?|([A-Za-z][A-Za-z0-9]*)(;?))/g;
function decode(s, attr) {
  if (s.indexOf('&') < 0) return s;
  return s.replace(ENT_RE, (m, hex, dec, name, semi, off, all) => {
    if (hex !== undefined) return codePoint(parseInt(hex, 16));
    if (dec !== undefined) return codePoint(parseInt(dec, 10));
    if (semi && ENT[name] !== undefined) return ENT[name];
    // Without ';': the longest legacy name that starts it.
    for (let n = Math.min(name.length, 6); n >= 2; n--) {
      const k = name.slice(0, n);
      if (LEGACY.has(k)) {
        const next = n < name.length ? name[n] : all[off + m.length] || '';
        if (attr && (n < name.length || /[=A-Za-z0-9]/.test(next))) return m;
        return ENT[k] + name.slice(n) + semi;
      }
    }
    return m;
  });
}
NX.decodeEntities = decode;

// ─── Tree building ──────────────────────────────────────────────────────────

const set = s => new Set(s.split(' '));
const HEAD_TAGS = set('base basefont bgsound link meta noframes script style template title noscript');
const CLOSES_P = set('address article aside blockquote center details dialog dir div dl fieldset figcaption figure footer form h1 h2 h3 h4 h5 h6 header hgroup hr main menu nav ol p pre section summary table ul li dd dt plaintext xmp listing search');
const HEADINGS = set('h1 h2 h3 h4 h5 h6');
const FORMATTING = set('a b big code em font i nobr s small strike strong tt u');
const SCOPE = set('applet caption html table td th marquee object template');
const RAW = set('script style xmp iframe noembed noframes noscript');
const RCDATA = set('textarea title');
const TABLE_CTX = set('table tbody thead tfoot tr');
const SECTIONS = set('tbody thead tfoot');
const SPECIAL_LI_STOP = set('address div p');
const SVG_TAGS = {};
for (const t of 'altGlyph altGlyphDef altGlyphItem animateColor animateMotion animateTransform clipPath feBlend feColorMatrix feComponentTransfer feComposite feConvolveMatrix feDiffuseLighting feDisplacementMap feDistantLight feDropShadow feFlood feFuncA feFuncB feFuncG feFuncR feGaussianBlur feImage feMerge feMergeNode feMorphology feOffset fePointLight feSpecularLighting feSpotLight feTile feTurbulence foreignObject glyphRef linearGradient radialGradient textPath'.split(' '))
  SVG_TAGS[t.toLowerCase()] = t;
const SVG_ATTRS = {};
for (const a of 'attributeName attributeType baseFrequency baseProfile calcMode clipPathUnits diffuseConstant edgeMode filterUnits glyphRef gradientTransform gradientUnits kernelMatrix kernelUnitLength keyPoints keySplines keyTimes lengthAdjust limitingConeAngle markerHeight markerUnits markerWidth maskContentUnits maskUnits numOctaves pathLength patternContentUnits patternTransform patternUnits pointsAtX pointsAtY pointsAtZ preserveAlpha preserveAspectRatio primitiveUnits refX refY repeatCount repeatDur requiredExtensions requiredFeatures specularConstant specularExponent spreadMethod startOffset stdDeviation stitchTiles surfaceScale systemLanguage tableValues targetX targetY textLength viewBox viewTarget xChannelSelector yChannelSelector zoomAndPan'.split(' '))
  SVG_ATTRS[a.toLowerCase()] = a;

const TAG_RE = /<([A-Za-z][^\t\n\f\r />]*)/y;
const ATTR_RE = /[\t\n\f\r /]*([^\t\n\f\r />"'=][^\t\n\f\r />=]*|=[^\t\n\f\r />=]*)(?:[\t\n\f\r ]*=[\t\n\f\r ]*(?:"([^"]*)"?|'([^']*)'?|([^\t\n\f\r >]*)))?/y;
const END_RE = /<\/([A-Za-z][^\t\n\f\r />]*)[^>]*>?/y;

function rawAppend(parent, n) {
  if (parent.localName === 'template' && parent.namespaceURI === NX.HTML_NS) parent = parent.content;
  const kids = parent.childNodes;
  const last = kids[kids.length - 1];
  if (n.nodeType === 3 && last && last.nodeType === 3) { last._data += n._data; return last; }
  n._idx = kids.length;
  kids.push(n);
  n.parentNode = parent;
  return n;
}
function rawInsertBefore(parent, n, ref) {
  const kids = parent.childNodes;
  const at = ref._idx;
  const prev = kids[at - 1];
  if (n.nodeType === 3 && prev && prev.nodeType === 3) { prev._data += n._data; return prev; }
  kids.splice(at, 0, n);
  for (let i = at; i < kids.length; i++) kids[i]._idx = i;
  n.parentNode = parent;
  return n;
}

// Builds the tree for src into root (a document, or a fragment's container
// element when ctx is set).
function build(root, src, ctx) {
  const doc = root.nodeType === 9 ? root : root.ownerDocument;
  src = src.replace(/\r\n?/g, '\n').replace(/\u0000/g, '');
  const stack = [];
  let html = null, head = null, body = null, form = null;
  let mode = 0;   // 0: before <head> ends, 2: in the body
  let base = -1;   // the root's place on the stack, for a fragment
  if (ctx) {
    const chain = [];
    for (let e = root; e && e.nodeType === 1; e = e.parentNode) chain.unshift(e);
    stack.push(...chain);
    base = stack.length - 1;
    mode = 2;
    for (let n = ctx; n && n.nodeType === 1; n = n.parentNode) if (n.localName === 'form') { form = n; break; }
  }
  const cur = () => stack[stack.length - 1];
  const ensureHtml = () => {
    if (html) return;
    html = doc.createElement('html');
    rawAppend(root, html);
    stack.push(html);
  };
  const ensureHead = () => {
    ensureHtml();
    if (head) return;
    head = doc.createElement('head');
    rawAppend(html, head);
  };
  const ensureBody = attrs => {
    if (ctx) return;
    ensureHead();
    if (!body) {
      body = doc.createElement('body');
      if (attrs) setAttrs(body, attrs);
      rawAppend(html, body);
      stack.length = 0;
      stack.push(html, body);
    } else if (attrs) mergeAttrs(body, attrs);
    mode = 2;
  };
  const inForeign = () => { for (let i = stack.length - 1; i >= 0; i--) { const e = stack[i]; if (e.namespaceURI !== NX.HTML_NS) return e.localName === 'foreignObject' ? null : e.namespaceURI; if (e.localName !== 'svg') return null; } return null; };
  function setAttrs(el, attrs) {
    for (const [k, v] of attrs) if (!el._attrs.some(a => a.name === k)) el._attrs.push(new NX.Attr(k, v, el));
  }
  function mergeAttrs(el, attrs) { setAttrs(el, attrs); }
  function find(tag, boundary) {
    for (let i = stack.length - 1; i >= 0; i--) {
      const e = stack[i];
      if (e.namespaceURI === NX.HTML_NS ? e.localName === tag : e.localName.toLowerCase() === tag) return i;
      if (i <= base) return -1;
      if (boundary.has(e.localName) && e.namespaceURI === NX.HTML_NS) return -1;
    }
    return -1;
  }
  const BUTTON_SCOPE = new Set([...SCOPE, 'button']);
  const LIST_SCOPE = new Set([...SCOPE, 'ol', 'ul']);
  const TABLE_SCOPE = set('html table template');
  let sawDoctype = false;
  const inTemplate = () => stack.some(e => e.localName === 'template' && e.namespaceURI === NX.HTML_NS);
  const popTo = i => { if (i > base) stack.length = i; };
  const pop = () => { if (stack.length - 1 > base) stack.pop(); };
  const closeP = () => { const i = find('p', BUTTON_SCOPE); if (i >= 0) popTo(i); };
  const tableIdx = () => { for (let i = stack.length - 1; i >= 0; i--) { if (stack[i].localName === 'table') return i; if (stack[i].localName === 'template' || stack[i].localName === 'html') return -1; } return -1; };

  // What may stand directly in a table, a row group or a row.
  function tableChild(parent, n) {
    const t = n.localName;
    if (n.namespaceURI !== NX.HTML_NS) return false;
    if (t === 'script' || t === 'style' || t === 'template') return true;
    if (parent === 'table') return /^(caption|colgroup|tbody|thead|tfoot|tr|form)$/.test(t) || (t === 'input' && /^hidden$/i.test(n.getAttribute('type') || ''));
    if (parent === 'tr') return t === 'td' || t === 'th';
    return t === 'tr';
  }
  function insert(n) {
    const p = cur();
    // Content that is not allowed directly in a table goes in front of it.
    if (TABLE_CTX.has(p.localName) && p.namespaceURI === NX.HTML_NS && !(n.nodeType === 3 && /^[\t\n\f\r ]*$/.test(n._data)) && n.nodeType !== 8 &&
        !(n.nodeType === 1 && tableChild(p.localName, n))) {
      const ti = tableIdx();
      if (ti >= 0) {
        const table = stack[ti];
        if (table.parentNode) return rawInsertBefore(table.parentNode, n, table);
        return rawAppend(stack[ti - 1], n);
      }
    }
    return rawAppend(p, n);
  }
  function openEl(tag, attrs, selfClosing) {
    const ns = inForeign();
    let el;
    if (ns || tag === 'svg' || tag === 'math') {
      const isSvg = ns ? ns === NX.SVG_NS : tag === 'svg';
      el = doc.createElementNS(isSvg ? NX.SVG_NS : 'http://www.w3.org/1998/Math/MathML', isSvg ? SVG_TAGS[tag] || tag : tag);
      for (const [k, v] of attrs) if (!el._attrs.some(a => a.name === k)) el._attrs.push(new NX.Attr(isSvg ? SVG_ATTRS[k] || k : k, v, el));
      insert(el);
      if (!selfClosing) stack.push(el);
      return el;
    }
    el = doc.createElement(tag);
    setAttrs(el, attrs);
    if (!ctx || NX.parsingDocument) el._parserInserted = true;
    insert(el);
    if (!NX.VOID.has(tag)) stack.push(el);
    return el;
  }
  function text(t) {
    if (!t) return;
    if (mode < 2 && !ctx && !inTemplate()) {
      const lead = /^[\t\n\f\r ]*/.exec(t)[0];
      if (lead.length === t.length) return;
      t = t.slice(lead.length);
      ensureBody();
    }
    // In table context whitespace stays, anything else is fostered.
    insert(new NX.Text(t, doc));
  }

  function startTag(tag, attrs, selfClosing) {
    if (inForeign()) {
      // HTML elements that break out of SVG and MathML.
      if (/^(b|big|blockquote|body|br|center|code|dd|div|dl|dt|em|embed|h[1-6]|head|hr|i|img|li|listing|menu|meta|nobr|ol|p|pre|ruby|s|small|span|strong|strike|sub|sup|table|tt|u|ul|var)$/.test(tag)) {
        while (stack.length - 1 > base && stack.length > 1 && cur().namespaceURI !== NX.HTML_NS) stack.pop();
      } else return openEl(tag, attrs, selfClosing);
    }
    if (tag === 'html') { ensureHtml(); mergeAttrs(html, attrs); return null; }
    if (mode < 2 && !ctx && !inTemplate()) {
      if (tag === 'head') { ensureHead(); mergeAttrs(head, attrs); return null; }
      if (tag === 'template') {
        ensureHead();
        stack.length = 0;
        stack.push(html, head);
        return openEl(tag, attrs, selfClosing);
      }
      if (HEAD_TAGS.has(tag)) {
        ensureHead();
        const saved = stack.slice();
        stack.length = 0;
        stack.push(html, head);
        const el = openEl(tag, attrs, selfClosing);
        stack.length = 0;
        stack.push(...saved);
        return el;
      }
      if (tag === 'body' || tag === 'frameset') { ensureBody(attrs); return null; }
      ensureBody();
    }
    if (tag === 'body') { ensureBody(attrs); return null; }
    if (tag === 'head') return null;
    const inSelect = find('select', set('html table template')) >= 0;
    if (inSelect) {
      if (tag === 'option') { if (cur().localName === 'option') pop(); return openEl(tag, attrs); }
      if (tag === 'optgroup') { if (cur().localName === 'option') pop(); if (cur().localName === 'optgroup') pop(); return openEl(tag, attrs); }
      if (tag === 'hr') { if (cur().localName === 'option') pop(); if (cur().localName === 'optgroup') pop(); return openEl(tag, attrs); }
      if (tag === 'select' || tag === 'input' || tag === 'textarea' || tag === 'keygen') {
        popTo(find('select', set('html table template')));
        if (tag === 'select') return null;
      } else if (tag !== 'script' && tag !== 'template' && tag !== 'style') return null;
    }
    // In quirks mode (no doctype) a table goes inside an open p.
    if (CLOSES_P.has(tag) && !(tag === 'table' && !ctx && !sawDoctype)) closeP();
    if (HEADINGS.has(tag) && HEADINGS.has(cur().localName)) pop();
    switch (tag) {
      case 'li': case 'dd': case 'dt': {
        const same = tag === 'li' ? ['li'] : ['dd', 'dt'];
        for (let i = stack.length - 1; i >= 0; i--) {
          const e = stack[i];
          if (same.includes(e.localName)) { popTo(i); break; }
          if (SCOPE.has(e.localName) || e.localName === 'ul' || e.localName === 'ol' || e.localName === 'dl' || e.localName === 'menu' ||
              (e.localName !== 'address' && e.localName !== 'div' && e.localName !== 'p' && /^(article|aside|blockquote|body|center|details|dialog|dir|fieldset|figure|footer|form|header|main|nav|section)$/.test(e.localName))) break;
        }
        break;
      }
      case 'a': {
        const i = find('a', set('html table td th caption template'));
        if (i >= 0) popTo(i);
        break;
      }
      case 'button': { const i = find('button', SCOPE); if (i >= 0) popTo(i); break; }
      case 'nobr': { const i = find('nobr', SCOPE); if (i >= 0) popTo(i); break; }
      case 'form':
        if (form && find('template', set('html')) < 0) return null;
        break;
      case 'option': if (cur().localName === 'option') pop(); break;
      case 'optgroup': if (cur().localName === 'option') pop(); if (cur().localName === 'optgroup') pop(); break;
      case 'table': {
        if (cur().localName === 'table') popTo(stack.length - 1);
        break;
      }
      case 'caption': case 'colgroup': case 'tbody': case 'thead': case 'tfoot': {
        const ti = tableIdx();
        if (ti >= 0) popTo(ti + 1);
        break;
      }
      case 'col': {
        const ti = tableIdx();
        if (ti >= 0) {
          if (cur().localName !== 'colgroup') { popTo(ti + 1); openEl('colgroup', []); }
          return openEl('col', attrs);
        }
        return null;
      }
      case 'tr': {
        const ti = tableIdx();
        if (ti < 0) return null;
        let i = stack.length - 1;
        while (i > ti && !SECTIONS.has(stack[i].localName)) i--;
        popTo(i + 1);
        if (cur().localName === 'table') openEl('tbody', []);
        break;
      }
      case 'td': case 'th': {
        const ti = tableIdx();
        if (ti < 0) return null;
        let i = stack.length - 1;
        while (i > ti && stack[i].localName !== 'tr' && !SECTIONS.has(stack[i].localName)) i--;
        popTo(i + 1);
        if (cur().localName === 'table') openEl('tbody', []);
        if (SECTIONS.has(cur().localName)) openEl('tr', []);
        break;
      }
      case 'image': tag = 'img'; break;
      case 'isindex': return null;
    }
    // Table structure tags outside a table are dropped.
    if (/^(caption|colgroup|tbody|thead|tfoot|tr|td|th)$/.test(tag) && tableIdx() < 0 && !(ctx && /^(table|tbody|thead|tfoot|tr)$/.test(ctx.localName))) return null;
    const el = openEl(tag, attrs, selfClosing);
    if (tag === 'form') form = el;
    return el;
  }

  function endTag(tag) {
    if (inForeign()) {
      for (let i = stack.length - 1; i > 0; i--) {
        const e = stack[i];
        if (e.localName.toLowerCase() === tag) { popTo(i); return; }
        if (e.namespaceURI === NX.HTML_NS) break;
      }
    }
    switch (tag) {
      case 'head': if (mode < 2) mode = 1; return;
      case 'body': case 'html': return;
      case 'br': startTag('br', [], false); return;
      case 'p': { const i = find('p', BUTTON_SCOPE); if (i >= 0) popTo(i); else if (mode === 2) { openEl('p', []); pop(); } return; }
      case 'li': { const i = find('li', LIST_SCOPE); if (i >= 0) popTo(i); return; }
      case 'form': { form = null; const i = find('form', SCOPE); if (i >= 0) popTo(i); return; }
      case 'table': { const i = find('table', TABLE_SCOPE); if (i >= 0) popTo(i); return; }
      case 'tr': { const i = find('tr', set('html table template')); if (i >= 0) popTo(i); return; }
      case 'td': case 'th': { const i = find(tag, set('html table template')); if (i >= 0) popTo(i); return; }
      case 'tbody': case 'thead': case 'tfoot': { const i = find(tag, set('html table template')); if (i >= 0) popTo(i); return; }
      case 'select': { const i = find('select', set('html table template')); if (i >= 0) popTo(i); return; }
    }
    if (HEADINGS.has(tag)) {
      for (let i = stack.length - 1; i >= 0; i--) {
        if (HEADINGS.has(stack[i].localName)) { popTo(i); return; }
        if (SCOPE.has(stack[i].localName)) return;
      }
      return;
    }
    const i = find(tag, SCOPE);
    if (i < 0) return;
    // A formatting element closed across a block stays open instead.
    if (FORMATTING.has(tag)) for (let j = i + 1; j < stack.length; j++) if (!FORMATTING.has(stack[j].localName)) return;
    popTo(i);
  }

  let i = 0;
  const n = src.length;
  if (!ctx) doc.compatMode = /^\s*(<!--[\s\S]*?-->\s*)*<!doctype\s+html/i.test(src) ? 'CSS1Compat' : 'BackCompat';
  while (i < n) {
    const lt = src.indexOf('<', i);
    if (lt < 0) { text(decode(src.slice(i))); break; }
    if (lt > i) text(decode(src.slice(i, lt)));
    i = lt;
    const c1 = src[i + 1];
    if (c1 === '!') {
      if (src.startsWith('<!--', i)) {
        let e = src.indexOf('-->', i + 4);
        let data;
        if (src.startsWith('<!-->', i)) { data = ''; e = i + 2; }
        else if (src.startsWith('<!--->', i)) { data = ''; e = i + 3; }
        else data = e < 0 ? src.slice(i + 4) : src.slice(i + 4, e);
        const cm = new NX.Comment(data, doc);
        if (mode < 2 && !ctx) { if (html) rawAppend(head && mode === 1 ? html : head || html, cm); else rawAppend(root, cm); } else insert(cm);
        i = e < 0 ? n : e + 3;
        continue;
      }
      const gt = src.indexOf('>', i);
      const inner = src.slice(i + 2, gt < 0 ? n : gt);
      if (/^doctype/i.test(inner)) {
        sawDoctype = true;
        if (!ctx && !html) rawAppend(root, new NX.DocumentType((/^doctype\s+([^\s>]+)/i.exec(inner) || [, 'html'])[1].toLowerCase(), doc));
      } else if (/^\[CDATA\[/.test(inner) && inForeign()) {
        const e = src.indexOf(']]>', i);
        text(src.slice(i + 9, e < 0 ? n : e));
        i = e < 0 ? n : e + 3;
        continue;
      } else insert(new NX.Comment(inner, doc));
      i = gt < 0 ? n : gt + 1;
      continue;
    }
    if (c1 === '?') {
      const gt = src.indexOf('>', i);
      insert(new NX.Comment(src.slice(i + 1, gt < 0 ? n : gt), doc));
      i = gt < 0 ? n : gt + 1;
      continue;
    }
    if (c1 === '/') {
      END_RE.lastIndex = i;
      const m = END_RE.exec(src);
      if (m) { i = END_RE.lastIndex; endTag(m[1].toLowerCase()); continue; }
      const gt = src.indexOf('>', i);
      if (src[i + 2] === '>') { i += 3; continue; }
      if (i + 2 >= n) { text('</'); i = n; continue; }
      insert(new NX.Comment(src.slice(i + 2, gt < 0 ? n : gt), doc));
      i = gt < 0 ? n : gt + 1;
      continue;
    }
    TAG_RE.lastIndex = i;
    const m = TAG_RE.exec(src);
    if (!m) { text('<'); i++; continue; }
    const tag = m[1].toLowerCase();
    let j = TAG_RE.lastIndex;
    const attrs = [];
    let selfClosing = false;
    for (;;) {
      while (j < n && /[\t\n\f\r ]/.test(src[j])) j++;
      if (j >= n) break;
      if (src[j] === '>') { j++; break; }
      if (src[j] === '/') {
        if (src[j + 1] === '>') { selfClosing = true; j += 2; break; }
        j++;
        continue;
      }
      ATTR_RE.lastIndex = j;
      const a = ATTR_RE.exec(src);
      if (!a || ATTR_RE.lastIndex === j) { j++; continue; }
      j = ATTR_RE.lastIndex;
      const name = a[1].toLowerCase();
      const raw = a[2] !== undefined ? a[2] : a[3] !== undefined ? a[3] : a[4] !== undefined ? a[4] : '';
      if (!attrs.some(x => x[0] === name)) attrs.push([name, decode(raw, true)]);
    }
    i = j;
    const el = startTag(tag, attrs, selfClosing);
    if (!el || el.namespaceURI !== NX.HTML_NS) continue;
    if (RAW.has(tag) || RCDATA.has(tag) || tag === 'plaintext') {
      let end = n, after = n;
      if (tag !== 'plaintext') {
        const re = new RegExp('</' + tag + '(?=[\\t\\n\\f\\r />])', 'ig');
        re.lastIndex = i;
        const em = re.exec(src);
        if (em) { end = em.index; const gt = src.indexOf('>', end); after = gt < 0 ? n : gt + 1; }
      }
      let content = src.slice(i, end);
      if (tag === 'textarea' && content[0] === '\n') content = content.slice(1);
      if (RCDATA.has(tag)) content = decode(content);
      if (content) rawAppend(el, new NX.Text(content, doc));
      if (stack[stack.length - 1] === el) stack.pop();
      i = after;
    } else if ((tag === 'pre' || tag === 'listing') && src[i] === '\n') i++;
  }
  if (!ctx) {
    ensureHead();
    if (!body && !descendants(html).some(e => e.localName === 'frameset')) { body = doc.createElement('body'); rawAppend(html, body); }
  }
}
const descendants = n => NX.descendants(n);

NX.parsingDocument = false;
NX.parseInto = function (doc, html) {
  doc.replaceChildren();
  NX.parsingDocument = true;
  try { build(doc, html, null); } finally { NX.parsingDocument = false; }
  doc._ids = null;
};
// The nodes html makes in context (an element), in a fragment.
NX.parseFragment = function (html, context) {
  const doc = (context && context.ownerDocument) || NX.doc;
  const ctxName = context && context.localName ? context.localName : 'body';
  const holder = doc.createElement(/^(table|tbody|thead|tfoot|tr|select|template)$/.test(ctxName) ? ctxName : 'div');
  if (context && context.namespaceURI === NX.SVG_NS) {
    const svg = doc.createElementNS(NX.SVG_NS, 'svg');
    build(svg, html, svg);
    const f = doc.createDocumentFragment();
    while (svg.firstChild) f.appendChild(svg.firstChild);
    return f;
  }
  const realCtx = holder;
  if (ctxName === 'table' || ctxName === 'tbody' || ctxName === 'thead' || ctxName === 'tfoot' || ctxName === 'tr') {
    // Parse inside a real table so rows and cells land where they should.
    const t = doc.createElement('table');
    let inner = t;
    if (ctxName !== 'table') { const s = doc.createElement(ctxName === 'tr' ? 'tbody' : ctxName); rawAppend(t, s); inner = s; if (ctxName === 'tr') { const r = doc.createElement('tr'); rawAppend(s, r); inner = r; } }
    build(inner, html, inner);
    const f = doc.createDocumentFragment();
    while (inner.firstChild) f.appendChild(inner.firstChild);
    return f;
  }
  build(realCtx, html, context || realCtx);
  const f = doc.createDocumentFragment();
  const src = realCtx.localName === 'template' ? realCtx.content : realCtx;
  while (src.firstChild) f.appendChild(src.firstChild);
  return f;
};
NX.HTML_NS = NX.HTML_NS || 'http://www.w3.org/1999/xhtml';
})(globalThis.__nxi);
