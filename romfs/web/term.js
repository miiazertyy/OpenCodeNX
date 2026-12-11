// term.js — the WebUI's terminal panel, loaded by the page (data/webui.html)
// the first time the terminal opens, so the page stays small. It uses the
// page's globals ($, api, icon, S, setView...); the page calls initTerm()
// once it has loaded.
document.head.appendChild(Object.assign(document.createElement("style"), { textContent: `
/* Terminal panel (OpenCode's, on /pty) */
#termp { flex: none; display: flex; flex-direction: column; min-height: 120px; border-top: 1px solid var(--bm); background: var(--tbg); position: relative; --tbg: var(--deep, var(--base)); }
#termp[hidden] { display: none; }
#tdrag { position: absolute; left: 0; right: 0; top: -4px; height: 8px; cursor: ns-resize; z-index: 2; }
.thead { display: flex; align-items: center; gap: 2px; height: 34px; padding: 0 6px; flex: none; }
#ttabs { display: flex; gap: 2px; min-width: 0; overflow-x: auto; scrollbar-width: none; }
.ttab { display: inline-flex; align-items: center; gap: 6px; height: 26px; padding: 0 4px 0 10px; color: var(--muted); font-size: 12px; white-space: nowrap; }
.ttab:hover { background: var(--hover); color: var(--text); }
.ttab.on { background: var(--l1); color: var(--text); box-shadow: 0 0 0 0.5px var(--bd); }
.ttab .x { width: 18px; height: 18px; display: inline-grid; place-items: center; opacity: .6; }
.ttab .x:hover { opacity: 1; background: var(--hover); }
.ttab svg, .thead .ib svg { width: 14px; height: 14px; }
.thead .sp { flex: 1; }
#tbody { flex: 1; min-height: 0; position: relative; }
.tscr { position: absolute; inset: 0; overflow-y: auto; overflow-x: hidden; padding: 2px 8px 6px; font: 13px/1.25 var(--mono); color: var(--text); cursor: text; }
.tscr > div > div { white-space: pre; height: 1.25em; overflow: hidden; }
.tscr .cur { background: var(--text); color: var(--tbg); }
.tscr .cur.off { background: none; color: inherit; box-shadow: inset 0 0 0 1px var(--muted); }
.tscr .ul { text-decoration: underline; } .tscr .st { text-decoration: line-through; } .tscr .ul.st { text-decoration: underline line-through; }
.tscr .it { font-style: italic; } .tscr .b { font-weight: 650; } .tscr .dm { opacity: .62; }
.tscr .end { color: var(--faint); font-style: italic; }
#tin { position: absolute; left: 0; top: 0; width: 2px; height: 1.25em; opacity: 0; padding: 0; border: 0; resize: none; overflow: hidden; font: 13px var(--mono); color: transparent; background: transparent; caret-color: transparent; }
#tkeys { display: none; gap: 4px; padding: 4px 6px 6px; flex: none; overflow-x: auto; }
#tkeys button { flex: 1 0 auto; min-width: 38px; height: 30px; padding: 0 8px; font: 12px var(--mono); color: var(--text); background: var(--l1); box-shadow: 0 0 0 0.5px var(--bd); }
#tkeys button.on { background: var(--accent-bg, var(--hover)); }
@media (pointer: coarse) { #tkeys { display: flex; } }
` }));

// ─── Terminal (OpenCode's terminal panel, on /pty) ──────────────────────────
// Each tab is a shell on the console (nxsh's, and what ssh reaches from it),
// shown by a small VT100/xterm emulator: cursor moves, colours, scroll
// regions, the alternate screen, DEC line drawing and bracketed paste; keys
// go back as xterm sends them.
const DEC_GFX = { "`": "◆", a: "▒", f: "°", g: "±", j: "┘", k: "┐", l: "┌", m: "└", n: "┼", o: "⎺", p: "⎻", q: "─", r: "⎼", s: "⎽",
  t: "├", u: "┤", v: "┴", w: "┬", x: "│", y: "≤", z: "≥", "{": "π", "|": "≠", "}": "£", "~": "·" };
function cwidth(c) {
  if (c < 0x300) return 1;
  if ((c >= 0x300 && c <= 0x36f) || (c >= 0x200b && c <= 0x200f) || (c >= 0xfe00 && c <= 0xfe0f)) return 0;
  if ((c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0xa4cf && c !== 0x303f) || (c >= 0xac00 && c <= 0xd7a3) ||
      (c >= 0xf900 && c <= 0xfaff) || (c >= 0xfe30 && c <= 0xfe4f) || (c >= 0xff00 && c <= 0xff60) || (c >= 0xffe0 && c <= 0xffe6) ||
      (c >= 0x1f300 && c <= 0x1f64f) || (c >= 0x1f900 && c <= 0x1f9ff) || (c >= 0x20000 && c <= 0x3fffd)) return 2;
  return 1;
}
const TPAL_DARK = ["#1b1b1b", "#e06c75", "#98c379", "#d7ba7d", "#61afef", "#c678dd", "#56b6c2", "#d4d4d4",
  "#6b6b6b", "#ff7b85", "#b5e890", "#f0d58c", "#7cc2ff", "#dc96f0", "#6fd3df", "#ffffff"];
const TPAL_LIGHT = ["#1b1b1b", "#c0392b", "#2e7d32", "#9a6a00", "#1f5fbf", "#8e3fa8", "#0f7c8a", "#8a8a8a",
  "#5a5a5a", "#e04b3a", "#3d9a41", "#b78400", "#2f73d9", "#a54fc2", "#148fa0", "#3a3a3a"];
function tcolor(n, light) {
  if (n >= 0x1000000) return "#" + (n & 0xffffff).toString(16).padStart(6, "0");
  if (n < 16) return (light ? TPAL_LIGHT : TPAL_DARK)[n];
  if (n < 232) { const v = [0, 95, 135, 175, 215, 255], i = n - 16; return `rgb(${v[Math.floor(i / 36)]},${v[Math.floor(i / 6) % 6]},${v[i % 6]})`; }
  const g = 8 + (n - 232) * 10; return `rgb(${g},${g},${g})`;
}
// Cell: [text, fg, bg, flags]; fg/bg -1 = default, 0-255, or 0x1000000|rgb.
// Flags: 1 bold, 2 dim, 4 italic, 8 underline, 16 inverse, 32 hidden, 64 strike.
class VT {
  constructor(cols, rows, reply) { this.cols = cols; this.rows = rows; this.reply = reply; this.sb = []; this.sbNew = []; this.reset(); }
  reset() {
    this.L = this.blankLines(this.rows); this.altL = null; this.x = 0; this.y = 0; this.fg = -1; this.bg = -1; this.fl = 0;
    this.top = 0; this.bot = this.rows - 1; this.wrap = true; this.ckm = false; this.show = true; this.paste = false; this.ins = false;
    this.origin = false; this.mouse = 0; this.sgrMouse = false; this.cs = ["B", "B"]; this.gl = 0; this.pend = false; this.saved = null;
    this.st = 0; this.par = ""; this.inter = ""; this.str = ""; this.last = " "; this.title = ""; this.tabs = null;
    this.dirtyAll = true; this.dirty = new Set(); this.sbNew = []; this.sbReset = true; this.sb = [];
  }
  blank() { return [" ", -1, this.bg, 0]; }
  blankLine() { const l = new Array(this.cols); for (let i = 0; i < this.cols; i++) l[i] = [" ", -1, this.bg, 0]; return l; }
  blankLines(n) { const a = []; for (let i = 0; i < n; i++) { const l = []; for (let k = 0; k < this.cols; k++) l.push([" ", -1, -1, 0]); a.push(l); } return a; }
  mark(y) { this.dirty.add(y); }
  write(s) {
    for (const ch of s) {
      const c = ch.codePointAt(0);
      switch (this.st) {
        case 0: if (c < 0x20 || c === 0x7f) this.ctrl(c); else this.print(ch, c); break;
        case 1: this.esc(ch); break;
        case 2:
          if (c >= 0x30 && c <= 0x3f) this.par += ch;
          else if (c >= 0x20 && c <= 0x2f) this.inter += ch;
          else if (c >= 0x40 && c <= 0x7e) { this.st = 0; this.csi(ch); }
          else if (c < 0x20) this.ctrl(c);
          else this.st = 0;
          break;
        case 3: if (c === 7) { this.st = 0; this.osc(); } else if (c === 0x1b) this.st = 4; else if (this.str.length < 4096) this.str += ch; break;
        case 4: this.st = 0; if (ch === "\\") this.osc(); break;
        case 5: if (c === 0x1b) this.st = 6; else if (c === 7) this.st = 0; break;
        case 6: this.st = ch === "\\" ? 0 : 5; break;
        case 7: this.cs[this.csi_g] = ch; this.st = 0; break;
        case 8: this.st = 0; break;
      }
    }
  }
  ctrl(c) {
    switch (c) {
      case 8: if (this.x > 0) this.x--; this.pend = false; this.mark(this.y); break;
      case 9: { let x = this.x + 1; while (x < this.cols - 1 && !(this.tabs ? this.tabs.has(x) : x % 8 === 0)) x++; this.x = Math.min(x, this.cols - 1); this.mark(this.y); break; }
      case 10: case 11: case 12: this.lf(); break;
      case 13: this.x = 0; this.pend = false; this.mark(this.y); break;
      case 14: this.gl = 1; break;
      case 15: this.gl = 0; break;
      case 0x18: case 0x1a: this.st = 0; break;
      case 0x1b: this.st = 1; break;
    }
  }
  print(ch, c) {
    if (this.cs[this.gl] === "0" && DEC_GFX[ch]) { ch = DEC_GFX[ch]; c = ch.codePointAt(0); }
    const w = cwidth(c);
    if (w === 0) { const l = this.L[this.y], x = this.pend ? this.x : this.x - 1; if (x >= 0 && l[x]) { l[x][0] += ch; this.mark(this.y); } return; }
    if (this.pend) { this.pend = false; if (this.wrap) { this.x = 0; this.lf(); } }
    if (w === 2 && this.x === this.cols - 1) { if (this.wrap) { this.L[this.y][this.x] = this.blank(); this.x = 0; this.lf(); } else return; }
    const l = this.L[this.y];
    if (this.ins) { for (let i = 0; i < w; i++) { l.splice(this.x, 0, this.blank()); l.length = this.cols; } }
    if (l[this.x] && l[this.x][0] === "" && this.x > 0) l[this.x - 1] = this.blank();
    l[this.x] = [ch, this.fg, this.bg, this.fl];
    if (w === 2) l[this.x + 1] = ["", this.fg, this.bg, this.fl];
    else if (l[this.x + 1] && l[this.x + 1][0] === "") l[this.x + 1] = this.blank();
    this.last = ch; this.mark(this.y);
    this.x += w;
    if (this.x >= this.cols) { this.x = this.cols - 1; this.pend = true; }
  }
  lf() {
    this.pend = false;
    if (this.y === this.bot) this.scrollUp(1);
    else if (this.y < this.rows - 1) { this.mark(this.y); this.y++; this.mark(this.y); }
  }
  scrollUp(n) {
    for (let i = 0; i < n; i++) {
      const gone = this.L.splice(this.top, 1)[0];
      this.L.splice(this.bot, 0, this.blankLine());
      if (this.top === 0 && !this.altL) this.sbNew.push(gone);
    }
    for (let y = this.top; y <= this.bot; y++) this.mark(y);
  }
  scrollDown(n) {
    for (let i = 0; i < n; i++) { this.L.splice(this.bot, 1); this.L.splice(this.top, 0, this.blankLine()); }
    for (let y = this.top; y <= this.bot; y++) this.mark(y);
  }
  go(x, y) { this.mark(this.y); this.x = Math.max(0, Math.min(this.cols - 1, x)); this.y = Math.max(0, Math.min(this.rows - 1, y)); this.pend = false; this.mark(this.y); }
  save() { this.saved = { x: this.x, y: this.y, fg: this.fg, bg: this.bg, fl: this.fl, cs: this.cs.slice(), gl: this.gl, origin: this.origin, pend: this.pend }; }
  restore() {
    const s = this.saved; if (!s) { this.go(0, 0); return; }
    this.fg = s.fg; this.bg = s.bg; this.fl = s.fl; this.cs = s.cs.slice(); this.gl = s.gl; this.origin = s.origin; this.go(s.x, s.y); this.pend = s.pend;
  }
  esc(ch) {
    this.st = 0;
    switch (ch) {
      case "[": this.st = 2; this.par = ""; this.inter = ""; break;
      case "]": this.st = 3; this.str = ""; break;
      case "P": case "X": case "^": case "_": this.st = 5; break;
      case "(": case ")": this.st = 7; this.csi_g = ch === "(" ? 0 : 1; break;
      case "*": case "+": case "#": case "%": case " ": this.st = 8; break;
      case "7": this.save(); break;
      case "8": this.restore(); break;
      case "D": this.lf(); break;
      case "E": this.x = 0; this.lf(); break;
      case "M": if (this.y === this.top) this.scrollDown(1); else if (this.y > 0) this.go(this.x, this.y - 1); break;
      case "H": (this.tabs = this.tabs || this.defTabs()).add(this.x); break;
      case "c": { const sb = this.sb; this.reset(); this.sb = sb; this.sbReset = false; break; }
    }
  }
  defTabs() { const t = new Set(); for (let x = 8; x < this.cols; x += 8) t.add(x); return t; }
  osc() { const i = this.str.indexOf(";"), k = this.str.slice(0, i); if (k === "0" || k === "2") { this.title = this.str.slice(i + 1); if (this.onTitle) this.onTitle(this.title); } }
  erase(l, a, b) { for (let x = a; x < b; x++) l[x] = this.blank(); }
  csi(f) {
    const priv = this.par[0] === "?" || this.par[0] === ">" || this.par[0] === "=" ? this.par[0] : "";
    const P = (priv ? this.par.slice(1) : this.par).split(";").map(v => parseInt(v, 10));
    const p = (i, d) => (P[i] > 0 ? P[i] : d);
    const n = p(0, 1);
    if (this.inter) { if (this.inter === "!" && f === "p") { this.fg = this.bg = -1; this.fl = 0; this.top = 0; this.bot = this.rows - 1; this.ins = false; this.origin = false; this.show = true; } return; }
    const l = this.L[this.y];
    switch (f) {
      case "@": for (let i = 0; i < n; i++) { l.splice(this.x, 0, this.blank()); } l.length = this.cols; this.mark(this.y); break;
      case "A": this.go(this.x, Math.max(this.y >= this.top ? this.top : 0, this.y - n)); break;
      case "B": case "e": this.go(this.x, Math.min(this.y <= this.bot ? this.bot : this.rows - 1, this.y + n)); break;
      case "C": case "a": this.go(this.x + n, this.y); break;
      case "D": this.go(this.x - n, this.y); break;
      case "E": this.go(0, this.y + n); break;
      case "F": this.go(0, this.y - n); break;
      case "G": case "`": this.go(n - 1, this.y); break;
      case "H": case "f": this.go(p(1, 1) - 1, p(0, 1) - 1 + (this.origin ? this.top : 0)); break;
      case "I": for (let i = 0; i < n; i++) this.ctrl(9); break;
      case "Z": for (let i = 0; i < n; i++) { let x = this.x - 1; while (x > 0 && !(this.tabs ? this.tabs.has(x) : x % 8 === 0)) x--; this.go(Math.max(0, x), this.y); } break;
      case "J": {
        const m = P[0] || 0;
        if (m === 0) { this.erase(l, this.x, this.cols); for (let y = this.y + 1; y < this.rows; y++) this.L[y] = this.blankLine(); }
        else if (m === 1) { this.erase(l, 0, this.x + 1); for (let y = 0; y < this.y; y++) this.L[y] = this.blankLine(); }
        else if (m === 2) { for (let y = 0; y < this.rows; y++) this.L[y] = this.blankLine(); }
        else if (m === 3) { this.sb = []; this.sbReset = true; }
        for (let y = 0; y < this.rows; y++) this.mark(y);
        break;
      }
      case "K": { const m = P[0] || 0; if (m === 0) this.erase(l, this.x, this.cols); else if (m === 1) this.erase(l, 0, this.x + 1); else this.erase(l, 0, this.cols); this.mark(this.y); break; }
      case "L": if (this.y >= this.top && this.y <= this.bot) { const t = this.top; this.top = this.y; this.scrollDown(n); this.top = t; this.x = 0; } break;
      case "M": if (this.y >= this.top && this.y <= this.bot) { const t = this.top; this.top = this.y; for (let i = 0; i < n; i++) { this.L.splice(this.top, 1); this.L.splice(this.bot, 0, this.blankLine()); } for (let y = this.top; y <= this.bot; y++) this.mark(y); this.top = t; this.x = 0; } break;
      case "P": l.splice(this.x, Math.min(n, this.cols - this.x)); while (l.length < this.cols) l.push(this.blank()); this.mark(this.y); break;
      case "S": if (!priv) this.scrollUpRegion(n); break;
      case "T": if (P.length <= 1) this.scrollDown(n); break;
      case "X": this.erase(l, this.x, Math.min(this.cols, this.x + n)); this.mark(this.y); break;
      case "b": for (let i = 0; i < n && i < 4096; i++) this.print(this.last, this.last.codePointAt(0)); break;
      case "c": if (priv === ">") this.reply("\x1b[>0;10;1c"); else if (!priv) this.reply("\x1b[?1;2c"); break;
      case "d": this.go(this.x, n - 1 + (this.origin ? this.top : 0)); break;
      case "g": if ((P[0] || 0) === 3) this.tabs = new Set(); else (this.tabs = this.tabs || this.defTabs()).delete(this.x); break;
      case "h": case "l": this.modes(priv, P, f === "h"); break;
      case "m": if (!priv) this.sgr(this.par.split(";")); break;
      case "n": if (P[0] === 5) this.reply("\x1b[0n"); else if (P[0] === 6) this.reply(`\x1b[${this.y + 1 - (this.origin ? this.top : 0)};${this.x + 1}R`); break;
      case "r": if (!priv) { const t = p(0, 1) - 1, b = p(1, this.rows) - 1; if (t < b && b < this.rows) { this.top = t; this.bot = b; this.go(0, this.origin ? t : 0); } } break;
      case "s": if (!priv) this.save(); break;
      case "u": if (!priv) this.restore(); break;
      case "t": if (P[0] === 18) this.reply(`\x1b[8;${this.rows};${this.cols}t`); break;
    }
  }
  scrollUpRegion(n) { this.scrollUp(Math.min(n, this.rows)); }
  modes(priv, P, on) {
    for (const m of P) {
      if (priv !== "?") { if (m === 4) this.ins = on; continue; }
      switch (m) {
        case 1: this.ckm = on; break;
        case 6: this.origin = on; this.go(0, on ? this.top : 0); break;
        case 7: this.wrap = on; break;
        case 25: this.show = on; this.mark(this.y); break;
        case 47: case 1047: case 1049:
          if (on && !this.altL) {
            if (m === 1049) this.save();
            this.altL = this.L; this.L = this.blankLines(this.rows);
          } else if (!on && this.altL) {
            this.L = this.altL; this.altL = null;
            if (m === 1049) this.restore();
          }
          this.dirtyAll = true; break;
        case 1048: on ? this.save() : this.restore(); break;
        case 2004: this.paste = on; break;
        case 9: case 1000: case 1002: case 1003: this.mouse = on ? m : 0; break;
        case 1006: this.sgrMouse = on; break;
      }
    }
  }
  sgr(args) {
    if (!args.length || (args.length === 1 && args[0] === "")) args = ["0"];
    for (let i = 0; i < args.length; i++) {
      const sub = args[i].split(":").map(v => parseInt(v, 10) || 0), a = sub[0];
      const ext = () => {
        // 38;5;n  38;2;r;g;b  or the same with colons.
        let s = sub.length > 1 ? sub.slice(1) : args.slice(i + 1).map(v => parseInt(v, 10) || 0);
        if (sub.length > 1 && s[0] === 2 && s.length > 4) s = [2, s[2], s[3], s[4]];
        if (s[0] === 5) { if (sub.length <= 1) i += 2; return s[1] & 255; }
        if (s[0] === 2) { if (sub.length <= 1) i += 4; return 0x1000000 | ((s[1] & 255) << 16) | ((s[2] & 255) << 8) | (s[3] & 255); }
        return -1;
      };
      if (a === 0) { this.fg = -1; this.bg = -1; this.fl = 0; }
      else if (a === 1) this.fl |= 1; else if (a === 2) this.fl |= 2; else if (a === 3) this.fl |= 4;
      else if (a === 4 || a === 21) this.fl = sub[1] === 0 && sub.length > 1 ? this.fl & ~8 : this.fl | 8;
      else if (a === 7) this.fl |= 16; else if (a === 8) this.fl |= 32; else if (a === 9) this.fl |= 64;
      else if (a === 22) this.fl &= ~3; else if (a === 23) this.fl &= ~4; else if (a === 24) this.fl &= ~8;
      else if (a === 27) this.fl &= ~16; else if (a === 28) this.fl &= ~32; else if (a === 29) this.fl &= ~64;
      else if (a >= 30 && a <= 37) this.fg = a - 30; else if (a === 38) this.fg = ext(); else if (a === 39) this.fg = -1;
      else if (a >= 40 && a <= 47) this.bg = a - 40; else if (a === 48) this.bg = ext(); else if (a === 49) this.bg = -1;
      else if (a >= 90 && a <= 97) this.fg = a - 82; else if (a >= 100 && a <= 107) this.bg = a - 92;
    }
  }
  resize(cols, rows) {
    if (cols === this.cols && rows === this.rows) return;
    const fit = L => { for (const l of L) { while (l.length < cols) l.push([" ", -1, -1, 0]); l.length = cols; } };
    this.cols = cols;
    for (const L of [this.L, this.altL]) {
      if (!L) continue;
      fit(L);
      while (L.length > rows) {
        // Empty lines below the cursor go first, then lines off the top.
        const lastY = L.length - 1;
        if (lastY > this.y && L[lastY].every(c => c[0] === " " && c[2] === -1)) L.pop();
        else { const gone = L.shift(); if (L === this.L && !this.altL) this.sbNew.push(gone); if (L === this.L) this.y = Math.max(0, this.y - 1); }
      }
      while (L.length < rows) L.push(this.blankLine());
    }
    if (this.saved) this.saved.y = Math.min(this.saved.y, rows - 1);
    this.rows = rows; this.top = 0; this.bot = rows - 1;
    this.x = Math.min(this.x, cols - 1); this.y = Math.min(this.y, rows - 1); this.pend = false;
    this.tabs = null; this.dirtyAll = true;
  }
  html(l, cx, focused, light) {
    let out = "", run = "", key = null;
    const flush = () => { if (!run) return; out += key ? `<span${key}>${run}</span>` : run; run = ""; };
    for (let x = 0; x < l.length; x++) {
      const c = l[x];
      if (c[0] === "") continue;
      let fg = c[1], bg = c[2], f = c[3], cls = "", st = "";
      if (f & 16) { const t = fg; fg = bg; bg = t; if (fg === -1) st += "color:var(--tbg);"; if (bg === -1) st += "background:var(--text);"; }
      if (fg !== -1) st += "color:" + tcolor(fg, light) + ";";
      if (bg !== -1) st += "background:" + tcolor(bg, light) + ";";
      if (f & 32) st += "color:transparent;";
      if (f & 1) cls += " b"; if (f & 2) cls += " dm"; if (f & 4) cls += " it"; if (f & 8) cls += " ul"; if (f & 64) cls += " st";
      if (x === cx) cls += focused ? " cur" : " cur off";
      const k = (cls ? ` class="${cls.slice(1)}"` : "") + (st ? ` style="${st}"` : "");
      if (k !== key) { flush(); key = k; }
      run += c[0] === "&" ? "&amp;" : c[0] === "<" ? "&lt;" : c[0] === ">" ? "&gt;" : c[0];
    }
    flush();
    return out;
  }
}

var T = { list: [], cur: null, open: localStorage.getItem("oc.term") === "1", h: +localStorage.getItem("oc.termh") || 280, ctrl: false, alt: false };
const TSB_MAX = 2000;
function termLight() { const m = getComputedStyle($("#termp")).backgroundColor.match(/\d+/g); return m ? (+m[0] * 299 + +m[1] * 587 + +m[2] * 114) / 1000 > 140 : false; }
function termMeasure(t) {
  const probe = document.createElement("span");
  probe.textContent = "MMMMMMMMMM"; probe.style.visibility = "hidden"; probe.style.position = "absolute";
  t.el.appendChild(probe);
  const r = probe.getBoundingClientRect(); probe.remove();
  return { w: r.width / 10 || 8, h: parseFloat(getComputedStyle(t.el).fontSize) * 1.25 };
}
function termFit(t) {
  if (!t || $("#termp").hidden) return;
  const m = termMeasure(t), cs = getComputedStyle(t.el);
  const w = t.el.clientWidth - parseFloat(cs.paddingLeft) - parseFloat(cs.paddingRight), h = t.el.clientHeight - parseFloat(cs.paddingTop) - parseFloat(cs.paddingBottom);
  const cols = Math.max(20, Math.floor(w / m.w)), rows = Math.max(4, Math.floor(h / m.h));
  if (cols === t.vt.cols && rows === t.vt.rows && t.sized) return;
  t.vt.resize(cols, rows); t.sized = true;
  termDraw(t);
  api("PUT", "/pty/" + t.id, { size: { rows, cols } }).catch(() => {});
}
function termDraw(t) {
  t.queued = false;
  const vt = t.vt, light = termLight(), bottom = t.el.scrollHeight - t.el.scrollTop - t.el.clientHeight < 4;
  if (vt.sbReset) { t.sbEl.innerHTML = ""; vt.sbReset = false; }
  if (vt.sbNew.length) {
    const html = vt.sbNew.map(l => `<div>${vt.html(l, -1, false, light)}</div>`).join("");
    vt.sbNew = [];
    t.sbEl.insertAdjacentHTML("beforeend", html);
    let extra = t.sbEl.childElementCount - TSB_MAX;
    while (extra-- > 0) t.sbEl.firstElementChild.remove();
  }
  const rows = t.scrEl.children;
  if (rows.length !== vt.rows) { t.scrEl.innerHTML = "<div></div>".repeat(vt.rows); vt.dirtyAll = true; }
  const focused = document.activeElement === $("#tin") && T.cur === t;
  const ys = vt.dirtyAll ? [...Array(vt.rows).keys()] : [...vt.dirty];
  for (const y of ys) if (vt.L[y]) rows[y].innerHTML = vt.html(vt.L[y], vt.show && y === vt.y ? vt.x : -1, focused, light) || " ";
  vt.dirty.clear(); vt.dirtyAll = false;
  if (bottom || t.stick) { t.el.scrollTop = t.el.scrollHeight; t.stick = false; }
  if (T.cur === t) termCaret();
}
function termQueue(t) { if (!t.queued) { t.queued = true; requestAnimationFrame(() => termDraw(t)); } }
function termCaret() {
  // The hidden input sits at the cursor, so phone keyboards and IMEs show their text there.
  const t = T.cur; if (!t) return;
  const row = t.scrEl.children[t.vt.y]; if (!row) return;
  const m = termMeasure(t), tin = $("#tin");
  tin.style.top = (row.offsetTop - t.el.scrollTop) + "px";
  tin.style.left = (parseFloat(getComputedStyle(t.el).paddingLeft) + t.vt.x * m.w) + "px";
}
function termSend(t, s) { if (t && t.ws && t.ws.readyState === 1) t.ws.send(s); }
function termConnect(t) {
  const url = (location.protocol === "https:" ? "wss://" : "ws://") + location.host + "/pty/" + t.id + "/connect" + (PW ? "?password=" + encodeURIComponent(PW) : "");
  const ws = new WebSocket(url);
  t.ws = ws;
  ws.onopen = () => { t.vt.reset(); t.vt.sbReset = true; t.stick = true; t.sized = false; termFit(t); };
  ws.onmessage = ev => { t.vt.write(ev.data); termQueue(t); };
  ws.onclose = () => {
    if (t.ws !== ws || t.gone) return;
    // The page lost the console for a moment: connect again while the terminal is there.
    setTimeout(() => { if (!t.gone) api("GET", "/pty/" + t.id).then(() => termConnect(t), () => termGone(t.id)); }, 1000);
  };
}
function termAdd(info) {
  if (T.list.some(x => x.id === info.id)) return T.list.find(x => x.id === info.id);
  const el = document.createElement("div");
  el.className = "tscr"; el.hidden = true;
  el.innerHTML = "<div></div><div></div>";
  $("#tbody").insertBefore(el, $("#tin"));
  const t = { id: info.id, info, el, sbEl: el.firstChild, scrEl: el.lastChild, vt: null };
  t.vt = new VT(80, 24, s => termSend(t, s));
  t.vt.onTitle = title => { t.title = title; renderTermTabs(); };
  el.addEventListener("mouseup", e => { if (window.getSelection().isCollapsed) $("#tin").focus(); termMouse(t, e, false); });
  el.addEventListener("mousedown", e => termMouse(t, e, true));
  el.addEventListener("wheel", e => termWheel(t, e), { passive: false });
  el.addEventListener("scroll", () => { if (T.cur === t) termCaret(); });
  T.list.push(t);
  termConnect(t);
  return t;
}
function termMouse(t, e, down) {
  const vt = t.vt;
  if (!vt.mouse || e.button > 2) return;
  const m = termMeasure(t), r = t.scrEl.getBoundingClientRect();
  const x = Math.max(1, Math.min(vt.cols, Math.floor((e.clientX - r.left) / m.w) + 1)), y = Math.max(1, Math.min(vt.rows, Math.floor((e.clientY - r.top) / m.h) + 1));
  if (vt.sgrMouse) termSend(t, `\x1b[<${e.button};${x};${y}${down ? "M" : "m"}`);
  else termSend(t, "\x1b[M" + String.fromCharCode(32 + (down ? e.button : 3), 32 + x, 32 + y));
  e.preventDefault();
}
function termWheel(t, e) {
  const vt = t.vt, up = e.deltaY < 0;
  if (vt.mouse && vt.sgrMouse) {
    const m = termMeasure(t), r = t.scrEl.getBoundingClientRect();
    const x = Math.max(1, Math.floor((e.clientX - r.left) / m.w) + 1), y = Math.max(1, Math.floor((e.clientY - r.top) / m.h) + 1);
    termSend(t, `\x1b[<${up ? 64 : 65};${x};${y}M`); e.preventDefault();
  } else if (vt.altL) {
    termSend(t, (vt.ckm ? (up ? "\x1bOA" : "\x1bOB") : (up ? "\x1b[A" : "\x1b[B")).repeat(3)); e.preventDefault();
  }
}
function termGone(id) {
  const t = T.list.find(x => x.id === id); if (!t) return;
  t.gone = true; if (t.ws) t.ws.close();
  t.el.remove();
  T.list = T.list.filter(x => x !== t);
  if (T.cur === t) termShow(T.list[T.list.length - 1] || null);
  if (!T.list.length && T.open) setTerm(false);
  renderTermTabs();
}
function termShow(t) {
  T.cur = t;
  for (const x of T.list) x.el.hidden = x !== t;
  renderTermTabs();
  if (t) { termFit(t); termQueue(t); setTimeout(() => $("#tin").focus(), 0); }
}
function renderTermTabs() {
  $("#ttabs").innerHTML = T.list.map(t => `<button class="ttab${t === T.cur ? " on" : ""}" data-tid="${esc(t.id)}" title="${esc(t.title || t.info.title)}">` +
    `<span>${esc(t.info.title)}</span><span class="x" data-tclose="${esc(t.id)}" title="Close terminal">${icon("close")}</span></button>`).join("");
}
async function termNew() {
  const info = await api("POST", "/pty", {});
  termShow(termAdd(info));
}
// A terminal on the paired PC: bash there, with the session's folder copied
// over and its changes brought back when it ends (nxsh's runner -t).
async function termPc() {
  let pc = null;
  try { pc = (await api("GET", "/runner")).find(p => p.connected); } catch (e) {}
  T.pc = pc ? pc.name : "";
  const b = $("#tpc");
  b.hidden = !T.pc;
  b.title = "Terminal on " + T.pc;
  b.setAttribute("aria-label", b.title);
}
async function termNewPc() {
  const cwd = (cur() && cur().cwd) || S.workspace || "/";
  const info = await api("POST", "/pty", { command: "runner", args: ["-t"], cwd, title: T.pc || "PC" });
  termShow(termAdd(info));
}
async function setTerm(open) {
  T.open = open;
  localStorage.setItem("oc.term", open ? "1" : "0");
  $("#termbtn").classList.toggle("on", open);
  $("#termp").hidden = !open || S.view !== "session";
  $("#termp").style.height = T.h + "px";
  if (open && S.view !== "session") setView("session");
  if (!open) { $("#tin").blur(); return; }
  if (!T.list.length) {
    try {
      for (const info of await api("GET", "/pty")) termAdd(info);
      if (!T.list.length) termAdd(await api("POST", "/pty", {}));
    } catch (e) { fail(e); return; }
  }
  termShow(T.cur && T.list.includes(T.cur) ? T.cur : T.list[0]);
}
// Keys as xterm sends them.
function termKey(e) {
  const t = T.cur; if (!t) return;
  if (e.ctrlKey && e.key === "`") { e.preventDefault(); setTerm(false); return; }
  e.stopPropagation();
  if (e.isComposing || e.keyCode === 229) return;
  const vt = t.vt, mod = (e.shiftKey ? 1 : 0) + (e.altKey ? 2 : 0) + (e.ctrlKey ? 4 : 0);
  const csi = (c, tilde) => tilde ? (mod ? `\x1b[${c};${mod + 1}~` : `\x1b[${c}~`) : (mod ? `\x1b[1;${mod + 1}${c}` : (vt.ckm ? "\x1bO" : "\x1b[") + c);
  const keys = { ArrowUp: () => csi("A"), ArrowDown: () => csi("B"), ArrowRight: () => csi("C"), ArrowLeft: () => csi("D"),
    Home: () => csi("H"), End: () => csi("F"), PageUp: () => csi(5, 1), PageDown: () => csi(6, 1), Insert: () => csi(2, 1), Delete: () => csi(3, 1),
    F1: () => "\x1bOP", F2: () => "\x1bOQ", F3: () => "\x1bOR", F4: () => "\x1bOS", F5: () => csi(15, 1), F6: () => csi(17, 1), F7: () => csi(18, 1),
    F8: () => csi(19, 1), F9: () => csi(20, 1), F10: () => csi(21, 1), F11: () => csi(23, 1), F12: () => csi(24, 1) };
  let s = null;
  if (e.ctrlKey && e.shiftKey && (e.key === "C" || e.key === "c")) { const sel = String(window.getSelection()); if (sel) copyText(sel); e.preventDefault(); return; }
  if (e.ctrlKey && e.shiftKey && (e.key === "V" || e.key === "v")) return;   // the paste event brings it
  if (e.metaKey) return;
  if (keys[e.key]) s = keys[e.key]();
  else if (e.key === "Enter") s = e.altKey ? "\x1b\r" : "\r";
  else if (e.key === "Backspace") s = e.ctrlKey ? "\x08" : e.altKey ? "\x1b\x7f" : "\x7f";
  else if (e.key === "Tab") s = e.shiftKey ? "\x1b[Z" : "\t";
  else if (e.key === "Escape") s = "\x1b";
  else if (e.ctrlKey && !e.altKey && e.key.length === 1) {
    const k = e.key.toLowerCase(), c = k.charCodeAt(0);
    if (c >= 97 && c <= 122) s = String.fromCharCode(c - 96);
    else s = { " ": "\x00", "@": "\x00", "[": "\x1b", "\\": "\x1c", "]": "\x1d", "^": "\x1e", "_": "\x1f", "?": "\x7f", "2": "\x00", "3": "\x1b", "4": "\x1c", "5": "\x1d", "6": "\x1e", "7": "\x1f", "8": "\x7f", "/": "\x1f" }[k] || null;
  } else if (e.altKey && !e.ctrlKey && e.key.length === 1) s = "\x1b" + e.key;
  if (s === null) return;
  e.preventDefault();
  termType(s);
}
// What the soft keys (Ctrl, Alt) do to the next key, then it goes out.
function termType(s) {
  const t = T.cur; if (!t) return;
  if (T.ctrl && s.length === 1) { const c = s.toLowerCase().charCodeAt(0); if (c >= 97 && c <= 122) s = String.fromCharCode(c - 96); else if (c === 32) s = "\x00"; }
  if (T.alt && s.length === 1) s = "\x1b" + s;
  if (T.ctrl || T.alt) { T.ctrl = T.alt = false; renderTermKeys(); }
  t.stick = true;
  termSend(t, s);
}
function renderTermKeys() {
  const ks = [["Esc", "\x1b"], ["Tab", "\t"], ["Ctrl", "ctrl"], ["Alt", "alt"], ["←", "\x1b[D"], ["↑", "\x1b[A"], ["↓", "\x1b[B"], ["→", "\x1b[C"], ["~", "~"], ["|", "|"], ["/", "/"], ["-", "-"]];
  $("#tkeys").innerHTML = ks.map(([l, k]) => `<button data-tk="${esc(k)}" class="${(k === "ctrl" && T.ctrl) || (k === "alt" && T.alt) ? "on" : ""}">${esc(l)}</button>`).join("");
}
function initTerm() {
  $("#tnew").innerHTML = icon("plus");
  $("#thide").innerHTML = icon("close");
  renderTermKeys();
  const tin = $("#tin");
  tin.addEventListener("keydown", termKey);
  tin.addEventListener("beforeinput", e => {
    if (e.isComposing) return;
    const ty = e.inputType;
    if (ty === "insertText" || ty === "insertReplacementText") termType(e.data || "");
    else if (ty === "insertLineBreak" || ty === "insertParagraph") termType("\r");
    else if (ty === "deleteContentBackward") termType("\x7f");
    else if (ty === "deleteContentForward") termType("\x1b[3~");
    else if (ty === "insertFromPaste") return;
    e.preventDefault();
  });
  tin.addEventListener("compositionend", e => { if (e.data) termType(e.data); tin.value = ""; });
  tin.addEventListener("input", () => { if (!tin.value) return; tin.value = ""; });
  tin.addEventListener("paste", e => {
    e.preventDefault();
    const t = T.cur; if (!t) return;
    const text = (e.clipboardData.getData("text/plain") || "").replace(/\r?\n/g, "\r");
    termSend(t, t.vt.paste ? "\x1b[200~" + text + "\x1b[201~" : text);
  });
  const redrawCursor = () => { if (T.cur) { T.cur.vt.mark(T.cur.vt.y); termQueue(T.cur); } };
  tin.addEventListener("focus", redrawCursor);
  tin.addEventListener("blur", redrawCursor);
  $("#tkeys").addEventListener("mousedown", e => e.preventDefault());
  $("#tkeys").addEventListener("click", e => {
    const b = e.target.closest("[data-tk]"); if (!b) return;
    const k = b.dataset.tk;
    if (k === "ctrl") { T.ctrl = !T.ctrl; renderTermKeys(); }
    else if (k === "alt") { T.alt = !T.alt; renderTermKeys(); }
    else termType(k);
    $("#tin").focus();
  });
  $("#tnew").onclick = () => termNew().catch(fail);
  $("#tpc").innerHTML = icon("monitor");
  $("#tpc").onclick = () => termNewPc().catch(fail);
  termPc();
  $("#thide").onclick = () => setTerm(false);
  $("#ttabs").addEventListener("click", e => {
    const x = e.target.closest("[data-tclose]");
    if (x) { e.stopPropagation(); api("DELETE", "/pty/" + x.dataset.tclose).catch(() => {}); termGone(x.dataset.tclose); return; }
    const b = e.target.closest("[data-tid]");
    if (b) termShow(T.list.find(t => t.id === b.dataset.tid));
  });
  $("#tdrag").addEventListener("pointerdown", e => {
    e.preventDefault();
    const y0 = e.clientY, h0 = $("#termp").offsetHeight;
    const move = ev => { T.h = Math.max(120, Math.min(window.innerHeight - 160, h0 - (ev.clientY - y0))); $("#termp").style.height = T.h + "px"; };
    const up = () => { document.removeEventListener("pointermove", move); document.removeEventListener("pointerup", up); localStorage.setItem("oc.termh", String(T.h)); termFit(T.cur); };
    document.addEventListener("pointermove", move); document.addEventListener("pointerup", up);
  });
  new ResizeObserver(() => { clearTimeout(T.fitTimer); T.fitTimer = setTimeout(() => termFit(T.cur), 60); }).observe($("#tbody"));
  if (T.open) setTerm(true);
}
