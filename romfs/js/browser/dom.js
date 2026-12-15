// dom.js — the DOM of the console browser: events, nodes, elements and their
// form-control behaviour, documents, and HTML serialization.
(function (NX) {
'use strict';

// ─── Events ─────────────────────────────────────────────────────────────────

class Event {
  constructor(type, init) {
    if (arguments.length === 0) throw new TypeError("Failed to construct 'Event': 1 argument required, but only 0 present.");
    init = init || {};
    this.type = String(type);
    this.bubbles = !!init.bubbles;
    this.cancelable = !!init.cancelable;
    this.composed = !!init.composed;
    this.target = null;
    this.currentTarget = null;
    this.eventPhase = 0;
    this.defaultPrevented = false;
    this.isTrusted = false;
    this.timeStamp = NX.now();
    this._stop = false;
    this._stopNow = false;
    this._path = [];
  }
  get srcElement() { return this.target; }
  get returnValue() { return !this.defaultPrevented; }
  set returnValue(v) { if (!v) this.preventDefault(); }
  get cancelBubble() { return this._stop; }
  set cancelBubble(v) { if (v) this._stop = true; }
  preventDefault() { if (this.cancelable && !this._passive) this.defaultPrevented = true; }
  stopPropagation() { this._stop = true; }
  stopImmediatePropagation() { this._stop = this._stopNow = true; }
  composedPath() { return this._path.slice(); }
  initEvent(type, bubbles, cancelable) { this.type = String(type); this.bubbles = !!bubbles; this.cancelable = !!cancelable; }
}
Event.NONE = 0; Event.CAPTURING_PHASE = 1; Event.AT_TARGET = 2; Event.BUBBLING_PHASE = 3;

class CustomEvent extends Event {
  constructor(type, init) { super(type, init); this.detail = init && init.detail !== undefined ? init.detail : null; }
  initCustomEvent(type, b, c, detail) { this.initEvent(type, b, c); this.detail = detail; }
}
class UIEvent extends Event {
  constructor(type, init) { super(type, init); init = init || {}; this.view = init.view || null; this.detail = init.detail || 0; }
}
const MODS = ['ctrlKey', 'shiftKey', 'altKey', 'metaKey'];
class MouseEvent extends UIEvent {
  constructor(type, init) {
    super(type, init);
    init = init || {};
    for (const k of ['screenX', 'screenY', 'clientX', 'clientY', 'button', 'buttons', 'movementX', 'movementY']) this[k] = init[k] || 0;
    for (const k of MODS) this[k] = !!init[k];
    this.relatedTarget = init.relatedTarget || null;
  }
  get pageX() { return this.clientX; }
  get pageY() { return this.clientY; }
  get offsetX() { return 0; }
  get offsetY() { return 0; }
  get x() { return this.clientX; }
  get y() { return this.clientY; }
  getModifierState(k) { return !!this[k.toLowerCase() + 'Key']; }
}
class PointerEvent extends MouseEvent {
  constructor(type, init) { super(type, init); init = init || {}; this.pointerId = init.pointerId || 1; this.pointerType = init.pointerType || 'mouse'; this.isPrimary = true; this.width = 1; this.height = 1; this.pressure = 0; }
}
class WheelEvent extends MouseEvent {
  constructor(type, init) { super(type, init); init = init || {}; this.deltaX = init.deltaX || 0; this.deltaY = init.deltaY || 0; this.deltaZ = 0; this.deltaMode = 0; }
}
const KEYCODES = { Enter: 13, Tab: 9, Escape: 27, Backspace: 8, ' ': 32, ArrowLeft: 37, ArrowUp: 38, ArrowRight: 39, ArrowDown: 40, Delete: 46, Shift: 16, Control: 17, Alt: 18, Home: 36, End: 35, PageUp: 33, PageDown: 34 };
class KeyboardEvent extends UIEvent {
  constructor(type, init) {
    super(type, init);
    init = init || {};
    this.key = init.key || '';
    this.code = init.code || '';
    this.location = init.location || 0;
    this.repeat = !!init.repeat;
    this.isComposing = !!init.isComposing;
    for (const k of MODS) this[k] = !!init[k];
    const kc = init.keyCode || KEYCODES[this.key] || (this.key.length === 1 ? this.key.toUpperCase().charCodeAt(0) : 0);
    this.keyCode = kc;
    this.which = init.which || kc;
    this.charCode = type === 'keypress' && this.key.length === 1 ? this.key.charCodeAt(0) : 0;
  }
  getModifierState(k) { return !!this[k.toLowerCase() + 'Key']; }
}
class InputEvent extends UIEvent {
  constructor(type, init) { super(type, init); init = init || {}; this.data = init.data === undefined ? null : init.data; this.inputType = init.inputType || ''; this.isComposing = false; }
}
class FocusEvent extends UIEvent {
  constructor(type, init) { super(type, init); this.relatedTarget = (init && init.relatedTarget) || null; }
}
class SubmitEvent extends Event {
  constructor(type, init) { super(type, init); this.submitter = (init && init.submitter) || null; }
}
class ErrorEvent extends Event {
  constructor(type, init) { super(type, init); init = init || {}; this.message = init.message || ''; this.filename = init.filename || ''; this.lineno = init.lineno || 0; this.colno = init.colno || 0; this.error = init.error; }
}
class ProgressEvent extends Event {
  constructor(type, init) { super(type, init); init = init || {}; this.lengthComputable = !!init.lengthComputable; this.loaded = init.loaded || 0; this.total = init.total || 0; }
}
class MessageEvent extends Event {
  constructor(type, init) { super(type, init); init = init || {}; this.data = init.data; this.origin = init.origin || ''; this.lastEventId = ''; this.source = init.source || null; this.ports = []; }
}
class PopStateEvent extends Event {
  constructor(type, init) { super(type, init); this.state = init && init.state !== undefined ? init.state : null; }
}
class HashChangeEvent extends Event {
  constructor(type, init) { super(type, init); init = init || {}; this.oldURL = init.oldURL || ''; this.newURL = init.newURL || ''; }
}
class PromiseRejectionEvent extends Event {
  constructor(type, init) { super(type, init); init = init || {}; this.promise = init.promise; this.reason = init.reason; }
}

function parentOf(n) {
  if (n.nodeType === undefined) return null;   // the window
  if (n.parentNode) return n.parentNode;
  if (n.nodeType === 9) return NX.win && n === NX.doc ? NX.win : null;
  return null;
}

class EventTarget {
  addEventListener(type, fn, opts) {
    if (!fn) return;
    const capture = typeof opts === 'boolean' ? opts : !!(opts && opts.capture);
    const once = !!(opts && typeof opts === 'object' && opts.once);
    const passive = !!(opts && typeof opts === 'object' && opts.passive);
    const signal = opts && typeof opts === 'object' ? opts.signal : null;
    if (signal && signal.aborted) return;
    const ls = this._ls || (this._ls = Object.create(null));
    const list = ls[type] || (ls[type] = []);
    if (list.some(l => l.fn === fn && l.capture === capture)) return;
    const entry = { fn, capture, once, passive, removed: false };
    list.push(entry);
    if (signal) signal.addEventListener('abort', () => this.removeEventListener(type, fn, { capture }));
  }
  removeEventListener(type, fn, opts) {
    const capture = typeof opts === 'boolean' ? opts : !!(opts && opts.capture);
    const list = this._ls && this._ls[type];
    if (!list) return;
    const i = list.findIndex(l => l.fn === fn && l.capture === capture);
    if (i >= 0) { list[i].removed = true; list.splice(i, 1); }
  }
  dispatchEvent(ev) {
    if (!(ev instanceof Event)) throw new TypeError("Failed to execute 'dispatchEvent' on 'EventTarget': parameter 1 is not of type 'Event'.");
    return dispatch(this, ev);
  }
}

function invoke(node, ev, capturePhase) {
  const list = node._ls && node._ls[ev.type];
  ev.currentTarget = node;
  if (list) {
    for (const l of list.slice()) {
      if (l.removed) continue;
      if (ev.eventPhase !== 2 && l.capture !== capturePhase) continue;
      if (ev.eventPhase === 2 && l.capture !== capturePhase) continue;
      if (l.once) node.removeEventListener(ev.type, l.fn, { capture: l.capture });
      ev._passive = l.passive;
      try {
        if (typeof l.fn === 'function') l.fn.call(node, ev);
        else if (l.fn && typeof l.fn.handleEvent === 'function') l.fn.handleEvent(ev);
      } catch (e) { NX.reportError(e); }
      ev._passive = false;
      if (ev._stopNow) return;
    }
  }
  // The on<type> handler runs with the bubbling listeners.
  if (!capturePhase) {
    const h = handlerOf(node, ev.type);
    if (h) {
      let r;
      try { r = h.call(node, ev); } catch (e) { NX.reportError(e); }
      if (r === false && ev.type !== 'mouseover' && ev.type !== 'error') ev.preventDefault();
      else if (ev.type === 'beforeunload' && typeof r === 'string') ev.preventDefault();
    }
  }
}

function dispatch(target, ev) {
  ev.target = target;
  const path = [];
  for (let n = target; n; n = parentOf(n)) path.push(n);
  ev._path = path;
  // Capturing, from the window down.
  for (let i = path.length - 1; i > 0 && !ev._stop; i--) { ev.eventPhase = 1; invoke(path[i], ev, true); }
  if (!ev._stop) {
    ev.eventPhase = 2;
    invoke(target, ev, true);
    if (!ev._stopNow) invoke(target, ev, false);
  }
  if (ev.bubbles) for (let i = 1; i < path.length && !ev._stop; i++) { ev.eventPhase = 3; invoke(path[i], ev, false); }
  ev.eventPhase = 0;
  ev.currentTarget = null;
  return !ev.defaultPrevented;
}

// on<type> handlers: a property set by script, or the attribute's code.
function handlerOf(node, type) {
  const own = node._handlers && node._handlers[type];
  if (own !== undefined) return own;
  if (node.nodeType === 1 && node._attrs.length) {
    const code = node.getAttribute('on' + type);
    if (code !== null) {
      try {
        const fn = NX.compileHandler(code, node, type);
        (node._handlers || (node._handlers = Object.create(null)))[type] = fn;
        return fn;
      } catch (e) { NX.reportError(e); }
    }
  }
  return null;
}
const HANDLER_EVENTS = ('abort blur cancel change click close contextmenu dblclick drag dragend dragenter dragleave dragover dragstart drop ' +
  'error focus focusin focusout input invalid keydown keypress keyup load loadend loadstart mousedown mouseenter mouseleave mousemove ' +
  'mouseout mouseover mouseup pointerdown pointerup pointermove pointerover pointerout pointerenter pointerleave pointercancel paste copy cut ' +
  'reset resize scroll scrollend select submit toggle touchstart touchend touchmove touchcancel wheel animationend transitionend ' +
  'beforeinput beforeunload hashchange message popstate storage unload pagehide pageshow online offline unhandledrejection readystatechange').split(' ');
function defineHandlers(proto) {
  for (const t of HANDLER_EVENTS) {
    Object.defineProperty(proto, 'on' + t, {
      configurable: true,
      get() { return handlerOf(this, t); },
      set(fn) { (this._handlers || (this._handlers = Object.create(null)))[t] = typeof fn === 'function' ? fn : null; },
    });
  }
}

// ─── Nodes ──────────────────────────────────────────────────────────────────

class NodeList extends Array {
  item(i) { return this[i] === undefined ? null : this[i]; }
  static get [Symbol.species]() { return Array; }
}
class HTMLCollection extends Array {
  item(i) { return this[i] === undefined ? null : this[i]; }
  namedItem(name) { return this.find(e => e.id === name || e.getAttribute('name') === name) || null; }
  static get [Symbol.species]() { return Array; }
}
function collection(arr) {
  const c = new HTMLCollection();
  for (const e of arr) c.push(e);
  // Named access, as in document.forms.login: by id, then by name.
  for (const e of arr) {
    for (const k of [e.getAttribute('id'), e.getAttribute('name')]) {
      if (k && !/^\d+$/.test(k) && !(k in c)) Object.defineProperty(c, k, { value: e, configurable: true });
    }
  }
  return c;
}

let mutationDepth = 0;
function mutated(rec) { if (NX.observers.length) NX.queueMutation(rec); }

class Node extends EventTarget {
  constructor(type, doc) {
    super();
    this.nodeType = type;
    this.ownerDocument = doc || null;
    this.parentNode = null;
    this.childNodes = new NodeList();
    this._idx = 0;
  }
  get parentElement() { const p = this.parentNode; return p && p.nodeType === 1 ? p : null; }
  get firstChild() { return this.childNodes[0] || null; }
  get lastChild() { return this.childNodes[this.childNodes.length - 1] || null; }
  get nextSibling() { const p = this.parentNode; return p ? p.childNodes[this._idx + 1] || null : null; }
  get previousSibling() { const p = this.parentNode; return p ? p.childNodes[this._idx - 1] || null : null; }
  get isConnected() { let n = this; while (n.parentNode) n = n.parentNode; return n.nodeType === 9; }
  get baseURI() { return NX.baseURL(); }
  hasChildNodes() { return this.childNodes.length > 0; }
  getRootNode() { let n = this; while (n.parentNode) n = n.parentNode; return n; }
  contains(o) { for (let n = o; n; n = n.parentNode) if (n === this) return true; return false; }
  get nodeValue() { return this.nodeType === 3 || this.nodeType === 8 ? this.data : null; }
  set nodeValue(v) { if (this.nodeType === 3 || this.nodeType === 8) this.data = v; }
  get textContent() {
    if (this.nodeType === 3 || this.nodeType === 8) return this.data;
    if (this.nodeType === 9 || this.nodeType === 10) return null;
    let s = '';
    const walk = n => { for (const c of n.childNodes) { if (c.nodeType === 3) s += c.data; else if (c.nodeType === 1 || c.nodeType === 11) walk(c); } };
    walk(this);
    return s;
  }
  set textContent(v) {
    if (this.nodeType === 3 || this.nodeType === 8) { this.data = v; return; }
    this.replaceChildren();
    v = v === null || v === undefined ? '' : String(v);
    if (v !== '') this.appendChild(this._doc().createTextNode(v));
  }
  _doc() { return this.nodeType === 9 ? this : this.ownerDocument; }
  _checkChild(c) {
    if (!(c instanceof Node)) throw new TypeError("Failed to execute 'appendChild' on 'Node': parameter 1 is not of type 'Node'.");
    if (c.contains(this)) throw new NX.DOMException('The new child element contains the parent.', 'HierarchyRequestError');
  }
  appendChild(c) { return this.insertBefore(c, null); }
  insertBefore(c, ref) {
    this._checkChild(c);
    if (ref && ref.parentNode !== this) throw new NX.DOMException("Failed to execute 'insertBefore' on 'Node': The node before which the new node is to be inserted is not a child of this node.", 'NotFoundError');
    if (c === ref) return c;
    if (c.nodeType === 11) {
      const kids = c.childNodes.slice();
      for (const k of kids) this.insertBefore(k, ref);
      return c;
    }
    if (c.parentNode) c.parentNode._remove(c);
    const kids = this.childNodes;
    const at = ref ? ref._idx : kids.length;
    kids.splice(at, 0, c);
    for (let i = at; i < kids.length; i++) kids[i]._idx = i;
    c.parentNode = this;
    adopt(c, this._doc());
    mutated({ type: 'childList', target: this, addedNodes: [c], removedNodes: [], previousSibling: kids[at - 1] || null, nextSibling: kids[at + 1] || null });
    if (this.isConnected) NX.inserted(c);
    return c;
  }
  _remove(c) {
    const kids = this.childNodes, at = c._idx;
    kids.splice(at, 1);
    for (let i = at; i < kids.length; i++) kids[i]._idx = i;
    c.parentNode = null;
    mutated({ type: 'childList', target: this, addedNodes: [], removedNodes: [c], previousSibling: kids[at - 1] || null, nextSibling: kids[at] || null });
    NX.removed(c);
  }
  removeChild(c) {
    if (!c || c.parentNode !== this) throw new NX.DOMException("Failed to execute 'removeChild' on 'Node': The node to be removed is not a child of this node.", 'NotFoundError');
    this._remove(c);
    return c;
  }
  replaceChild(n, old) {
    if (!old || old.parentNode !== this) throw new NX.DOMException("Failed to execute 'replaceChild' on 'Node': The node to be replaced is not a child of this node.", 'NotFoundError');
    const next = old.nextSibling;
    this._remove(old);
    this.insertBefore(n, next === n ? n.nextSibling : next);
    return old;
  }
  cloneNode(deep) {
    let c;
    const d = this._doc();
    switch (this.nodeType) {
      case 1: c = d.createElementNS(this.namespaceURI, this._qname || this.localName); for (const a of this._attrs) c._attrs.push(new Attr(a.name, a.value, c)); c._copyState(this); break;
      case 3: c = d.createTextNode(this.data); break;
      case 8: c = d.createComment(this.data); break;
      case 11: c = d.createDocumentFragment(); break;
      case 10: c = new DocumentType(this.name, d); break;
      case 9: c = NX.newDocument(); break;
      default: return null;
    }
    if (deep || this.nodeType === 9) for (const k of this.childNodes) c.appendChild(k.cloneNode(true));
    return c;
  }
  isEqualNode(o) {
    if (!o || o.nodeType !== this.nodeType) return false;
    if (this.nodeType === 3 || this.nodeType === 8) return this.data === o.data;
    if (this.nodeType === 1) {
      if (this.localName !== o.localName || this._attrs.length !== o._attrs.length) return false;
      for (const a of this._attrs) if (o.getAttribute(a.name) !== a.value) return false;
    }
    if (this.childNodes.length !== o.childNodes.length) return false;
    return this.childNodes.every((c, i) => c.isEqualNode(o.childNodes[i]));
  }
  isSameNode(o) { return this === o; }
  compareDocumentPosition(o) {
    if (o === this) return 0;
    const chain = n => { const a = []; for (; n; n = n.parentNode) a.unshift(n); return a; };
    const a = chain(this), b = chain(o);
    if (a[0] !== b[0]) return 1 | 32 | (a[0] < b[0] ? 4 : 2);
    let i = 0;
    while (a[i] === b[i]) i++;
    if (i === a.length) return 16 | 4;   // o is inside this
    if (i === b.length) return 8 | 2;    // this is inside o
    return a[i]._idx < b[i]._idx ? 4 : 2;
  }
  normalize() {
    for (let i = 0; i < this.childNodes.length; i++) {
      const c = this.childNodes[i];
      if (c.nodeType === 3) {
        while (c.nextSibling && c.nextSibling.nodeType === 3) { c.data += c.nextSibling.data; this._remove(c.nextSibling); }
        if (c.data === '') { this._remove(c); i--; }
      } else if (c.nodeType === 1) c.normalize();
    }
  }
  lookupNamespaceURI() { return null; }
  // ParentNode
  get children() { return collection(this.childNodes.filter(c => c.nodeType === 1)); }
  get childElementCount() { let n = 0; for (const c of this.childNodes) if (c.nodeType === 1) n++; return n; }
  get firstElementChild() { for (const c of this.childNodes) if (c.nodeType === 1) return c; return null; }
  get lastElementChild() { for (let i = this.childNodes.length - 1; i >= 0; i--) if (this.childNodes[i].nodeType === 1) return this.childNodes[i]; return null; }
  _nodes(args) { const d = this._doc(); return args.map(a => (a instanceof Node ? a : d.createTextNode(String(a)))); }
  append(...args) { for (const n of this._nodes(args)) this.appendChild(n); }
  prepend(...args) { const first = this.firstChild; for (const n of this._nodes(args)) this.insertBefore(n, first); }
  replaceChildren(...args) { while (this.childNodes.length) this._remove(this.childNodes[this.childNodes.length - 1]); this.append(...args); }
  querySelector(sel) { return NX.select(this, sel, true); }
  querySelectorAll(sel) { const r = new NodeList(); for (const e of NX.select(this, sel, false)) r.push(e); return r; }
  getElementsByTagName(tag) {
    tag = String(tag);
    const all = tag === '*';
    const low = tag.toLowerCase();
    return collection(descendants(this).filter(e => all || e.localName === low || e._qname === tag));
  }
  getElementsByClassName(names) {
    const want = String(names).trim().split(/\s+/).filter(Boolean);
    return collection(descendants(this).filter(e => { const cl = e.classList; return want.length && want.every(w => cl.contains(w)); }));
  }
}
Node.ELEMENT_NODE = 1; Node.ATTRIBUTE_NODE = 2; Node.TEXT_NODE = 3; Node.CDATA_SECTION_NODE = 4; Node.PROCESSING_INSTRUCTION_NODE = 7;
Node.COMMENT_NODE = 8; Node.DOCUMENT_NODE = 9; Node.DOCUMENT_TYPE_NODE = 10; Node.DOCUMENT_FRAGMENT_NODE = 11;
Node.DOCUMENT_POSITION_DISCONNECTED = 1; Node.DOCUMENT_POSITION_PRECEDING = 2; Node.DOCUMENT_POSITION_FOLLOWING = 4;
Node.DOCUMENT_POSITION_CONTAINS = 8; Node.DOCUMENT_POSITION_CONTAINED_BY = 16;
for (const k of Object.keys(Node)) Node.prototype[k] = Node[k];

function adopt(n, d) {
  if (n.ownerDocument === d) return;
  n.ownerDocument = d;
  for (const c of n.childNodes) adopt(c, d);
}

// Elements under n, in document order.
function descendants(n, out) {
  out = out || [];
  for (const c of n.childNodes) if (c.nodeType === 1) { out.push(c); if (c.childNodes.length) descendants(c, out); }
  return out;
}
NX.descendants = descendants;

// ChildNode
const ChildNode = {
  before(...args) { const p = this.parentNode; if (!p) return; for (const n of this._nodes(args)) p.insertBefore(n, this); },
  after(...args) { const p = this.parentNode; if (!p) return; let ref = this.nextSibling; for (const n of this._nodes(args)) p.insertBefore(n, ref); },
  replaceWith(...args) { const p = this.parentNode; if (!p) return; const ref = this.nextSibling; p._remove(this); for (const n of this._nodes(args)) p.insertBefore(n, ref); },
  remove() { if (this.parentNode) this.parentNode._remove(this); },
};

class CharacterData extends Node {
  constructor(type, data, doc) { super(type, doc); this._data = String(data); }
  get data() { return this._data; }
  set data(v) {
    const old = this._data;
    this._data = v === null ? '' : String(v);
    mutated({ type: 'characterData', target: this, oldValue: old });
  }
  get length() { return this._data.length; }
  get nodeName() { return this.nodeType === 3 ? '#text' : '#comment'; }
  get previousElementSibling() { for (let n = this.previousSibling; n; n = n.previousSibling) if (n.nodeType === 1) return n; return null; }
  get nextElementSibling() { for (let n = this.nextSibling; n; n = n.nextSibling) if (n.nodeType === 1) return n; return null; }
  appendData(s) { this.data = this._data + s; }
  substringData(o, n) { return this._data.substr(o, n); }
  insertData(o, s) { this.data = this._data.slice(0, o) + s + this._data.slice(o); }
  deleteData(o, n) { this.data = this._data.slice(0, o) + this._data.slice(o + n); }
  replaceData(o, n, s) { this.data = this._data.slice(0, o) + s + this._data.slice(o + n); }
}
Object.assign(CharacterData.prototype, ChildNode);
class Text extends CharacterData {
  constructor(data, doc) { super(3, data === undefined ? '' : data, doc || NX.doc); }
  get wholeText() { return this.data; }
  splitText(o) {
    const rest = this.ownerDocument.createTextNode(this._data.slice(o));
    this.data = this._data.slice(0, o);
    if (this.parentNode) this.parentNode.insertBefore(rest, this.nextSibling);
    return rest;
  }
}
class Comment extends CharacterData {
  constructor(data, doc) { super(8, data === undefined ? '' : data, doc || NX.doc); }
}
class DocumentType extends Node {
  constructor(name, doc) { super(10, doc); this.name = name; this.publicId = ''; this.systemId = ''; }
  get nodeName() { return this.name; }
}
Object.assign(DocumentType.prototype, ChildNode);
class DocumentFragment extends Node {
  constructor(doc) { super(11, doc || NX.doc); }
  get nodeName() { return '#document-fragment'; }
  getElementById(id) { return descendants(this).find(e => e.id === id) || null; }
}

class Attr {
  constructor(name, value, owner) { this.name = name; this._value = value; this.ownerElement = owner || null; this.namespaceURI = null; this.prefix = null; this.specified = true; }
  get localName() { return this.name; }
  get nodeName() { return this.name; }
  get nodeType() { return 2; }
  get value() { return this._value; }
  set value(v) { if (this.ownerElement) this.ownerElement.setAttribute(this.name, v); else this._value = String(v); }
  get nodeValue() { return this._value; }
  get textContent() { return this._value; }
}

class DOMTokenList {
  constructor(el, attr) { this._el = el; this._attr = attr; }
  _get() { const v = this._el.getAttribute(this._attr); return v ? v.trim().split(/\s+/).filter(Boolean) : []; }
  _set(list) { this._el.setAttribute(this._attr, list.join(' ')); }
  _check(t) {
    t = String(t);
    if (t === '') throw new NX.DOMException("Failed to execute on 'DOMTokenList': The token provided must not be empty.", 'SyntaxError');
    if (/\s/.test(t)) throw new NX.DOMException("Failed to execute on 'DOMTokenList': The token provided ('" + t + "') contains HTML space characters, which are not valid in tokens.", 'InvalidCharacterError');
    return t;
  }
  get length() { return this._get().length; }
  get value() { return this._el.getAttribute(this._attr) || ''; }
  set value(v) { this._el.setAttribute(this._attr, v); }
  item(i) { const l = this._get(); return l[i] === undefined ? null : l[i]; }
  contains(t) { return this._get().includes(String(t)); }
  add(...ts) { const l = this._get(); for (let t of ts) { t = this._check(t); if (!l.includes(t)) l.push(t); } this._set(l); }
  remove(...ts) { ts = ts.map(t => this._check(t)); const l = this._get().filter(x => !ts.includes(x)); if (this._el.hasAttribute(this._attr)) this._set(l); }
  toggle(t, force) {
    t = this._check(t);
    const has = this.contains(t);
    if (has && force !== true) { this.remove(t); return false; }
    if (!has && force !== false) { this.add(t); return true; }
    return has;
  }
  replace(a, b) { const l = this._get(); const i = l.indexOf(a); if (i < 0) return false; l[i] = b; this._set(l.filter((x, j) => l.indexOf(x) === j)); return true; }
  supports() { return true; }
  forEach(fn, self) { this._get().forEach((t, i) => fn.call(self, t, i, this)); }
  entries() { return this._get().entries(); }
  keys() { return this._get().keys(); }
  values() { return this._get().values(); }
  [Symbol.iterator]() { return this._get()[Symbol.iterator](); }
  toString() { return this.value; }
}

// ─── Inline style ───────────────────────────────────────────────────────────

const camelToDash = s => (s.startsWith('webkit') || s.startsWith('moz') ? '-' : '') + s.replace(/[A-Z]/g, c => '-' + c.toLowerCase());
function parseDecls(text) {
  const out = new Map();
  for (const part of String(text || '').split(/;(?![^(]*\))/)) {
    const c = part.indexOf(':');
    if (c < 0) continue;
    const name = part.slice(0, c).trim().toLowerCase();
    let value = part.slice(c + 1).trim();
    let important = false;
    if (/!\s*important$/i.test(value)) { important = true; value = value.replace(/\s*!\s*important$/i, ''); }
    if (name) out.set(name, { value, important });
  }
  return out;
}
NX.parseDecls = parseDecls;
function styleText(map) { return Array.from(map, ([k, v]) => k + ': ' + v.value + (v.important ? ' !important' : '') + ';').join(' '); }

function makeStyle(el) {
  const target = {
    get cssText() { return el.getAttribute('style') || ''; },
    set cssText(v) { el.setAttribute('style', String(v)); },
    get length() { return parseDecls(el.getAttribute('style')).size; },
    item(i) { return Array.from(parseDecls(el.getAttribute('style')).keys())[i] || ''; },
    getPropertyValue(name) { const d = parseDecls(el.getAttribute('style')).get(String(name).toLowerCase()); return d ? d.value : ''; },
    getPropertyPriority(name) { const d = parseDecls(el.getAttribute('style')).get(String(name).toLowerCase()); return d && d.important ? 'important' : ''; },
    setProperty(name, value, prio) {
      const m = parseDecls(el.getAttribute('style'));
      name = String(name).toLowerCase();
      if (value === null || value === undefined || value === '') m.delete(name);
      else m.set(name, { value: String(value), important: prio === 'important' });
      el.setAttribute('style', styleText(m));
    },
    removeProperty(name) {
      const m = parseDecls(el.getAttribute('style'));
      name = String(name).toLowerCase();
      const old = m.get(name);
      m.delete(name);
      if (old) el.setAttribute('style', styleText(m));
      return old ? old.value : '';
    },
  };
  return new Proxy(target, {
    get(t, k) {
      if (typeof k !== 'string' || k in t) return t[k];
      if (k === 'cssFloat') k = 'float';
      return /^[a-z]/i.test(k) ? t.getPropertyValue(camelToDash(k)) : undefined;
    },
    set(t, k, v) {
      if (typeof k !== 'string') return true;
      if (k === 'cssText') { t.cssText = v; return true; }
      if (k === 'cssFloat') k = 'float';
      t.setProperty(k.startsWith('--') ? k : camelToDash(k), v);
      return true;
    },
    has(t, k) { return true; },
  });
}

function makeDataset(el) {
  const toAttr = k => 'data-' + k.replace(/[A-Z]/g, c => '-' + c.toLowerCase());
  return new Proxy({}, {
    get(t, k) { if (typeof k !== 'string') return undefined; const v = el.getAttribute(toAttr(k)); return v === null ? undefined : v; },
    set(t, k, v) { el.setAttribute(toAttr(String(k)), String(v)); return true; },
    deleteProperty(t, k) { el.removeAttribute(toAttr(String(k))); return true; },
    has(t, k) { return el.hasAttribute(toAttr(String(k))); },
    ownKeys() { return el._attrs.filter(a => a.name.startsWith('data-')).map(a => a.name.slice(5).replace(/-([a-z])/g, (m, c) => c.toUpperCase())); },
    getOwnPropertyDescriptor(t, k) { const v = el.getAttribute(toAttr(String(k))); return v === null ? undefined : { value: v, enumerable: true, configurable: true, writable: true }; },
  });
}

// ─── Elements ───────────────────────────────────────────────────────────────

const HTML_NS = 'http://www.w3.org/1999/xhtml', SVG_NS = 'http://www.w3.org/2000/svg';
const VOID = new Set('area base br col embed hr img input link meta param source track wbr'.split(' '));
NX.VOID = VOID;

class Element extends Node {
  constructor(name, doc, ns) {
    super(1, doc || NX.doc);
    this.namespaceURI = ns === undefined ? HTML_NS : ns;
    this._qname = name;
    this.localName = this.namespaceURI === HTML_NS ? name.toLowerCase() : name;
    this._attrs = [];
  }
  get tagName() { return this.namespaceURI === HTML_NS ? this.localName.toUpperCase() : this._qname; }
  get nodeName() { return this.tagName; }
  get prefix() { return null; }
  get attributes() {
    const a = this._attrs.slice();
    a.getNamedItem = n => this.getAttributeNode(n);
    a.item = i => a[i] || null;
    a.removeNamedItem = n => { const x = this.getAttributeNode(n); this.removeAttribute(n); return x; };
    a.setNamedItem = x => this.setAttribute(x.name, x.value);
    for (const x of this._attrs) if (!(x.name in a)) a[x.name] = x;
    return a;
  }
  _name(n) { n = String(n); return this.namespaceURI === HTML_NS ? n.toLowerCase() : n; }
  getAttribute(n) { n = this._name(n); for (const a of this._attrs) if (a.name === n) return a._value; return null; }
  getAttributeNode(n) { n = this._name(n); return this._attrs.find(a => a.name === n) || null; }
  getAttributeNS(ns, n) { return this.getAttribute(n); }
  hasAttribute(n) { n = this._name(n); return this._attrs.some(a => a.name === n); }
  hasAttributeNS(ns, n) { return this.hasAttribute(n); }
  hasAttributes() { return this._attrs.length > 0; }
  getAttributeNames() { return this._attrs.map(a => a.name); }
  setAttribute(n, v) {
    n = this._name(n);
    if (!/^[^\s"'>/=\u0000]+$/.test(n)) throw new NX.DOMException("Failed to execute 'setAttribute' on 'Element': '" + n + "' is not a valid attribute name.", 'InvalidCharacterError');
    v = String(v);
    const a = this._attrs.find(x => x.name === n);
    const old = a ? a._value : null;
    if (a) a._value = v; else this._attrs.push(new Attr(n, v, this));
    this._attrChanged(n, old, v);
  }
  setAttributeNS(ns, n, v) { this.setAttribute(n.replace(/^[^:]*:/, ''), v); }
  setAttributeNode(x) { this.setAttribute(x.name, x.value); return null; }
  removeAttribute(n) {
    n = this._name(n);
    const i = this._attrs.findIndex(x => x.name === n);
    if (i < 0) return;
    const old = this._attrs[i]._value;
    this._attrs.splice(i, 1);
    this._attrChanged(n, old, null);
  }
  removeAttributeNS(ns, n) { this.removeAttribute(n); }
  toggleAttribute(n, force) {
    const has = this.hasAttribute(n);
    if (has && force !== true) { this.removeAttribute(n); return false; }
    if (!has && force !== false) { this.setAttribute(n, ''); return true; }
    return has;
  }
  _attrChanged(n, old, v) {
    if (n.startsWith('on') && this._handlers) delete this._handlers[n.slice(2)];
    if (n === 'id' && this.isConnected) NX.idsChanged();
    mutated({ type: 'attributes', target: this, attributeName: n, oldValue: old });
    NX.attributeChanged(this, n, old, v);
  }
  _copyState(src) {
    for (const k of ['_value', '_checked', '_selected', '_dirtyChecked']) if (src[k] !== undefined) this[k] = src[k];
  }
  get id() { return this.getAttribute('id') || ''; }
  set id(v) { this.setAttribute('id', v); }
  get className() { return this.getAttribute('class') || ''; }
  set className(v) { this.setAttribute('class', v); }
  get classList() { return this._cl || (this._cl = new DOMTokenList(this, 'class')); }
  set classList(v) { this.setAttribute('class', v); }
  get slot() { return this.getAttribute('slot') || ''; }
  get previousElementSibling() { for (let n = this.previousSibling; n; n = n.previousSibling) if (n.nodeType === 1) return n; return null; }
  get nextElementSibling() { for (let n = this.nextSibling; n; n = n.nextSibling) if (n.nodeType === 1) return n; return null; }
  get innerHTML() { return NX.serializeChildren(this); }
  set innerHTML(html) {
    const frag = NX.parseFragment(String(html === null ? '' : html), this);
    this.replaceChildren();
    const target = this.localName === 'template' ? this.content : this;
    target.appendChild(frag);
  }
  get outerHTML() { return NX.serialize(this); }
  set outerHTML(html) {
    const p = this.parentNode;
    if (!p) return;
    const frag = NX.parseFragment(String(html), p.nodeType === 1 ? p : this._doc().body);
    p.replaceChild(frag, this);
  }
  insertAdjacentHTML(pos, html) {
    pos = String(pos).toLowerCase();
    const ctx = pos === 'beforebegin' || pos === 'afterend' ? this.parentNode : this;
    const frag = NX.parseFragment(String(html), ctx && ctx.nodeType === 1 ? ctx : this);
    this._insertAdjacent(pos, frag);
  }
  insertAdjacentElement(pos, el) { this._insertAdjacent(String(pos).toLowerCase(), el); return el; }
  insertAdjacentText(pos, t) { this._insertAdjacent(String(pos).toLowerCase(), this._doc().createTextNode(t)); }
  _insertAdjacent(pos, n) {
    if (pos === 'beforebegin') { if (this.parentNode) this.parentNode.insertBefore(n, this); }
    else if (pos === 'afterbegin') this.insertBefore(n, this.firstChild);
    else if (pos === 'beforeend') this.appendChild(n);
    else if (pos === 'afterend') { if (this.parentNode) this.parentNode.insertBefore(n, this.nextSibling); }
    else throw new NX.DOMException("Failed to execute 'insertAdjacent' on 'Element': The value provided ('" + pos + "') is not one of 'beforeBegin', 'afterBegin', 'beforeEnd', or 'afterEnd'.", 'SyntaxError');
  }
  matches(sel) { return NX.matches(this, sel); }
  webkitMatchesSelector(sel) { return this.matches(sel); }
  closest(sel) { for (let n = this; n && n.nodeType === 1; n = n.parentNode) if (NX.matches(n, sel)) return n; return null; }
  getBoundingClientRect() { return NX.rect(this); }
  getClientRects() { const r = NX.rect(this); return r.width ? [r] : []; }
  scrollIntoView() {}
  scrollIntoViewIfNeeded() {}
  scrollTo() {}
  scrollBy() {}
  scroll() {}
  get scrollTop() { return 0; }
  set scrollTop(v) {}
  get scrollLeft() { return 0; }
  set scrollLeft(v) {}
  get scrollWidth() { return NX.rect(this).width; }
  get scrollHeight() { return NX.rect(this).height; }
  get clientWidth() { return NX.rect(this).width; }
  get clientHeight() { return NX.rect(this).height; }
  get clientTop() { return 0; }
  get clientLeft() { return 0; }
  attachShadow(opts) {
    const root = this._doc().createDocumentFragment();
    root.host = this;
    root.mode = (opts && opts.mode) || 'open';
    root.innerHTML = '';
    Object.defineProperty(root, 'innerHTML', { get: () => NX.serializeChildren(root), set: h => { root.replaceChildren(); root.appendChild(NX.parseFragment(String(h), this)); } });
    this._shadow = root;
    return root;
  }
  get shadowRoot() { return this._shadow && this._shadow.mode === 'open' ? this._shadow : null; }
  animate() { return { finished: Promise.resolve(), cancel() {}, play() {}, pause() {}, finish() {}, addEventListener() {}, onfinish: null }; }
  getAnimations() { return []; }
  requestPointerLock() {}
  setPointerCapture() {}
  releasePointerCapture() {}
  hasPointerCapture() { return false; }
  requestFullscreen() { return Promise.resolve(); }
}
Object.assign(Element.prototype, ChildNode);
defineHandlers(Element.prototype);

// The form-associated elements and what HTML says they do.
const FORM_CONTROLS = new Set(['button', 'fieldset', 'input', 'object', 'output', 'select', 'textarea']);
const LABELABLE = new Set(['button', 'input', 'meter', 'output', 'progress', 'select', 'textarea']);
const reflect = (proto, props, kind) => {
  for (const p of props) {
    const attr = p.toLowerCase();
    Object.defineProperty(proto, p, {
      configurable: true,
      get: kind === 'bool' ? function () { return this.hasAttribute(attr); }
        : kind === 'num' ? function () { const v = parseInt(this.getAttribute(attr), 10); return isNaN(v) ? (attr === 'maxlength' || attr === 'minlength' ? -1 : 0) : v; }
        : function () { return this.getAttribute(attr) || ''; },
      set: kind === 'bool' ? function (v) { this.toggleAttribute(attr, !!v); } : function (v) { this.setAttribute(attr, v); },
    });
  }
};

class HTMLElement extends Element {
  get title() { return this.getAttribute('title') || ''; }
  set title(v) { this.setAttribute('title', v); }
  get style() { return this._style || (this._style = makeStyle(this)); }
  set style(v) { this.setAttribute('style', v); }
  get dataset() { return this._ds || (this._ds = makeDataset(this)); }
  get innerText() { return NX.innerText(this); }
  set innerText(v) {
    this.replaceChildren();
    const parts = String(v).split('\n');
    parts.forEach((p, i) => { if (i) this.appendChild(this._doc().createElement('br')); if (p) this.appendChild(this._doc().createTextNode(p)); });
  }
  get outerText() { return this.innerText; }
  get offsetParent() { return NX.visible(this) ? this._doc().body : null; }
  get offsetWidth() { return NX.rect(this).width; }
  get offsetHeight() { return NX.rect(this).height; }
  get offsetTop() { return 0; }
  get offsetLeft() { return 0; }
  get tabIndex() {
    const v = parseInt(this.getAttribute('tabindex'), 10);
    if (!isNaN(v)) return v;
    return /^(a|button|input|select|textarea|iframe|summary)$/.test(this.localName) ? 0 : -1;
  }
  set tabIndex(v) { this.setAttribute('tabindex', v); }
  get isContentEditable() { for (let n = this; n && n.nodeType === 1; n = n.parentNode) { const v = n.getAttribute('contenteditable'); if (v !== null) return v !== 'false'; } return false; }
  get contentEditable() { const v = this.getAttribute('contenteditable'); return v === null ? 'inherit' : v === '' ? 'true' : v; }
  set contentEditable(v) { this.setAttribute('contenteditable', v); }
  focus() { NX.focus(this); }
  blur() { if (this._doc().activeElement === this) NX.focus(null); }
  click() {
    if (this._disabled()) return;
    NX.activate(this, new MouseEvent('click', { bubbles: true, cancelable: true, composed: true, view: NX.win, detail: 1 }));
  }
  _disabled() {
    if (!FORM_CONTROLS.has(this.localName) && this.localName !== 'option' && this.localName !== 'optgroup') return false;
    if (this.hasAttribute('disabled')) return true;
    if (this.localName === 'option') { const g = this.parentNode; return !!(g && g.localName === 'optgroup' && g.hasAttribute('disabled')); }
    for (let n = this.parentNode; n && n.nodeType === 1; n = n.parentNode) {
      if (n.localName === 'fieldset' && n.hasAttribute('disabled')) {
        const legend = n.firstElementChild && n.firstElementChild.localName === 'legend' ? n.firstElementChild : null;
        if (!legend || !legend.contains(this)) return true;
      }
    }
    return false;
  }
  // ── links ──
  get href() {
    const v = this.getAttribute('href');
    if (v === null) return '';
    const r = NX.resolveURL(v, NX.baseURL());
    return r === null ? v : r;
  }
  set href(v) { this.setAttribute('href', v); }
  _url() { try { return new NX.URL(this.href); } catch (e) { return null; } }
  get origin() { const u = this._url(); return u ? u.origin : ''; }
  get protocol() { const u = this._url(); return u ? u.protocol : ':'; }
  get host() { const u = this._url(); return u ? u.host : ''; }
  get hostname() { const u = this._url(); return u ? u.hostname : ''; }
  get port() { const u = this._url(); return u ? u.port : ''; }
  get pathname() { const u = this._url(); return u ? u.pathname : ''; }
  get search() { const u = this._url(); return u ? u.search : ''; }
  get hash() { const u = this._url(); return u ? u.hash : ''; }
  set hash(v) { const u = this._url(); if (u) { u.hash = v; this.href = u.href; } }
  set search(v) { const u = this._url(); if (u) { u.search = v; this.href = u.href; } }
  set pathname(v) { const u = this._url(); if (u) { u.pathname = v; this.href = u.href; } }
  get text() { return this.localName === 'option' ? this.textContent.replace(/\s+/g, ' ').trim() : this.textContent; }
  set text(v) { this.textContent = v; }
  // ── resources ──
  get src() { const v = this.getAttribute('src'); if (v === null) return ''; const r = NX.resolveURL(v, NX.baseURL()); return r === null ? v : r; }
  set src(v) { this.setAttribute('src', v); }
  get currentSrc() { return this.src; }
  get complete() { return true; }
  get naturalWidth() { return parseInt(this.getAttribute('width'), 10) || (this.src ? 1 : 0); }
  get naturalHeight() { return parseInt(this.getAttribute('height'), 10) || (this.src ? 1 : 0); }
  get width() { return parseInt(this.getAttribute('width'), 10) || 0; }
  set width(v) { this.setAttribute('width', v); }
  get height() { return parseInt(this.getAttribute('height'), 10) || 0; }
  set height(v) { this.setAttribute('height', v); }
  decode() { return Promise.resolve(); }
  get contentWindow() { return null; }
  get contentDocument() { return null; }
  get content() {
    if (this.localName !== 'template') return undefined;
    return this._content || (this._content = this._doc().createDocumentFragment());
  }
  // ── forms ──
  get form() {
    if (!FORM_CONTROLS.has(this.localName) && this.localName !== 'label' && this.localName !== 'option' && this.localName !== 'legend') return undefined;
    if (this.localName === 'label') { const c = this.control; return c ? c.form : null; }
    if (this.localName === 'option' || this.localName === 'legend') { const s = this.closest(this.localName === 'option' ? 'select' : 'fieldset'); return s ? s.form : null; }
    const id = this.getAttribute('form');
    if (id !== null) { const f = this._doc().getElementById(id); return f && f.localName === 'form' ? f : null; }
    for (let n = this.parentNode; n && n.nodeType === 1; n = n.parentNode) if (n.localName === 'form') return n;
    return null;
  }
  get type() {
    const t = (this.getAttribute('type') || '').toLowerCase();
    if (this.localName === 'input') return /^(hidden|text|search|tel|url|email|password|date|month|week|time|datetime-local|number|range|color|checkbox|radio|file|submit|image|reset|button)$/.test(t) ? t : 'text';
    if (this.localName === 'button') return t === 'reset' || t === 'button' ? t : 'submit';
    if (this.localName === 'select') return this.hasAttribute('multiple') ? 'select-multiple' : 'select-one';
    if (this.localName === 'textarea') return 'textarea';
    if (this.localName === 'fieldset') return 'fieldset';
    return t;
  }
  set type(v) { this.setAttribute('type', v); }
  get value() {
    switch (this.localName) {
      case 'input': {
        const t = this.type;
        if (t === 'checkbox' || t === 'radio') { const v = this.getAttribute('value'); return v === null ? 'on' : v; }
        if (t === 'file') return this._files && this._files.length ? 'C:\\fakepath\\' + this._files[0].name : '';
        if (this._value !== undefined) return this._value;
        let v = this.getAttribute('value') || '';
        if (t !== 'hidden' && t !== 'submit' && t !== 'reset' && t !== 'button' && t !== 'image') v = v.replace(/[\r\n]/g, '');
        if (t === 'color' && !v) v = '#000000';
        if (t === 'range' && !v) { const min = +(this.getAttribute('min') || 0), max = +(this.getAttribute('max') || 100); v = String(max < min ? min : min + (max - min) / 2); }
        return v;
      }
      case 'textarea': return this._value !== undefined ? this._value : this.textContent.replace(/^\n/, '');
      case 'select': { const o = this.selectedOptions[0]; return o ? o.value : ''; }
      case 'option': { const v = this.getAttribute('value'); return v === null ? this.text : v; }
      case 'button': case 'output': case 'data': case 'param': case 'li': case 'meter': case 'progress':
        if (this.localName === 'output') return this.textContent;
        if (this.localName === 'li' || this.localName === 'meter' || this.localName === 'progress') return +(this.getAttribute('value') || 0);
        return this.getAttribute('value') || '';
    }
    return undefined;
  }
  set value(v) {
    v = v === null || v === undefined ? '' : String(v);
    switch (this.localName) {
      case 'input': {
        const t = this.type;
        if (t === 'checkbox' || t === 'radio' || t === 'hidden' || t === 'submit' || t === 'reset' || t === 'button' || t === 'image') { this.setAttribute('value', v); return; }
        if (t === 'file') { if (v === '') this._files = []; return; }
        if (t === 'number' && v !== '' && isNaN(+v)) v = '';
        this._value = v.replace(/[\r\n]/g, '');
        return;
      }
      case 'textarea': this._value = v; return;
      case 'select': {
        this._materialize();
        let found = false;
        for (const o of this.options) { const on = !found && o.value === v; o._selected = on; if (on) found = true; }
        return;
      }
      case 'output': this.textContent = v; return;
      default: this.setAttribute('value', v);
    }
  }
  get defaultValue() { return this.localName === 'textarea' || this.localName === 'output' ? this.textContent : this.getAttribute('value') || ''; }
  set defaultValue(v) { if (this.localName === 'textarea') this.textContent = v; else this.setAttribute('value', v); }
  get valueAsNumber() { const v = this.value; return v === '' ? NaN : +v; }
  set valueAsNumber(n) { this.value = String(n); }
  get checked() {
    if (this._checked === undefined) return this.hasAttribute('checked');
    return this._checked;
  }
  set checked(v) {
    v = !!v;
    this._checked = v;
    this._dirtyChecked = true;
    if (v && this.type === 'radio') NX.uncheckGroup(this);
  }
  get defaultChecked() { return this.hasAttribute('checked'); }
  set defaultChecked(v) { this.toggleAttribute('checked', !!v); }
  get indeterminate() { return !!this._indeterminate; }
  set indeterminate(v) { this._indeterminate = !!v; }
  get selected() {
    if (this._selected !== undefined) return this._selected;
    const sel = this.closest('select');
    if (!sel || sel.multiple || sel._dirty) return this.hasAttribute('selected');
    const opts = sel.options;
    let last = null;
    for (const o of opts) if (o.hasAttribute('selected')) last = o;
    if (last) return last === this;
    if (parseInt(sel.getAttribute('size'), 10) > 1) return false;
    return opts.find(o => !o._disabled()) === this;
  }
  set selected(v) {
    const sel = this.closest('select');
    if (sel) {
      sel._materialize();
      if (v && !sel.multiple) for (const o of sel.options) o._selected = false;
    }
    this._selected = !!v;
  }
  _materialize() {
    if (this._dirty) return;
    const opts = this.options, cur = opts.map(o => o.selected);
    opts.forEach((o, i) => { o._selected = cur[i]; });
    this._dirty = true;
  }
  get defaultSelected() { return this.hasAttribute('selected'); }
  set defaultSelected(v) { this.toggleAttribute('selected', !!v); }
  get index() { const s = this.closest('select'); return s ? s.options.indexOf(this) : 0; }
  get label() {
    if (this.localName === 'option') { const l = this.getAttribute('label'); return l !== null ? l : this.text; }
    return this.getAttribute('label') || '';
  }
  set label(v) { this.setAttribute('label', v); }
  get options() {
    if (this.localName !== 'select' && this.localName !== 'datalist') return undefined;
    const opts = collection(descendants(this).filter(e => e.localName === 'option'));
    const sel = this;
    opts.add = (o, before) => sel.add(o, before);
    opts.remove = i => sel.remove(i);
    Object.defineProperty(opts, 'selectedIndex', { get: () => sel.selectedIndex, set: v => { sel.selectedIndex = v; } });
    return opts;
  }
  get selectedOptions() { return collection((this.options || []).filter(o => o.selected)); }
  get selectedIndex() { const opts = this.options; for (let i = 0; i < opts.length; i++) if (opts[i].selected) return i; return -1; }
  set selectedIndex(i) {
    this._materialize();
    this.options.forEach((o, j) => { o._selected = j === i; });
  }
  get length() {
    if (this.localName === 'select') return this.options.length;
    if (this.localName === 'form') return this.elements.length;
    return undefined;
  }
  add(o, before) {
    if (this.localName !== 'select') return;
    const ref = typeof before === 'number' ? this.options[before] : before;
    if (ref && ref.parentNode) ref.parentNode.insertBefore(o, ref); else this.appendChild(o);
  }
  remove(i) {
    if (this.localName === 'select' && typeof i === 'number') { const o = this.options[i]; if (o) o.remove(); return; }
    if (this.parentNode) this.parentNode._remove(this);
  }
  item(i) { return this.localName === 'select' ? this.options.item(i) : undefined; }
  namedItem(n) { return this.localName === 'select' ? this.options.namedItem(n) : undefined; }
  get files() {
    if (this.localName !== 'input' || this.type !== 'file') return null;
    const l = (this._files || []).slice();
    l.item = i => l[i] || null;
    return l;
  }
  set files(v) { this._files = Array.from(v || []); }
  get elements() {
    if (this.localName !== 'form' && this.localName !== 'fieldset') return undefined;
    const doc = this._doc();
    const list = this.localName === 'form'
      ? descendants(doc).filter(e => FORM_CONTROLS.has(e.localName) && !(e.localName === 'input' && e.type === 'image') && e.form === this)
      : descendants(this).filter(e => FORM_CONTROLS.has(e.localName));
    const c = collection(list);
    for (const e of list) { const n = e.getAttribute('name') || e.id; if (n && !(n in c)) c[n] = e; }
    return c;
  }
  get labels() {
    if (!LABELABLE.has(this.localName) || (this.localName === 'input' && this.type === 'hidden')) return undefined;
    return NX.labelsOf(this);
  }
  get control() {
    if (this.localName !== 'label') return undefined;
    const f = this.getAttribute('for');
    if (f !== null) { const e = this._doc().getElementById(f); return e && LABELABLE.has(e.localName) && !(e.localName === 'input' && e.type === 'hidden') ? e : null; }
    return descendants(this).find(e => LABELABLE.has(e.localName) && !(e.localName === 'input' && e.type === 'hidden')) || null;
  }
  get htmlFor() { return this.localName === 'output' ? new DOMTokenList(this, 'for') : this.getAttribute('for') || ''; }
  set htmlFor(v) { this.setAttribute('for', v); }
  get action() { const v = this.getAttribute(this.localName === 'form' ? 'action' : 'formaction'); return NX.resolveURL(v || '', NX.baseURL()) || ''; }
  set action(v) { this.setAttribute('action', v); }
  get method() { const m = (this.getAttribute('method') || '').toLowerCase(); return m === 'post' || m === 'dialog' ? m : 'get'; }
  set method(v) { this.setAttribute('method', v); }
  get enctype() { const e = (this.getAttribute('enctype') || '').toLowerCase(); return e === 'multipart/form-data' || e === 'text/plain' ? e : 'application/x-www-form-urlencoded'; }
  set enctype(v) { this.setAttribute('enctype', v); }
  get encoding() { return this.enctype; }
  get target() { return this.getAttribute('target') || ''; }
  set target(v) { this.setAttribute('target', v); }
  get noValidate() { return this.hasAttribute('novalidate'); }
  set noValidate(v) { this.toggleAttribute('novalidate', !!v); }
  get validity() { return NX.validity(this); }
  get validationMessage() { return NX.validationMessage(this); }
  get willValidate() { return FORM_CONTROLS.has(this.localName) && !this._disabled() && !(this.localName === 'input' && /^(hidden|reset|button)$/.test(this.type)) && this.localName !== 'fieldset' && this.localName !== 'output'; }
  checkValidity() {
    if (this.localName === 'form') return this.elements.every(e => e.checkValidity());
    if (!this.willValidate || NX.validity(this).valid) return true;
    this.dispatchEvent(new Event('invalid', { cancelable: true }));
    return false;
  }
  reportValidity() { return this.checkValidity(); }
  setCustomValidity(msg) { this._custom = String(msg); }
  submit() { if (this.localName === 'form') NX.submitForm(this, null, false); }
  requestSubmit(submitter) { if (this.localName === 'form') NX.submitForm(this, submitter || null, true); }
  reset() {
    if (this.localName !== 'form') return;
    if (!this.dispatchEvent(new Event('reset', { bubbles: true, cancelable: true }))) return;
    for (const e of this.elements) {
      delete e._value; delete e._checked; delete e._dirtyChecked; e._files = [];
      if (e.localName === 'select') { for (const o of e.options) delete o._selected; e._dirty = false; }
    }
  }
  select() { this._selection = [0, String(this.value || '').length]; }
  setSelectionRange(a, b) { this._selection = [a, b]; }
  setRangeText(t) { this.value = t; }
  get selectionStart() { return this._selection ? this._selection[0] : String(this.value || '').length; }
  set selectionStart(v) {}
  get selectionEnd() { return this._selection ? this._selection[1] : String(this.value || '').length; }
  set selectionEnd(v) {}
  stepUp(n) { this.value = String((+this.value || 0) + (n || 1) * (+(this.getAttribute('step')) || 1)); }
  stepDown(n) { this.stepUp(-(n || 1)); }
  showPicker() {}
  // ── details and dialog ──
  get open() { return this.hasAttribute('open'); }
  set open(v) { this.toggleAttribute('open', !!v); }
  show() { this.setAttribute('open', ''); }
  showModal() { this.setAttribute('open', ''); this._modal = true; }
  close(rv) {
    if (this.localName !== 'dialog' || !this.hasAttribute('open')) return;
    if (rv !== undefined) this.returnValue = String(rv);
    this.removeAttribute('open');
    this._modal = false;
    this.dispatchEvent(new Event('close'));
  }
  // ── media ──
  play() { return Promise.resolve(); }
  pause() {}
  load() {}
  canPlayType() { return ''; }
  get paused() { return true; }
  get currentTime() { return 0; }
  set currentTime(v) {}
  get duration() { return NaN; }
  get muted() { return this.hasAttribute('muted'); }
  set muted(v) {}
  get volume() { return 1; }
  set volume(v) {}
  getContext() { return null; }
  toDataURL() { return 'data:,'; }
  toBlob(cb) { if (cb) cb(null); }
}
reflect(HTMLElement.prototype, ['lang', 'dir', 'accessKey', 'name', 'placeholder', 'pattern', 'min', 'max', 'step', 'alt', 'rel', 'download',
  'autocomplete', 'inputMode', 'enterKeyHint', 'crossOrigin', 'referrerPolicy', 'integrity', 'loading', 'decoding', 'sizes', 'srcset',
  'media', 'charset', 'content', 'httpEquiv', 'accept', 'acceptCharset', 'formMethod', 'formEnctype', 'formTarget', 'wrap', 'scope',
  'abbr', 'headers', 'shape', 'coords', 'useMap', 'poster', 'preload', 'kind', 'srclang', 'dateTime', 'cite', 'align', 'nonce', 'as',
  'popover']);
reflect(HTMLElement.prototype, ['hidden', 'disabled', 'readOnly', 'required', 'multiple', 'autofocus', 'async', 'defer', 'noModule',
  'formNoValidate', 'reversed', 'controls', 'autoplay', 'loop', 'playsInline', 'isMap', 'inert', 'default', 'allowFullscreen', 'draggable'], 'bool');
reflect(HTMLElement.prototype, ['maxLength', 'minLength', 'size', 'cols', 'rows', 'colSpan', 'rowSpan', 'start', 'span'], 'num');
Object.defineProperty(HTMLElement.prototype, 'readOnly', { configurable: true, get() { return this.hasAttribute('readonly'); }, set(v) { this.toggleAttribute('readonly', !!v); } });
Object.defineProperty(HTMLElement.prototype, 'httpEquiv', { configurable: true, get() { return this.getAttribute('http-equiv') || ''; }, set(v) { this.setAttribute('http-equiv', v); } });
Object.defineProperty(HTMLElement.prototype, 'acceptCharset', { configurable: true, get() { return this.getAttribute('accept-charset') || ''; } });
Object.defineProperty(HTMLElement.prototype, 'noModule', { configurable: true, get() { return this.hasAttribute('nomodule'); } });
Object.defineProperty(HTMLElement.prototype, 'tabindex', { configurable: true, get() { return this.tabIndex; } });
// content: a template's fragment, a meta's attribute.
Object.defineProperty(HTMLElement.prototype, 'content', { configurable: true,
  get() { return this.localName === 'template' ? this._content || (this._content = this._doc().createDocumentFragment()) : this.getAttribute('content') || ''; },
  set(v) { if (this.localName !== 'template') this.setAttribute('content', v); } });

// One class name per tag, for scripts that test instanceof.
const TAG_CLASSES = {
  a: 'Anchor', area: 'Area', audio: 'Audio', base: 'Base', body: 'Body', br: 'BR', button: 'Button', canvas: 'Canvas', data: 'Data',
  datalist: 'DataList', details: 'Details', dialog: 'Dialog', div: 'Div', dl: 'DList', embed: 'Embed', fieldset: 'FieldSet', form: 'Form',
  h1: 'Heading', h2: 'Heading', h3: 'Heading', h4: 'Heading', h5: 'Heading', h6: 'Heading', head: 'Head', hr: 'HR', html: 'Html',
  iframe: 'IFrame', img: 'Image', input: 'Input', label: 'Label', legend: 'Legend', li: 'LI', link: 'Link', map: 'Map', meta: 'Meta',
  meter: 'Meter', object: 'Object', ol: 'OList', optgroup: 'OptGroup', option: 'Option', output: 'Output', p: 'Paragraph', param: 'Param',
  picture: 'Picture', pre: 'Pre', progress: 'Progress', q: 'Quote', blockquote: 'Quote', script: 'Script', select: 'Select', slot: 'Slot',
  source: 'Source', span: 'Span', style: 'Style', caption: 'TableCaption', td: 'TableCell', th: 'TableCell', col: 'TableCol',
  colgroup: 'TableCol', table: 'Table', tr: 'TableRow', thead: 'TableSection', tbody: 'TableSection', tfoot: 'TableSection',
  template: 'Template', textarea: 'TextArea', time: 'Time', title: 'Title', track: 'Track', ul: 'UList', video: 'Video', menu: 'Menu',
};
const classes = { HTMLElement };
const classFor = {};
for (const tag of Object.keys(TAG_CLASSES)) {
  const name = 'HTML' + TAG_CLASSES[tag] + 'Element';
  if (!classes[name]) {
    const base = name === 'HTMLAudioElement' || name === 'HTMLVideoElement' ? (classes.HTMLMediaElement || (classes.HTMLMediaElement = { [name]: class extends HTMLElement {} }[name])) : HTMLElement;
    classes[name] = { [name]: class extends base {} }[name];
  }
  classFor[tag] = classes[name];
}
classes.HTMLMediaElement = classes.HTMLMediaElement || class HTMLMediaElement extends HTMLElement {};
classes.HTMLUnknownElement = class HTMLUnknownElement extends HTMLElement {};
class SVGElement extends Element {
  get style() { return this._style || (this._style = makeStyle(this)); }
  get dataset() { return this._ds || (this._ds = makeDataset(this)); }
  get className() { return this.getAttribute('class') || ''; }
  focus() { NX.focus(this); }
  blur() { NX.focus(null); }
  getBBox() { return { x: 0, y: 0, width: 0, height: 0 }; }
}
NX.classFor = classFor;

// ─── Documents ──────────────────────────────────────────────────────────────

class Document extends Node {
  constructor() {
    super(9, null);
    this._ids = null;
    this.readyState = 'loading';
    this._active = null;
    this.contentType = 'text/html';
    this.characterSet = 'UTF-8';
    this.compatMode = 'CSS1Compat';
    this.referrer = '';
    this.designMode = 'off';
    this.dir = '';
    this.visibilityState = 'visible';
    this.hidden = false;
    this.fonts = { ready: Promise.resolve(), add() {}, check() { return true; }, load() { return Promise.resolve([]); }, forEach() {}, status: 'loaded' };
  }
  get nodeName() { return '#document'; }
  get documentElement() { return this.firstElementChild; }
  get doctype() { return this.childNodes.find(c => c.nodeType === 10) || null; }
  get head() { const h = this.documentElement; return h ? h.childNodes.find(c => c.localName === 'head') || null : null; }
  get body() { const h = this.documentElement; return h ? h.childNodes.find(c => c.localName === 'body' || c.localName === 'frameset') || null : null; }
  set body(b) { const h = this.documentElement; const old = this.body; if (old) h.replaceChild(b, old); else h.appendChild(b); }
  get title() { const t = descendants(this).find(e => e.localName === 'title'); return t ? t.textContent.replace(/[\t\n\f\r ]+/g, ' ').trim() : ''; }
  set title(v) {
    let t = descendants(this).find(e => e.localName === 'title');
    if (!t) { t = this.createElement('title'); if (this.head) this.head.appendChild(t); }
    t.textContent = v;
  }
  get URL() { return NX.pageURL(); }
  get documentURI() { return NX.pageURL(); }
  get baseURI() { return NX.baseURL(); }
  get location() { return this === NX.doc ? NX.win.location : null; }
  set location(v) { if (this === NX.doc) NX.win.location.href = v; }
  get domain() { try { return new NX.URL(NX.pageURL()).hostname; } catch (e) { return ''; } }
  get defaultView() { return this === NX.doc ? NX.win : null; }
  get cookie() { return this === NX.doc ? NX.cookieString(NX.pageURL()) : ''; }
  set cookie(v) { if (this === NX.doc) NX.setCookie(NX.pageURL(), String(v)); }
  get lastModified() { return NX.lastModified || ''; }
  get activeElement() { return this._active && this._active.isConnected ? this._active : this.body; }
  get forms() { return collection(descendants(this).filter(e => e.localName === 'form')); }
  get images() { return collection(descendants(this).filter(e => e.localName === 'img')); }
  get links() { return collection(descendants(this).filter(e => (e.localName === 'a' || e.localName === 'area') && e.hasAttribute('href'))); }
  get anchors() { return collection(descendants(this).filter(e => e.localName === 'a' && e.hasAttribute('name'))); }
  get scripts() { return collection(descendants(this).filter(e => e.localName === 'script')); }
  get embeds() { return collection(descendants(this).filter(e => e.localName === 'embed')); }
  get plugins() { return this.embeds; }
  get all() { return collection(descendants(this)); }
  get currentScript() { return NX.currentScript || null; }
  get scrollingElement() { return this.documentElement; }
  get fullscreenElement() { return null; }
  get pointerLockElement() { return null; }
  get styleSheets() { return NX.styleSheets ? NX.styleSheets() : []; }
  get firstElementChild() { return this.childNodes.find(c => c.nodeType === 1) || null; }
  get implementation() {
    return {
      createHTMLDocument: title => { const d = NX.newDocument(); NX.parseInto(d, '<!DOCTYPE html><title></title>'); if (title !== undefined) d.title = title; return d; },
      createDocument: () => NX.newDocument(),
      createDocumentType: (n) => new DocumentType(n, this),
      hasFeature: () => true,
    };
  }
  hasFocus() { return true; }
  getElementById(id) {
    id = String(id);
    if (!this._ids) {
      this._ids = new Map();
      for (const e of descendants(this)) { const v = e.getAttribute('id'); if (v && !this._ids.has(v)) this._ids.set(v, e); }
    }
    const e = this._ids.get(id);
    return e && e.isConnected && e.getAttribute('id') === id ? e : (this._ids = null, descendants(this).find(x => x.getAttribute('id') === id) || null);
  }
  getElementsByName(n) { return collection(descendants(this).filter(e => e.getAttribute('name') === String(n))); }
  createElement(tag, opts) {
    tag = String(tag);
    if (!/^[A-Za-z][^\s/>]*$/.test(tag)) throw new NX.DOMException("Failed to execute 'createElement' on 'Document': The tag name provided ('" + tag + "') is not a valid name.", 'InvalidCharacterError');
    const low = tag.toLowerCase();
    const custom = NX.customElements && NX.customElements.get(low);
    if (custom) { NX.constructing = { tag: low, doc: this }; try { return new custom(); } finally { NX.constructing = null; } }
    const C = classFor[low] || (low.includes('-') ? HTMLElement : classes.HTMLUnknownElement);
    return new C(low, this);
  }
  createElementNS(ns, tag) {
    if (ns === HTML_NS || ns === null || ns === undefined) return this.createElement(String(tag).replace(/^[^:]*:/, ''));
    return new SVGElement(String(tag).replace(/^[^:]*:/, ''), this, ns);
  }
  createTextNode(t) { return new Text(String(t), this); }
  createComment(t) { return new Comment(String(t), this); }
  createCDATASection(t) { return new Text(String(t), this); }
  createProcessingInstruction() { return new Comment('', this); }
  createDocumentFragment() { return new DocumentFragment(this); }
  createAttribute(n) { return new Attr(String(n).toLowerCase(), '', null); }
  createEvent(kind) {
    const C = { mouseevent: MouseEvent, mouseevents: MouseEvent, keyboardevent: KeyboardEvent, customevent: CustomEvent, uievent: UIEvent, uievents: UIEvent, focusevent: FocusEvent, messageevent: MessageEvent }[String(kind).toLowerCase()] || Event;
    const e = new C('');
    return e;
  }
  createRange() { return NX.createRange(this); }
  createTreeWalker(root, what, filter) { return NX.treeWalker(root, what, filter, false); }
  createNodeIterator(root, what, filter) { return NX.treeWalker(root, what, filter, true); }
  importNode(n, deep) { const c = n.cloneNode(!!deep); adopt(c, this); return c; }
  adoptNode(n) { if (n.parentNode) n.parentNode._remove(n); adopt(n, this); return n; }
  elementFromPoint() { return this.body; }
  elementsFromPoint() { return this.body ? [this.body] : []; }
  caretRangeFromPoint() { return null; }
  getSelection() { return NX.win ? NX.win.getSelection() : null; }
  execCommand(cmd, ui, value) { return NX.execCommand ? NX.execCommand(cmd, value) : false; }
  queryCommandSupported() { return false; }
  queryCommandEnabled() { return false; }
  open() { this.replaceChildren(); NX.writing = ''; return this; }
  write(...s) { NX.documentWrite(this, s.join('')); }
  writeln(...s) { NX.documentWrite(this, s.join('') + '\n'); }
  close() { if (NX.writing !== undefined && NX.writing !== null) { const html = NX.writing; NX.writing = null; NX.parseInto(this, html); } }
  exitFullscreen() { return Promise.resolve(); }
  exitPointerLock() {}
  startViewTransition(fn) { if (fn) fn(); return { finished: Promise.resolve(), ready: Promise.resolve(), updateCallbackDone: Promise.resolve() }; }
}
defineHandlers(Document.prototype);
class HTMLDocument extends Document {}
NX.newDocument = () => new HTMLDocument();
NX.idsChanged = function () { if (NX.doc) NX.doc._ids = null; };

class DOMException extends Error {
  constructor(message, name) {
    super(message === undefined ? '' : String(message));
    this.name = name || 'Error';
    const codes = { IndexSizeError: 1, HierarchyRequestError: 3, WrongDocumentError: 4, InvalidCharacterError: 5, NotFoundError: 8, NotSupportedError: 9, InvalidStateError: 11, SyntaxError: 12, InvalidAccessError: 15, TypeMismatchError: 17, SecurityError: 18, NetworkError: 19, AbortError: 20, TimeoutError: 23, DataCloneError: 25 };
    this.code = codes[this.name] || 0;
  }
}
NX.DOMException = DOMException;

// ─── Serialization ──────────────────────────────────────────────────────────

const RAW_TEXT = new Set(['style', 'script', 'xmp', 'iframe', 'noembed', 'noframes', 'plaintext', 'noscript']);
const escText = s => s.replace(/&/g, '&amp;').replace(/\u00a0/g, '&nbsp;').replace(/</g, '&lt;').replace(/>/g, '&gt;');
const escAttr = s => s.replace(/&/g, '&amp;').replace(/\u00a0/g, '&nbsp;').replace(/"/g, '&quot;');
function serialize(n) {
  switch (n.nodeType) {
    case 1: {
      const tag = n.namespaceURI === HTML_NS ? n.localName : n._qname;
      let s = '<' + tag;
      for (const a of n._attrs) s += ' ' + a.name + '="' + escAttr(a._value) + '"';
      s += '>';
      if (n.namespaceURI === HTML_NS && VOID.has(n.localName)) return s;
      const inner = n.localName === 'template' && n._content ? serializeChildren(n._content) : serializeChildren(n);
      return s + inner + '</' + tag + '>';
    }
    case 3: { const p = n.parentNode; return p && p.nodeType === 1 && RAW_TEXT.has(p.localName) ? n.data : escText(n.data); }
    case 8: return '<!--' + n.data + '-->';
    case 10: return '<!DOCTYPE ' + n.name + '>';
    default: return serializeChildren(n);
  }
}
function serializeChildren(n) {
  let s = '';
  for (const c of n.childNodes) s += serialize(c);
  return s;
}
NX.serialize = serialize;
NX.serializeChildren = serializeChildren;

Object.assign(NX, {
  Event, CustomEvent, UIEvent, MouseEvent, PointerEvent, WheelEvent, KeyboardEvent, InputEvent, FocusEvent, SubmitEvent, ErrorEvent,
  ProgressEvent, MessageEvent, PopStateEvent, HashChangeEvent, PromiseRejectionEvent, EventTarget, Node, NodeList, HTMLCollection,
  CharacterData, Text, Comment, DocumentType, DocumentFragment, Attr, DOMTokenList, Element, HTMLElement, SVGElement, Document,
  HTMLDocument, classes, dispatch, collection, FORM_CONTROLS, LABELABLE, HTML_NS, SVG_NS, mutationDepth,
});
})(globalThis.__nxi);
