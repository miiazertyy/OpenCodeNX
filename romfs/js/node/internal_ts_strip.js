// Type stripping as Node 22 does it: amaro's "strip-only" mode, which blanks
// TypeScript's types out of the source so every line and column stays where
// it was, and refuses what has no JavaScript left once its types are gone
// (enums, namespaces with values, parameter properties, `import =`,
// `export =`, `<T>expr`).
//
// The rules of what is blanked, where a `;` or a `(` is written in so the
// JavaScript left means the same, and the errors, follow swc's fast strip
// as amaro 1.1.8 has it (Apache License 2.0, Copyright (c) swc contributors).
// The parser is written here: it reads JavaScript and TypeScript's syntax
// and records the edits as it goes, rolling them back with the tokens when
// it has to try a reading and give it up.
'use strict';

class ParseError {
  constructor(start, end, message, fatal = false) {
    this.start = start;
    this.end = end;
    this.message = message;
    this.fatal = fatal;
  }
}

// ── Characters ───────────────────────────────────────────────────────────────

const reIdStart = /[\p{ID_Start}$_]/u;
const reIdPart = /[\p{ID_Continue}$\u200c\u200d]/u;

function isIdStartCode(c) {
  if (c < 128) return (c >= 97 && c <= 122) || (c >= 65 && c <= 90) || c === 36 || c === 95;
  return reIdStart.test(String.fromCodePoint(c));
}
function isIdPartCode(c) {
  if (c < 128) return (c >= 97 && c <= 122) || (c >= 65 && c <= 90) || (c >= 48 && c <= 57) || c === 36 || c === 95;
  return reIdPart.test(String.fromCodePoint(c));
}
function isNewline(c) { return c === 10 || c === 13 || c === 0x2028 || c === 0x2029; }
function isWhite(c) {
  return c === 32 || c === 9 || c === 11 || c === 12 || c === 0xA0 || c === 0xFEFF || c === 0x1680 ||
    (c >= 0x2000 && c <= 0x200A) || c === 0x202F || c === 0x205F || c === 0x3000;
}
function hasNewline(s) { return /[\n\r\u2028\u2029]/.test(s); }

// Punctuators, longest first. `>` is always read alone, and `<` is never
// read with a `<` after it: the expression parser joins `>=`, `>>`, `>>=`,
// `>>>`, `>>>=`, `<<` and `<<=` back, so types can close `Array<Array<T>>`
// and open `F<<T>() => T>` one bracket at a time, as TypeScript rescans them.
const puncts = ['>>>=', '...', '===', '!==', '**=', '&&=', '||=', '??=',
  '=>', '==', '!=', '<=', '+=', '-=', '*=', '/=', '%=', '&=', '|=', '^=', '++', '--', '&&', '||', '??', '?.', '**',
  '{', '}', '(', ')', '[', ']', ';', ',', '<', '>', '+', '-', '*', '/', '%', '&', '|', '^', '!', '~', '?', ':', '=', '.', '@', '#'];

const keywords = new Set(['break', 'case', 'catch', 'class', 'const', 'continue', 'debugger', 'default', 'delete', 'do',
  'else', 'enum', 'export', 'extends', 'false', 'finally', 'for', 'function', 'if', 'import', 'in', 'instanceof', 'new',
  'null', 'return', 'super', 'switch', 'this', 'throw', 'true', 'try', 'typeof', 'var', 'void', 'while', 'with']);

// Words swc's lexer knows by name; any other identifier is an 'ident'.
const knownWords = new Set(['let', 'static', 'yield', 'await', 'async', 'of', 'as', 'from', 'type', 'get', 'set',
  'target', 'meta', 'implements', 'interface', 'package', 'private', 'protected', 'public', 'abstract', 'declare',
  'namespace', 'module', 'global', 'keyof', 'readonly', 'unique', 'infer', 'is', 'asserts', 'satisfies', 'override',
  'out', 'accessor', 'constructor', 'require', 'any', 'unknown', 'never', 'number', 'object', 'string', 'symbol',
  'boolean', 'bigint', 'undefined', 'intrinsic', 'using', 'assert', 'source', 'defer']);

const assignOps = new Set(['=', '+=', '-=', '*=', '/=', '%=', '**=', '<<=', '>>=', '>>>=', '&=', '|=', '^=', '&&=', '||=', '??=']);

const binaryPrec = {
  '??': 1, '||': 2, '&&': 3, '|': 4, '^': 5, '&': 6, '==': 7, '!=': 7, '===': 7, '!==': 7,
  '<': 8, '>': 8, '<=': 8, '>=': 8, 'instanceof': 8, 'in': 8, 'as': 8, 'satisfies': 8,
  '<<': 9, '>>': 9, '>>>': 9, '+': 10, '-': 10, '*': 11, '/': 11, '%': 11, '**': 12,
};

const modifierNames = new Set(['public', 'private', 'protected', 'readonly', 'static', 'abstract', 'override',
  'declare', 'accessor']);

// ── The parser ───────────────────────────────────────────────────────────────

class Parser {
  constructor(src) {
    this.src = src;
    this.pos = 0;
    this.tokens = [];     // every token read, as swc's captured token list
    this.reps = [];       // [start, end): blanked
    this.overs = [];      // [pos, char): written over one character
    this.unsup = [];      // { start, end, message }: refused in strip-only mode
    this.modErrs = [];    // `module X`: refused before anything else, wherever it is
    this.lastEnd = 0;
    this.inType = 0;
    this.noIn = false;
    this.inClassHeritage = false;
    this.disallowCond = false;
    this.inAmbient = false;
    this.inGen = false;
    this.inAsync = false;
    this.inFunction = false;
    if (src.startsWith('#!')) {
      let i = 2;
      while (i < src.length && !isNewline(src.charCodeAt(i))) i++;
      this.pos = i;
    }
    this.next();
  }

  // ── Tokens ──

  skipSpace() {
    let nl = false;
    const src = this.src;
    for (;;) {
      const c = src.charCodeAt(this.pos);
      if (c === 47) {
        const d = src.charCodeAt(this.pos + 1);
        if (d === 47) {
          this.pos += 2;
          while (this.pos < src.length && !isNewline(src.charCodeAt(this.pos))) this.pos++;
          continue;
        }
        if (d === 42) {
          const end = src.indexOf('*/', this.pos + 2);
          if (end === -1) throw new ParseError(src.length, src.length, 'Unterminated block comment');
          if (hasNewline(src.slice(this.pos, end))) nl = true;
          this.pos = end + 2;
          continue;
        }
        return nl;
      }
      if (isNewline(c)) { nl = true; this.pos++; continue; }
      if (isWhite(c)) { this.pos++; continue; }
      return nl;
    }
  }

  // Reads the token at this.pos; `/` is division here, the expression
  // parser reads it again as a regular expression where one can start.
  next() {
    this.lastEnd = this.tokens.length ? this.tok.end : 0;
    const nl = this.skipSpace();
    const start = this.pos;
    const tok = this.readToken();
    tok.start = start;
    tok.end = this.pos;
    tok.nl = nl;
    this.tok = tok;
    this.tokens.push(tok);
    return tok;
  }

  readToken() {
    const src = this.src;
    if (this.pos >= src.length) return { type: 'eof', value: '' };
    const c = src.charCodeAt(this.pos);
    if (isIdStartCode(c) || c === 92 || (c >= 0xD800 && c <= 0xDBFF && isIdStartCode(src.codePointAt(this.pos)))) {
      const { name, escaped } = this.readWord();
      return { type: 'name', value: name, escaped };
    }
    if (c >= 48 && c <= 57) return this.readNumber();
    if (c === 46 && src.charCodeAt(this.pos + 1) >= 48 && src.charCodeAt(this.pos + 1) <= 57) return this.readNumber();
    if (c === 34 || c === 39) return this.readString(c);
    if (c === 96) return this.readTemplate(true);
    if (c === 35 && this.pos + 1 < src.length) {
      const d = src.codePointAt(this.pos + 1);
      if (isIdStartCode(d) || d === 92) {
        this.pos++;
        const { name } = this.readWord();
        return { type: 'private', value: name };
      }
    }
    if (c === 62) { this.pos++; return { type: 'punct', value: '>' }; }
    for (const p of puncts) {
      if (src.startsWith(p, this.pos)) {
        if (p === '?.' && src.charCodeAt(this.pos + 2) >= 48 && src.charCodeAt(this.pos + 2) <= 57) continue;
        this.pos += p.length;
        return { type: 'punct', value: p };
      }
    }
    throw new ParseError(this.pos, this.pos + 1, `Unexpected character '${String.fromCodePoint(src.codePointAt(this.pos))}'`);
  }

  readWord() {
    const src = this.src;
    let name = '';
    let escaped = false;
    let first = true;
    for (;;) {
      const c = src.codePointAt(this.pos);
      if (c === 92) {
        escaped = true;
        if (src.charCodeAt(this.pos + 1) !== 117) throw new ParseError(this.pos, this.pos + 1, 'Invalid escape in identifier');
        this.pos += 2;
        let code;
        if (src.charCodeAt(this.pos) === 123) {
          const end = src.indexOf('}', this.pos);
          code = parseInt(src.slice(this.pos + 1, end), 16);
          this.pos = end + 1;
        } else {
          code = parseInt(src.slice(this.pos, this.pos + 4), 16);
          this.pos += 4;
        }
        name += String.fromCodePoint(code);
      } else if (c !== undefined && (first ? isIdStartCode(c) : isIdPartCode(c))) {
        const ch = String.fromCodePoint(c);
        name += ch;
        this.pos += ch.length;
      } else {
        break;
      }
      first = false;
    }
    return { name, escaped };
  }

  readNumber() {
    const src = this.src;
    const start = this.pos;
    const c = src.charCodeAt(this.pos);
    const d = src[this.pos + 1];
    let bigint = false;
    if (c === 48 && d && 'xXoObB'.includes(d)) {
      this.pos += 2;
      while (/[0-9a-fA-F_]/.test(src[this.pos] || '')) this.pos++;
      if (src[this.pos] === 'n') { this.pos++; bigint = true; }
    } else {
      while (/[0-9_]/.test(src[this.pos] || '')) this.pos++;
      if (src[this.pos] === 'n') {
        this.pos++;
        bigint = true;
      } else {
        if (src[this.pos] === '.') {
          this.pos++;
          while (/[0-9_]/.test(src[this.pos] || '')) this.pos++;
        }
        if (src[this.pos] === 'e' || src[this.pos] === 'E') {
          this.pos++;
          if (src[this.pos] === '+' || src[this.pos] === '-') this.pos++;
          while (/[0-9_]/.test(src[this.pos] || '')) this.pos++;
        }
      }
    }
    if (this.pos < src.length && isIdStartCode(src.codePointAt(this.pos))) {
      throw new ParseError(this.pos, this.pos + 1, 'Identifier cannot follow number');
    }
    return { type: bigint ? 'bigint' : 'num', value: src.slice(start, this.pos) };
  }

  readString(quote) {
    const src = this.src;
    const start = this.pos++;
    for (;;) {
      if (this.pos >= src.length) throw new ParseError(start, src.length, 'Unterminated string constant');
      const c = src.charCodeAt(this.pos);
      if (c === quote) { this.pos++; break; }
      if (c === 92) { this.pos += 2; if (src.charCodeAt(this.pos - 1) === 13 && src.charCodeAt(this.pos) === 10) this.pos++; continue; }
      if (c === 10 || c === 13) throw new ParseError(start, this.pos, 'Unterminated string constant');
      this.pos++;
    }
    return { type: 'string', value: src.slice(start, this.pos) };
  }

  // From a backtick (head) or from the `}` that ends a substitution.
  readTemplate(head) {
    const src = this.src;
    const start = this.pos++;
    for (;;) {
      if (this.pos >= src.length) throw new ParseError(start, src.length, 'Unterminated template');
      const c = src.charCodeAt(this.pos);
      if (c === 96) { this.pos++; return { type: 'template', head, tail: true, noSubst: head }; }
      if (c === 36 && src.charCodeAt(this.pos + 1) === 123) { this.pos += 2; return { type: 'template', head, tail: false, noSubst: false }; }
      if (c === 92) { this.pos += 2; continue; }
      this.pos++;
    }
  }

  readRegex() {
    // the current token is `/` or `/=`: read it again as a regular expression
    const src = this.src;
    const start = this.tok.start;
    this.pos = start + 1;
    let inClass = false;
    for (;;) {
      if (this.pos >= src.length || isNewline(src.charCodeAt(this.pos))) throw new ParseError(start, this.pos, 'Unterminated regexp literal');
      const c = src[this.pos];
      if (c === '\\') { this.pos += 2; continue; }
      if (c === '[') inClass = true;
      else if (c === ']') inClass = false;
      else if (c === '/' && !inClass) break;
      this.pos++;
    }
    this.pos++;
    while (this.pos < src.length && isIdPartCode(src.codePointAt(this.pos))) this.pos++;
    Object.assign(this.tok, { type: 'regex', value: src.slice(start, this.pos), end: this.pos });
  }

  continueTemplate() {
    // the current token is the `}` that ends a substitution
    this.pos = this.tok.start;
    const t = this.readTemplate(false);
    Object.assign(this.tok, t, { end: this.pos });
  }

  snapshot() {
    return {
      pos: this.pos, tok: { ...this.tok }, n: this.tokens.length, lastEnd: this.lastEnd,
      reps: this.reps.length, overs: this.overs.length, unsup: this.unsup.length, modErrs: this.modErrs.length,
      inType: this.inType, noIn: this.noIn, inGen: this.inGen, inAsync: this.inAsync, inFunction: this.inFunction,
    };
  }

  restore(s) {
    this.pos = s.pos;
    this.tokens.length = s.n;
    this.tok = this.tokens[s.n - 1] = s.tok;
    this.lastEnd = s.lastEnd;
    this.reps.length = s.reps;
    this.overs.length = s.overs;
    this.unsup.length = s.unsup;
    this.modErrs.length = s.modErrs;
    this.inType = s.inType;
    this.noIn = s.noIn;
    this.inGen = s.inGen;
    this.inAsync = s.inAsync;
    this.inFunction = s.inFunction;
  }

  // Runs fn; on a parse error or a false result, puts everything back.
  tryParse(fn) {
    const s = this.snapshot();
    try {
      const r = fn();
      if (r === false) { this.restore(s); return false; }
      return r === undefined ? true : r;
    } catch (e) {
      if (!(e instanceof ParseError) || e.fatal) throw e;
      this.restore(s);
      return false;
    }
  }

  // Runs fn and puts everything back, whatever it read: its result, or
  // false on a parse error.
  lookahead(fn) {
    const s = this.snapshot();
    try {
      return fn();
    } catch (e) {
      if (!(e instanceof ParseError) || e.fatal) throw e;
      return false;
    } finally {
      this.restore(s);
    }
  }

  // The token after the current one, without moving.
  peek(n = 1) {
    const s = this.snapshot();
    let t;
    try {
      for (let i = 0; i < n; i++) this.next();
      t = this.tok;
    } catch (e) {
      if (!(e instanceof ParseError)) throw e;
      t = { type: 'eof', value: '', nl: false };
    }
    this.restore(s);
    return t;
  }

  // ── Small helpers ──

  is(p) { return this.tok.type === 'punct' && this.tok.value === p; }
  isName(n) { return this.tok.type === 'name' && this.tok.value === n && !this.tok.escaped; }
  isIdent() { return this.tok.type === 'name' && (!keywords.has(this.tok.value) || this.tok.escaped); }
  eat(p) { if (this.is(p)) { this.next(); return true; } return false; }
  eatName(n) { if (this.isName(n)) { this.next(); return true; } return false; }

  tokText(t = this.tok) {
    if (t.type === 'eof') return '<eof>';
    return this.src.slice(t.start, t.end);
  }

  // A token as swc names it in "Expected 'x', got 'y'".
  tokName(t = this.tok) {
    switch (t.type) {
      case 'eof': return '<eof>';
      case 'name': return keywords.has(t.value) || knownWords.has(t.value) ? t.value : 'ident';
      case 'string': return 'string literal';
      case 'num': return 'numeric literal';
      case 'bigint': return 'bigint literal';
      case 'template': return '`';
      case 'private': return '#';
      case 'regex': return 'regexp literal';
      default: return this.tokText(t);
    }
  }

  unexpected(t = this.tok) {
    if (t.type === 'eof') throw new ParseError(t.start, t.end, 'Unexpected eof');
    throw new ParseError(t.start, t.end, `Unexpected token \`${this.tokText(t)}\`. Expected identifier, string literal, numeric literal or [ for the computed key`);
  }

  expect(p) {
    if (this.is(p)) { this.next(); return; }
    throw new ParseError(this.tok.start, this.tok.end, `Expected '${p}', got '${this.tokName()}'`);
  }

  expectGt() {
    // `>` closing type parameters or arguments
    if (this.is('>')) { this.next(); return; }
    this.expect('>');
  }

  canInsertSemicolon() {
    return this.tok.type === 'eof' || this.is('}') || this.tok.nl;
  }

  semicolon(declaration = false) {
    if (this.eat(';')) return;
    if (this.canInsertSemicolon()) return;
    throw new ParseError(this.tok.start, this.tok.end, declaration ? 'Expected a semicolon' : `Expected ';', '}' or <eof>`);
  }

  blank(start, end) { if (start < end) this.reps.push([start, end]); }
  over(pos, ch) { this.overs.push([pos, ch]); }
  unsupported(start, end, message) { this.unsup.push({ start, end, message }); }

  tokIndexAt(pos) {
    // index of the token starting at pos, or of the first one after it
    let lo = 0, hi = this.tokens.length;
    while (lo < hi) {
      const mid = (lo + hi) >> 1;
      if (this.tokens[mid].start < pos) lo = mid + 1; else hi = mid;
    }
    return lo;
  }

  // An erased statement: blank it, and write a `;` where the next line
  // would otherwise run on into what came before.
  eraseStatement(start, end, startIndex) {
    this.blank(start, end);
    this.fixAsi(start, startIndex);
  }

  fixAsi(start, startIndex) {
    if (startIndex === 0) return;
    const prev = this.tokens[startIndex - 1];
    const next = this.tok;
    if (next.type === 'eof' || !next.nl) return;
    const hazard = (next.type === 'punct' && ['(', '[', '+', '-', '/', '/='].includes(next.value)) ||
      (next.type === 'template' && next.noSubst) || next.type === 'regex';
    if (!hazard) return;
    if (prev.type === 'punct' && prev.value === ';') return;
    this.over(start, ';');
  }

  // ── Programs and statements ──

  parseProgram() {
    while (this.tok.type !== 'eof') this.parseStatement(true);
  }

  // Returns { start, end, tsDeclare } for the statement read.
  parseStatement(topLevel = false) {
    const start = this.tok.start;
    const startIndex = this.tokens.length - 1;
    const t = this.tok;

    if (t.type === 'punct') {
      switch (t.value) {
        case '{': this.parseBlock(); return { start, end: this.lastEnd };
        case ';': this.next(); return { start, end: this.lastEnd };
        case '@': {
          const decorators = this.parseDecorators();
          if (this.isName('export')) return this.parseExport(start, startIndex, decorators);
          if (this.isName('class') || (this.isName('abstract') && this.peek().value === 'class')) {
            this.parseClass(true, start, decorators);
            return { start, end: this.lastEnd };
          }
          this.unexpected();
        }
      }
    }

    if (t.type === 'name' && !t.escaped) {
      switch (t.value) {
        case 'var': case 'const': {
          if (t.value === 'const' && this.peek().value === 'enum' && !this.peek().nl) {
            return this.parseEnum(start, startIndex, false);
          }
          this.parseVarStatement();
          return { start, end: this.lastEnd };
        }
        case 'let': {
          const p = this.peek();
          if (p.type === 'name' || (p.type === 'punct' && (p.value === '[' || p.value === '{'))) {
            this.parseVarStatement();
            return { start, end: this.lastEnd };
          }
          break;
        }
        case 'using': case 'await':
          if (this.isUsingDeclaration()) {
            if (t.value === 'await') this.next();
            this.parseVarStatement();
            return { start, end: this.lastEnd };
          }
          break;
        case 'function':
          return this.eraseIfBodyless(this.parseFunctionStatement(start, startIndex, false, false), startIndex);
        case 'async': {
          const p = this.peek();
          if (p.type === 'name' && p.value === 'function' && !p.nl) {
            this.next();
            return this.eraseIfBodyless(this.parseFunctionStatement(start, startIndex, true, false), startIndex);
          }
          break;
        }
        case 'class':
          this.parseClass(true, start, []);
          return { start, end: this.lastEnd };
        case 'if': {
          this.next();
          this.expect('(');
          this.parseExpression();
          this.expect(')');
          this.parseRequiredStatement();
          if (this.eatName('else')) this.parseRequiredStatement();
          return { start, end: this.lastEnd };
        }
        case 'for': return this.parseFor(start);
        case 'while': {
          this.next();
          this.expect('(');
          this.parseExpression();
          this.expect(')');
          this.parseRequiredStatement();
          return { start, end: this.lastEnd };
        }
        case 'do': {
          this.next();
          this.parseRequiredStatement();
          if (!this.eatName('while')) this.expect('while');
          this.expect('(');
          this.parseExpression();
          this.expect(')');
          this.eat(';');
          return { start, end: this.lastEnd };
        }
        case 'return': case 'throw': {
          const kw = t.value;
          this.next();
          if (kw === 'throw' && this.tok.nl) throw new ParseError(this.tok.start, this.tok.end, "LineBreak cannot follow 'throw'");
          if (kw === 'throw' || !(this.is(';') || this.canInsertSemicolon())) {
            const arg = this.parseExpression();
            this.fixArrowAfterKeyword(arg);
          }
          this.semicolon();
          if (kw === 'return' && !this.inFunction) throw new ParseError(start, this.lastEnd, 'Return statement is not allowed here');
          return { start, end: this.lastEnd };
        }
        case 'break': case 'continue': {
          this.next();
          if (this.isIdent() && !this.tok.nl) this.next();
          this.semicolon();
          return { start, end: this.lastEnd };
        }
        case 'switch': {
          this.next();
          this.expect('(');
          this.parseExpression();
          this.expect(')');
          this.expect('{');
          while (!this.is('}')) {
            if (this.eatName('case')) this.parseExpression();
            else if (!this.eatName('default')) this.unexpected();
            this.expect(':');
            while (!this.is('}') && !this.isName('case') && !this.isName('default')) this.parseStatement();
          }
          this.next();
          return { start, end: this.lastEnd };
        }
        case 'try': {
          this.next();
          this.parseBlock();
          const handled = this.isName('catch') || this.isName('finally');
          if (this.eatName('catch')) {
            if (this.eat('(')) {
              this.parseBindingTarget();
              if (this.is(':')) this.parseTypeAnnotation();
              this.expect(')');
            }
            this.parseBlock();
          }
          if (this.eatName('finally')) this.parseBlock();
          if (!handled) throw new ParseError(this.tok.start, this.tok.end, 'Expected a semicolon');
          return { start, end: this.lastEnd };
        }
        case 'debugger': this.next(); this.semicolon(); return { start, end: this.lastEnd };
        case 'with': {
          this.next();
          this.expect('(');
          this.parseExpression();
          this.expect(')');
          this.parseRequiredStatement();
          return { start, end: this.lastEnd };
        }
        case 'import': {
          const p = this.peek();
          if (!(p.type === 'punct' && (p.value === '(' || p.value === '.'))) return this.parseImport(start, startIndex);
          break;
        }
        case 'export': return this.parseExport(start, startIndex, []);
        case 'enum': return this.parseEnum(start, startIndex, false);
        case 'interface': case 'type': {
          const p = this.peek();
          if (p.type === 'name' && !p.nl && (t.value === 'interface' || !keywords.has(p.value) || p.escaped)) {
            if (t.value === 'interface') this.parseInterface();
            else this.parseTypeAlias();
            this.eraseStatement(start, this.lastEnd, startIndex);
            return { start, end: this.lastEnd, tsDeclare: true, erased: true, uninstantiated: true };
          }
          break;
        }
        case 'declare': {
          const p = this.peek();
          if (!p.nl && p.type === 'name') return this.parseDeclare(start, startIndex);
          break;
        }
        case 'abstract': {
          const p = this.peek();
          if (!p.nl && p.type === 'name' && p.value === 'class') {
            this.parseClass(true, start, []);
            return { start, end: this.lastEnd };
          }
          break;
        }
        case 'namespace': case 'module': {
          const p = this.peek();
          if (!p.nl && (p.type === 'name' || (t.value === 'module' && p.type === 'string'))) {
            return this.parseModuleDecl(start, startIndex, false, false);
          }
          break;
        }
        case 'global': {
          // global { } (in a declared module)
          const p = this.peek();
          if (!p.nl && p.type === 'punct' && p.value === '{') return this.parseModuleDecl(start, startIndex, false, false);
          break;
        }
      }

      // a label
      if (this.isIdent()) {
        const p = this.peek();
        if (p.type === 'punct' && p.value === ':') {
          this.next();
          this.next();
          this.parseStatement();
          return { start, end: this.lastEnd };
        }
      }
    }

    // an expression statement
    this.parseExpression();
    this.semicolon();
    return { start, end: this.lastEnd };
  }

  // using x = ..., await using x = ...
  isUsingDeclaration() {
    let n = 1;
    if (this.isName('await')) {
      const u = this.peek();
      if (u.nl || u.type !== 'name' || u.value !== 'using') return false;
      n = 2;
    }
    const p = this.peek(n);
    return !p.nl && p.type === 'name' && (!keywords.has(p.value) || p.escaped);
  }

  // An overload: blanked whole, with what is in it.
  eraseIfBodyless(r, startIndex) {
    if (!r.bodyless) return r;
    this.dropEditsFrom(r.start);
    this.eraseStatement(r.start, r.end, startIndex);
    return { start: r.start, end: r.end, tsDeclare: true, erased: true };
  }

  // The body of if, for, while, do: an erased declaration leaves a `;`.
  parseRequiredStatement() {
    const s = this.parseStatement();
    if (s.tsDeclare) this.over(s.start, ';');
    return s;
  }

  parseBlock() {
    this.expect('{');
    while (!this.is('}')) {
      if (this.tok.type === 'eof') this.expect('}');
      this.parseStatement();
    }
    this.next();
  }

  parseDecorators() {
    const list = [];
    while (this.is('@')) {
      const start = this.tok.start;
      this.next();
      if (this.eat('(')) {
        this.parseExpression();
        this.expect(')');
      } else {
        this.parseIdentName();
        while (this.eat('.')) this.parseIdentName();
        if (this.is('<')) this.tryTypeArgumentsInExpression();
        if (this.is('(')) this.parseArguments();
      }
      list.push({ start, end: this.lastEnd });
    }
    return list;
  }

  parseIdentName() {
    if (this.tok.type !== 'name') throw new ParseError(this.tok.start, this.tok.end, 'Expected ident');
    this.next();
  }

  parseVarStatement(declare = false) {
    const kind = this.tok.value;
    this.next();
    this.parseVarDeclarations(declare, false, kind);
    this.semicolon(true);
  }

  parseVarDeclarations(declare, inFor = false, kind = 'var') {
    for (;;) {
      const id = this.tok;
      const isIdentTarget = this.isIdent();
      if (id.type === 'name' && id.value === 'let' && !id.escaped && kind !== 'var') {
        throw new ParseError(id.start, id.end, 'Unexpected token `let`. Expected let is reserved in const, let, class declaration');
      }
      this.parseBindingTarget();
      const target = { start: id.start, end: this.lastEnd, pattern: !isIdentTarget && id.type === 'punct' };
      if (this.is('!') && isIdentTarget && !this.tok.nl) {
        // let n!: number
        this.blank(this.tok.start, this.tok.end);
        this.next();
      }
      if (this.is(':')) this.parseTypeAnnotation();
      if (this.eat('=')) {
        const saved = this.noIn;
        this.noIn = inFor;
        this.parseAssign();
        this.noIn = saved;
      } else if (!declare && !this.inAmbient && !(inFor && (this.isName('of') || this.isName('in')))) {
        if (target.pattern) throw new ParseError(target.start, target.end, 'Destructuring bindings require initializers');
        if (kind === 'const') throw new ParseError(target.start, target.end, "'const' declarations must be initialized");
      }
      if (!this.eat(',')) break;
    }
  }

  parseFor(start) {
    this.next();
    if (this.isName('await')) this.next();
    this.expect('(');
    if (this.is(';')) {
      // no init
    } else if (this.isName('var') || this.isName('const') || (this.isName('let') && (() => {
      const p = this.peek();
      return p.type === 'name' || (p.type === 'punct' && (p.value === '[' || p.value === '{'));
    })()) || ((this.isName('using') || this.isName('await')) && this.isUsingDeclaration() &&
              !(this.isName('using') && this.peek().value === 'of' && this.peek(2).type !== 'punct'))) {
      if (this.isName('await')) this.next();
      const kind = this.tok.value;
      this.next();
      this.parseVarDeclarations(false, true, kind);
    } else {
      const saved = this.noIn;
      this.noIn = true;
      this.parseExpression();
      this.noIn = saved;
    }
    if (this.isName('of') || this.isName('in')) {
      this.next();
      if (this.isName('of')) this.parseAssign(); else this.parseExpression();
      // `of` takes an assignment expression; `in` an expression
    } else {
      this.expect(';');
      if (!this.is(';')) this.parseExpression();
      this.expect(';');
      if (!this.is(')')) this.parseExpression();
    }
    this.expect(')');
    this.parseRequiredStatement();
    return { start, end: this.lastEnd };
  }

  // `function`: a declaration, or an overload when it has no body.
  parseFunctionStatement(start, startIndex, isAsync, declare, anonymous = false) {
    this.next(); // function
    const gen = this.eat('*');
    if (this.tok.type === 'name') this.next();
    else if (!anonymous) throw new ParseError(this.tok.start, this.tok.end, 'Expected ident');
    const hasBody = this.parseFunctionRest(true, gen, isAsync);
    if (!hasBody || declare) {
      return { start, end: this.lastEnd, bodyless: true };
    }
    return { start, end: this.lastEnd };
  }

  // Type parameters, parameters, return type and body (or `;` for an
  // overload). Returns whether there was a body.
  parseFunctionRest(allowBodyless, isGen = false, isAsync = false) {
    if (this.is('<')) this.parseTypeParameters(true);
    this.parseParams();
    if (this.is(':')) this.parseReturnTypeAnnotation();
    if (this.is('{')) {
      this.parseFunctionBody(isGen, isAsync);
      return true;
    }
    if (!allowBodyless) this.expect('{');
    this.semicolon();
    return false;
  }

  // `yield` is an operator in a generator's body only, `await` always is
  // in an async one, and `return` is allowed in a function's.
  parseFunctionBody(isGen = false, isAsync = false, isFunction = true) {
    const saved = [this.noIn, this.inGen, this.inAsync, this.inFunction];
    this.noIn = false;
    this.inGen = isGen;
    this.inAsync = isAsync;
    this.inFunction = isFunction;
    this.parseBlock();
    [this.noIn, this.inGen, this.inAsync, this.inFunction] = saved;
  }

  // ( params ): the first, if `this`, is blanked with its comma.
  parseParams(isConstructor = false) {
    this.expect('(');
    let first = true;
    while (!this.is(')')) {
      const pstart = this.tok.start;
      if (this.is('@')) this.parseDecorators();
      const mstart = this.tok.start;
      let isProp = false;
      if (isConstructor) {
        while (this.tok.type === 'name' && ['public', 'private', 'protected', 'readonly', 'override'].includes(this.tok.value) &&
               !this.tok.escaped) {
          const p = this.peek();
          if (p.nl || !(p.type === 'name' || (p.type === 'punct' && (p.value === '{' || p.value === '[' || p.value === '...')))) break;
          this.next();
          isProp = true;
        }
      }
      void mstart;
      if (first && this.isName('this')) {
        this.next();
        if (this.is(':')) this.parseTypeAnnotation();
        let end = this.lastEnd;
        if (this.is(',')) { end = this.tok.end; this.next(); } else if (!this.is(')')) this.expect(')');
        this.blank(pstart, end);
        first = false;
        continue;
      }
      first = false;
      const bstart = this.tok.start;
      if (this.eat('...')) {
        this.parseBindingTarget();
        if (this.is('?')) { this.blank(this.tok.start, this.tok.end); this.next(); }
        if (this.is(':')) this.parseTypeAnnotation();
      } else {
        this.parseBindingTarget();
        if (this.is('?')) { this.blank(this.tok.start, this.tok.end); this.next(); }
        if (this.is(':')) this.parseTypeAnnotation();
        if (this.eat('=')) this.parseAssign();
      }
      if (isProp) this.unsupported(bstart, this.lastEnd, 'TypeScript parameter property is not supported in strip-only mode');
      if (!this.is(')')) this.expect(',');
    }
    this.next();
  }

  // An identifier, or an object or array pattern.
  parseBindingTarget() {
    if (this.is('[')) {
      this.next();
      while (!this.is(']')) {
        if (this.is(',')) { this.next(); continue; }
        if (this.eat('...')) { this.parseBindingTarget(); }
        else {
          this.parseBindingTarget();
          if (this.eat('=')) this.parseAssign();
        }
        if (!this.is(']')) this.expect(',');
      }
      this.next();
      return;
    }
    if (this.is('{')) {
      this.next();
      while (!this.is('}')) {
        if (this.eat('...')) {
          this.parseBindingTarget();
        } else {
          let shorthand = this.tok.type === 'name';
          if (this.is('[')) {
            shorthand = false;
            this.next();
            this.parseAssign();
            this.expect(']');
          } else if (this.tok.type === 'name' || this.tok.type === 'string' || this.tok.type === 'num' || this.tok.type === 'bigint') {
            this.next();
          } else {
            this.unexpected();
          }
          if (this.eat(':')) this.parseBindingTarget();
          else if (!shorthand) this.expect(':');
          if (this.eat('=')) this.parseAssign();
        }
        if (!this.is('}')) this.expect(',');
      }
      this.next();
      return;
    }
    if (this.tok.type === 'name') { this.next(); return; }
    throw new ParseError(this.tok.start, this.tok.end, this.tok.type === 'eof' ? 'Unexpected eof' :
      `Unexpected token \`${this.tokText()}\`. Expected yield, an identifier, [ or {`);
  }

  // ── TypeScript declarations ──

  parseInterface() {
    this.next(); // interface
    this.parseIdentName();
    if (this.is('<')) this.parseTypeParameters(false);
    if (this.eatName('extends')) {
      do { this.parseTypeReferenceLike(); } while (this.eat(','));
    }
    this.parseTypeMembers();
  }

  parseTypeAlias() {
    this.next(); // type
    this.parseIdentName();
    if (this.is('<')) this.parseTypeParameters(false);
    this.expect('=');
    this.parseType();
    this.semicolon();
  }

  parseEnum(start, startIndex, declare) {
    if (this.isName('const')) this.next();
    this.next(); // enum
    this.parseIdentName();
    this.expect('{');
    while (!this.is('}')) {
      if (this.tok.type === 'name' || this.tok.type === 'string') this.next();
      else if (this.is('[')) { this.next(); this.parseAssign(); this.expect(']'); }
      else this.unexpected();
      if (this.eat('=')) this.parseAssign();
      if (!this.is('}')) this.expect(',');
    }
    this.next();
    if (declare) return { start, end: this.lastEnd, tsDeclare: true };
    this.unsupported(start, this.lastEnd, 'TypeScript enum is not supported in strip-only mode');
    return { start, end: this.lastEnd };
  }

  // `declare` var, function, class, enum, namespace, module, global.
  // In a declaration nothing needs a value: `declare const x: T`.
  parseDeclare(start, startIndex) {
    const saved = this.inAmbient;
    this.inAmbient = true;
    try {
      return this.parseDeclareInner(start, startIndex);
    } finally {
      this.inAmbient = saved;
    }
  }

  parseDeclareInner(start, startIndex) {
    const s = this.snapshot();
    this.next(); // declare
    const t = this.tok;
    let r;
    let uninstantiated = false;
    if (this.isName('var') || this.isName('let') || this.isName('const')) {
      if (this.isName('const') && this.peek().value === 'enum') {
        r = this.parseEnum(start, startIndex, true);
      } else {
        this.parseVarStatement(true);
      }
    } else if (this.isName('function')) {
      this.parseFunctionStatement(start, startIndex, false, true);
    } else if (this.isName('async') && this.peek().value === 'function') {
      this.next();
      this.parseFunctionStatement(start, startIndex, true, true);
    } else if (this.isName('class') || (this.isName('abstract') && this.peek().value === 'class')) {
      this.parseClass(true, start, [], true);
    } else if (this.isName('enum')) {
      r = this.parseEnum(start, startIndex, true);
    } else if (this.isName('namespace') || this.isName('module') || this.isName('global')) {
      return this.parseModuleDecl(start, startIndex, true, false, t);
    } else if (this.isName('interface')) {
      this.parseInterface();
      uninstantiated = true;
    } else if (this.isName('type')) {
      this.parseTypeAlias();
      uninstantiated = true;
    } else {
      // `declare` is an identifier
      this.restore(s);
      this.parseExpression();
      this.semicolon();
      return { start, end: this.lastEnd };
    }
    void r;
    // nothing inside an erased declaration is refused or edited
    this.unsup.length = s.unsup;
    this.reps.length = s.reps;
    this.overs.length = s.overs;
    this.eraseStatement(start, this.lastEnd, startIndex);
    return { start, end: this.lastEnd, tsDeclare: true, erased: true, uninstantiated };
  }

  // namespace A.B { } / module A { } / module "x" { } / global { }: erased
  // when declared, named by a string, or holding nothing but types; refused
  // otherwise. `uninstantiated` is swc's: a body of interfaces, type
  // aliases and such namespaces only.
  parseModuleDecl(start, startIndex, declare, exported, declareTok) {
    const s0 = this.snapshot();
    const kw = this.tok;
    const kwIsModule = kw.value === 'module';
    const global = kw.value === 'global';
    this.next();
    let stringName = false;
    let idEnd;
    if (global) {
      idEnd = this.lastEnd;
    } else if (this.tok.type === 'string') {
      stringName = true;
      this.next();
      idEnd = this.lastEnd;
    } else {
      this.parseIdentName();
      idEnd = this.lastEnd;
      while (this.eat('.')) this.parseIdentName();
    }
    if (kwIsModule && !stringName) {
      this.modErrs.push({ start: kw.start, end: idEnd, message: '`module` keyword is not supported. Use `namespace` instead.' });
    }
    let uninstantiated = false;
    if (this.is('{')) {
      const saved = this.inAmbient;
      if (stringName || global) this.inAmbient = true;
      try {
        uninstantiated = this.parseModuleBlock();
      } finally {
        this.inAmbient = saved;
      }
    } else {
      this.semicolon();
    }
    void declareTok;
    const tsDeclare = declare || stringName;
    if (tsDeclare || uninstantiated) {
      // erased whole: what is inside is neither refused nor edited
      this.unsup.length = s0.unsup;
      this.reps.length = s0.reps;
      this.overs.length = s0.overs;
      if (!exported) this.eraseStatement(start, this.lastEnd, startIndex);
      return { start, end: this.lastEnd, tsDeclare, erased: true, uninstantiated };
    }
    this.unsupported(start, this.lastEnd, 'TypeScript namespace declaration is not supported in strip-only mode');
    return { start, end: this.lastEnd };
  }

  // { ... } of a namespace; returns whether nothing in it has a value.
  parseModuleBlock() {
    this.expect('{');
    let uninstantiated = true;
    while (!this.is('}')) {
      if (this.tok.type === 'eof') this.expect('}');
      const r = this.parseStatement(true);
      if (!r.uninstantiated) uninstantiated = false;
    }
    this.next();
    return uninstantiated;
  }

  // ── Imports and exports ──

  parseImport(start, startIndex) {
    this.next(); // import
    if (this.tok.type === 'string') {
      this.next();
      this.parseImportAttributes();
      this.semicolon();
      return { start, end: this.lastEnd };
    }
    let typeOnly = false;
    if (this.isName('type')) {
      const p = this.peek();
      // `import type X from`, `import type { }`, `import type * as`, but not `import type from 'x'`
      if ((p.type === 'punct' && (p.value === '{' || p.value === '*')) ||
          (p.type === 'name' && !(p.value === 'from' && this.peek(2).type === 'string'))) {
        typeOnly = true;
        this.next();
      }
    }
    // import x = require('y') / import x = A.B
    if (this.tok.type === 'name' && !this.isName('from') || (this.isName('from') && this.peek().value === '=')) {
      const p = this.peek();
      if (p.type === 'punct' && p.value === '=') {
        this.next();
        this.next();
        if (this.isName('require') && this.peek().value === '(') {
          this.next(); this.next();
          if (this.tok.type !== 'string') this.unexpected();
          this.next();
          this.expect(')');
        } else {
          this.parseIdentName();
          while (this.eat('.')) this.parseIdentName();
        }
        this.semicolon();
        if (typeOnly) {
          this.eraseStatement(start, this.lastEnd, startIndex);
          return { start, end: this.lastEnd, erased: true };
        }
        this.unsupported(start, this.lastEnd, 'TypeScript import equals declaration is not supported in strip-only mode');
        return { start, end: this.lastEnd };
      }
    }
    if (this.tok.type === 'name' && !this.isName('from') || (this.isName('from') && this.peek().type !== 'string')) {
      this.next(); // default
      if (!this.eat(',')) {
        this.expectFrom();
        return this.finishImport(start, startIndex, typeOnly);
      }
    }
    if (this.eat('*')) {
      if (!this.eatName('as')) this.expect('as');
      this.parseIdentName();
    } else if (this.is('{')) {
      this.parseSpecifiers(true);
    }
    this.expectFrom();
    return this.finishImport(start, startIndex, typeOnly);
  }

  expectFrom() {
    if (!this.eatName('from')) throw new ParseError(this.tok.start, this.tok.end, `Expected 'from', got '${this.tokName()}'`);
    if (this.tok.type !== 'string') {
      throw new ParseError(this.tok.start, this.tok.end, `Unexpected token \`${this.tokName()}\`. Expected a string literal`);
    }
    this.next();
  }

  finishImport(start, startIndex, typeOnly) {
    this.parseImportAttributes();
    this.semicolon();
    if (typeOnly) {
      this.eraseStatement(start, this.lastEnd, startIndex);
      return { start, end: this.lastEnd, erased: true };
    }
    return { start, end: this.lastEnd };
  }

  parseImportAttributes() {
    if ((this.isName('with') || (this.isName('assert') && !this.tok.nl)) && this.peek().value === '{') {
      this.next();
      this.parseObjectLiteral();
    }
  }

  // { a, type b, c as d }: a type-only one is blanked with its comma.
  parseSpecifiers(isImport) {
    this.expect('{');
    while (!this.is('}')) {
      const sstart = this.tok.start;
      let typeOnly = false;
      if (this.isName('type')) {
        // { type }: a name; { type as }: `as`, type-only; { type as x }:
        // `type` renamed; { type as as }: `type` renamed `as`;
        // { type as as x }: `as` renamed x, type-only; { type x }: type-only
        const isName = (t) => t.type === 'name' || t.type === 'string';
        const p = this.peek();
        if (p.type === 'name' && p.value === 'as' && !p.escaped) {
          const q = this.peek(2);
          if (q.type === 'name' && q.value === 'as' && !q.escaped) {
            if (isName(this.peek(3))) typeOnly = true;
          } else if (!isName(q)) {
            typeOnly = true;
          }
        } else if (isName(p)) {
          typeOnly = true;
        }
        if (typeOnly) this.next();
      }
      if (this.tok.type === 'name' || this.tok.type === 'string') this.next();
      else this.unexpected();
      if (this.eatName('as')) {
        if (this.tok.type === 'name' || this.tok.type === 'string') this.next();
        else this.unexpected();
      }
      const send = this.lastEnd;
      if (this.is(',')) {
        const comma = this.tok;
        this.next();
        if (typeOnly) this.blank(sstart, comma.end);
      } else {
        if (typeOnly) this.blank(sstart, send);
        if (!this.is('}')) this.expect(',');
      }
    }
    this.next();
    void isImport;
  }

  parseExport(start, startIndex, decorators) {
    this.next(); // export
    if (this.eat('=')) {
      this.parseExpression();
      this.semicolon();
      this.unsupported(start, this.lastEnd, 'TypeScript export assignment is not supported in strip-only mode');
      return { start, end: this.lastEnd };
    }
    if (this.isName('as') && this.peek().value === 'namespace') {
      // export as namespace X;
      this.next(); this.next();
      this.parseIdentName();
      this.semicolon();
      return { start, end: this.lastEnd };
    }
    if (this.isName('import')) {
      // export import x = N.y
      const r = this.parseImport(start, startIndex);
      return r;
    }
    if (this.isName('type')) {
      const p = this.peek();
      if (p.type === 'punct' && (p.value === '{' || p.value === '*')) {
        this.next();
        if (this.eat('*')) {
          if (this.eatName('as')) this.parseIdentName();
          this.expectFrom();
        } else {
          this.parseSpecifiers(false);
          if (this.isName('from')) this.expectFrom();
        }
        this.parseImportAttributes();
        this.semicolon();
        this.eraseStatement(start, this.lastEnd, startIndex);
        return { start, end: this.lastEnd, erased: true };
      }
    }
    if (this.eat('*')) {
      if (this.eatName('as')) {
        if (this.tok.type === 'name' || this.tok.type === 'string') this.next(); else this.unexpected();
      }
      this.expectFrom();
      this.parseImportAttributes();
      this.semicolon();
      return { start, end: this.lastEnd };
    }
    if (this.is('{')) {
      this.parseSpecifiers(false);
      if (this.isName('from')) {
        this.expectFrom();
        this.parseImportAttributes();
      }
      this.semicolon();
      return { start, end: this.lastEnd };
    }
    if (this.isName('default')) {
      this.next();
      if (this.isName('interface')) {
        this.parseInterface();
        this.eraseStatement(start, this.lastEnd, startIndex);
        return { start, end: this.lastEnd, erased: true };
      }
      if (this.isName('function') || (this.isName('async') && this.peek().value === 'function' && !this.peek().nl)) {
        if (this.isName('async')) this.next();
        const r = this.parseFunctionStatement(start, startIndex, false, false, true);
        if (r.bodyless) {
          this.eraseStatement(start, this.lastEnd, startIndex);
          return { start, end: this.lastEnd, erased: true };
        }
        return { start, end: this.lastEnd };
      }
      if (this.isName('class') || (this.isName('abstract') && this.peek().value === 'class')) {
        this.parseClass(false, this.tok.start, decorators);
        return { start, end: this.lastEnd };
      }
      if (this.is('@')) {
        const decs = this.parseDecorators();
        this.parseClass(false, this.tok.start, decs);
        return { start, end: this.lastEnd };
      }
      this.parseAssign();
      this.semicolon();
      return { start, end: this.lastEnd };
    }
    // export declaration
    const dstart = this.tok.start;
    const dindex = this.tokens.length - 1;
    const s = this.snapshot();
    let r;
    if (this.isName('declare') && this.peek().type === 'name' && !this.peek().nl) {
      r = this.parseDeclare(dstart, dindex);
      // parseDeclare erased from dstart: redo from `export`
      this.reps.length = s.reps;
      this.overs.length = s.overs;
      this.unsup.length = s.unsup;
      this.eraseStatement(start, this.lastEnd, startIndex);
      return { start, end: this.lastEnd, erased: true, uninstantiated: r.uninstantiated };
    }
    if (this.isName('interface') || (this.isName('type') && this.peek().type === 'name')) {
      if (this.isName('interface')) this.parseInterface(); else this.parseTypeAlias();
      this.eraseStatement(start, this.lastEnd, startIndex);
      return { start, end: this.lastEnd, erased: true, uninstantiated: true };
    }
    if (this.isName('namespace') || this.isName('module')) {
      r = this.parseModuleDecl(dstart, dindex, false, true);
      if (r.erased) {
        this.eraseStatement(start, this.lastEnd, startIndex);
        return { start, end: this.lastEnd, erased: true, uninstantiated: r.uninstantiated };
      }
      return { start, end: this.lastEnd };
    }
    if (this.isName('function') || (this.isName('async') && this.peek().value === 'function')) {
      if (this.isName('async')) this.next();
      r = this.parseFunctionStatement(dstart, dindex, false, false);
      if (r.bodyless) {
        this.eraseStatement(start, this.lastEnd, startIndex);
        return { start, end: this.lastEnd, erased: true };
      }
      return { start, end: this.lastEnd };
    }
    if (this.isName('enum') || (this.isName('const') && this.peek().value === 'enum')) {
      this.parseEnum(dstart, dindex, false);
      return { start, end: this.lastEnd };
    }
    if (this.isName('class') || this.isName('abstract') || this.is('@')) {
      const decs = this.is('@') ? this.parseDecorators() : decorators;
      this.parseClass(true, this.tok.start, decs);
      return { start, end: this.lastEnd };
    }
    if (this.isName('var') || this.isName('let') || this.isName('const')) {
      this.parseVarStatement();
      return { start, end: this.lastEnd };
    }
    this.unexpected();
  }

  // ── Classes ──

  parseClass(isStatement, start, decorators, declare = false) {
    const modStart = decorators.length ? decorators[decorators.length - 1].end : start;
    let isAbstract = false;
    if (this.isName('abstract')) {
      isAbstract = true;
      if (this.tok.start >= modStart) this.blank(this.tok.start, this.tok.end);
      this.next();
    }
    this.next(); // class
    if (this.tok.type === 'name' && !this.isName('extends') && !this.isName('implements')) this.next();
    else if (isStatement) throw new ParseError(this.tok.start, this.tok.end, 'Expected ident');
    if (this.is('<')) this.parseTypeParameters(false);
    let hasSuper = false;
    if (this.eatName('extends')) {
      hasSuper = true;
      const saved = this.inClassHeritage;
      this.inClassHeritage = true;
      this.parseLeftHandSide(true);
      this.inClassHeritage = saved;
      if (this.is('<')) this.parseTypeArgumentsBlanked();
    }
    if (this.isName('implements')) {
      const istart = this.tok.start;
      this.next();
      do { this.parseTypeReferenceLike(); } while (this.eat(','));
      this.blank(istart, this.lastEnd);
    }
    this.parseClassBody(isAbstract || declare, hasSuper);
    void isStatement;
  }

  parseClassBody(isAbstract, hasSuper) {
    let ctor = false;
    this.expect('{');
    while (!this.is('}')) {
      if (this.tok.type === 'eof') this.expect('}');
      if (this.eat(';')) continue;
      const start = this.tok.start;
      if (this.parseClassMember(isAbstract, hasSuper) === 'constructor') {
        if (ctor) throw new ParseError(start, this.lastEnd, 'A class can only have one constructor');
        ctor = true;
      }
    }
    this.next();
  }

  parseClassMember(classAbstract, hasSuper) {
    const memberStart = this.tok.start;
    const decorators = this.is('@') ? this.parseDecorators() : [];
    const startPos = decorators.length ? decorators[decorators.length - 1].end : memberStart;
    const mods = {};
    const modToks = [];
    // modifiers: a modifier word is one only when a key follows it on the line
    for (;;) {
      if (this.tok.type !== 'name' || this.tok.escaped || !modifierNames.has(this.tok.value)) break;
      if (mods[this.tok.value]) break;
      const p = this.peek();
      if (p.nl && this.tok.value !== 'static') break;
      if (!(p.type === 'name' || p.type === 'string' || p.type === 'num' || p.type === 'bigint' || p.type === 'private' ||
            (p.type === 'punct' && (p.value === '[' || p.value === '{' || p.value === '*' || p.value === '#')))) break;
      if (p.nl) break;
      if (this.tok.value === 'static' && p.type === 'punct' && p.value === '{') break;
      mods[this.tok.value] = this.tok;
      modToks.push(this.tok);
      this.next();
    }

    // static { }
    if (this.isName('static') && this.peek().value === '{' && !mods.static) {
      this.next();
      this.parseFunctionBody(false, false, false);
      return;
    }

    // index signature
    if (this.is('[') && this.isIndexSignature()) {
      this.next();
      this.parseIdentName();
      this.parseTypeAnnotation();
      this.expect(']');
      if (this.is(':')) this.parseTypeAnnotation();
      this.eatMemberEnd();
      this.blank(memberStart, this.lastEnd);
      return;
    }

    let isAsync = false;
    let isGenerator = false;
    let kind = 'method';
    if (this.isName('async') && !this.peek().nl && this.isKeyAhead(this.peek())) { this.next(); isAsync = true; }
    if (this.is('*')) { this.next(); isGenerator = true; }
    if ((this.isName('get') || this.isName('set')) && !isAsync && !isGenerator && this.isKeyAhead(this.peek())) {
      kind = this.tok.value;
      this.next();
    }

    const keyStart = this.tok.start;
    const keyTok = this.tok;
    let computed = false;
    let isPrivate = false;
    if (this.is('[')) {
      computed = true;
      this.next();
      this.parseAssign();
      this.expect(']');
    } else if (this.tok.type === 'private') {
      isPrivate = true;
      this.next();
    } else if (this.tok.type === 'name' || this.tok.type === 'string' || this.tok.type === 'num' || this.tok.type === 'bigint') {
      this.next();
    } else {
      this.unexpected();
    }
    const keyEnd = this.lastEnd;
    const keyName = !computed && keyTok.type === 'name' ? keyTok.value : null;
    const isConstructor = keyName === 'constructor' && !mods.static && kind === 'method' || (keyTok.type === 'string' && keyTok.value.slice(1, -1) === 'constructor');

    if (mods.override && !hasSuper) {
      throw new ParseError(mods.override.start, mods.override.end,
        "This member cannot have an 'override' modifier because its containing class does not extend another class.");
    }

    const hasModifier = !!(mods.override || mods.public || mods.private || mods.protected);
    const accessibility = mods.public || mods.private || mods.protected;

    // optional `?` and definite `!` after the key
    let optionalTok = null;
    let definiteTok = null;
    if (kind !== 'method' && !this.is('(') && !this.is('<')) this.expect('(');
    if (this.is('?')) { optionalTok = this.tok; this.next(); }
    else if (this.is('!') && !this.tok.nl) { definiteTok = this.tok; this.next(); }

    if (this.is('(') || this.is('<')) {
      // a method
      const fs = this.snapshot();
      if (this.is('<')) this.parseTypeParameters(false);
      this.parseParams(isConstructor);
      if (this.is(':')) this.parseReturnTypeAnnotation();
      let hasBody = false;
      if (this.is('{')) {
        this.parseFunctionBody(isGenerator, isAsync);
        hasBody = true;
      } else {
        this.eatMemberEnd();
      }
      void fs;
      if (mods.abstract && !classAbstract) {
        throw new ParseError(memberStart, this.lastEnd, 'Abstract methods can only appear within an abstract class.');
      }
      if (!hasBody || mods.abstract) {
        // an overload or an abstract method: nothing inside is edited
        this.dropEditsFrom(memberStart);
        this.blank(memberStart, this.lastEnd);
        return;
      }
      if (isConstructor) {
        if (accessibility) this.stripClassModifier(memberStart, keyStart);
        return 'constructor';
      }
      if (hasModifier) this.stripClassModifier(startPos, keyStart);
      if (optionalTok) this.blank(optionalTok.start, optionalTok.end);
      if (hasModifier && !mods.static && decorators.length === 0 && !isPrivate &&
          (computed || isGenerator || keyName === 'in' || keyName === 'instanceof')) {
        this.over(startPos, ';');
      }
      return;
    }

    // a field
    let typeStart = -1;
    if (this.is(':')) { typeStart = this.tok.start; this.parseTypeAnnotation(); }
    let hasValue = false;
    if (this.eat('=')) {
      hasValue = true;
      const saved = this.noIn;
      this.noIn = false;
      this.parseAssign();
      this.noIn = saved;
    }
    this.eatMemberEnd();
    if (mods.abstract && !classAbstract) {
      throw new ParseError(memberStart, this.lastEnd, 'Abstract methods can only appear within an abstract class.');
    }
    if (mods.declare || mods.abstract) {
      this.dropEditsFrom(memberStart);
      this.blank(memberStart, this.lastEnd);
      return;
    }
    if (mods.accessor) {
      this.stripClassModifier(startPos, keyStart);
      if (definiteTok) this.blank(definiteTok.start, definiteTok.end);
      return;
    }
    const fieldModifier = hasModifier || !!mods.readonly;
    if (fieldModifier) this.stripClassModifier(startPos, keyStart);
    if (optionalTok) this.blank(optionalTok.start, optionalTok.end);
    if (definiteTok) this.blank(definiteTok.start, definiteTok.end);
    if (isPrivate) return;
    if (!hasValue && keyName && (keyName === 'get' || keyName === 'set' || keyName === 'static') && typeStart >= 0) {
      this.over(typeStart, ';');
    }
    if (!mods.static && fieldModifier && decorators.length === 0 &&
        (computed || keyName === 'in' || keyName === 'instanceof')) {
      this.over(startPos, ';');
    }
    void keyEnd;
  }

  dropEditsFrom(pos) {
    this.reps = this.reps.filter(([s]) => s < pos);
    this.overs = this.overs.filter(([s]) => s < pos);
    this.unsup = this.unsup.filter((u) => u.start < pos);
  }

  isKeyAhead(p) {
    return p.type === 'name' || p.type === 'string' || p.type === 'num' || p.type === 'bigint' || p.type === 'private' ||
      (p.type === 'punct' && (p.value === '[' || p.value === '*'));
  }

  eatMemberEnd() {
    if (this.eat(';')) return;
    if (this.canInsertSemicolon()) return;
    throw new ParseError(this.tok.start, this.tok.end, `Expected ';', '}' or <eof>`);
  }

  // [key: T]: U, rather than a computed key
  isIndexSignature() {
    const p = this.peek();
    if (p.type !== 'name') return false;
    const q = this.peek(2);
    return q.type === 'punct' && (q.value === ':' || q.value === ',');
  }

  // public, private, protected, readonly and override are blanked; static
  // is kept; anything else ends the run, as swc's strip_class_modifier.
  stripClassModifier(startPos, keyPos) {
    let i = this.tokIndexAt(startPos);
    let pos = startPos;
    while (pos < keyPos) {
      const tok = this.tokens[i];
      if (!tok) return;
      pos = tok.end;
      i++;
      const next = this.tokens[i];
      if (!next || next.nl) return;
      const word = next.type === 'name';
      if (!word && !(next.type === 'private' || next.type === 'string' || next.type === 'num' || next.type === 'bigint' ||
            (next.type === 'punct' && ['[', '{', '*', '...', '#'].includes(next.value)))) return;
      if (tok.type !== 'name') return;
      switch (tok.value) {
        case 'static': continue;
        case 'readonly': case 'public': case 'protected': case 'private': case 'override':
          this.blank(tok.start, tok.end);
          continue;
        default: return;
      }
    }
  }

  // ── Types ──

  parseTypeAnnotation() {
    const start = this.tok.start;
    this.expect(':');
    this.inType++;
    this.parseType();
    this.inType--;
    this.blank(start, this.lastEnd);
  }

  // A return type can be a predicate: `x is T`, `asserts x`, `this is T`.
  parseReturnTypeAnnotation() {
    const start = this.tok.start;
    this.expect(':');
    this.inType++;
    this.parseReturnType();
    this.inType--;
    this.blank(start, this.lastEnd);
  }

  parseReturnType() {
    if (this.isName('asserts')) {
      const p = this.peek();
      if (p.type === 'name' && !p.nl) {
        this.next();
        this.next();
        if (this.isName('is') && !this.tok.nl) { this.next(); this.parseType(); }
        return;
      }
    }
    if (this.tok.type === 'name') {
      const p = this.peek();
      if (p.type === 'name' && p.value === 'is' && !p.nl) {
        this.next();
        this.next();
        this.parseType();
        return;
      }
    }
    this.parseType();
  }

  typeExpected() {
    const t = this.tok;
    if (t.type === 'eof') throw new ParseError(t.start, t.end, 'Unexpected eof');
    throw new ParseError(t.start, t.end, `Unexpected token \`${this.tokText(t)}\`. Expected an identifier, void, yield, null, await, break, a string literal, a numeric literal, true, false, \`, -, import, this, typeof, {, [, (`);
  }

  parseType(noConditional = false) {
    const saved = this.disallowCond;
    this.disallowCond = noConditional;
    try {
      this.parseTypeInner(noConditional);
    } finally {
      this.disallowCond = saved;
    }
  }

  parseTypeInner(noConditional) {
    if (this.isStartOfFunctionType()) { this.parseFunctionType(); return; }
    if (this.isName('new') || (this.isName('abstract') && this.peek().value === 'new')) {
      if (this.isName('abstract')) this.next();
      this.next();
      this.parseFunctionType();
      return;
    }
    this.parseUnionType();
    if (!noConditional && this.isName('extends') && !this.tok.nl) {
      this.next();
      this.parseType(true);
      this.expect('?');
      this.parseType();
      this.expect(':');
      this.parseType();
    }
  }

  isStartOfFunctionType() {
    if (this.is('<')) return true;
    if (!this.is('(')) return false;
    // ( ) =>, ( ...x, ( x :, ( x ,, ( x ?, ( x ) =>, ( { or [ destructuring ... ) =>
    const p = this.peek();
    if (p.type === 'punct' && (p.value === ')' || p.value === '...')) return true;
    return this.lookahead(() => {
      this.next();
      if (this.tok.type === 'name') {
        this.next();
        if (this.is(':') || this.is(',') || this.is('?') || this.is('=')) return true;
        if (this.is(')')) { this.next(); return this.is('=>'); }
        return false;
      }
      if (this.is('{') || this.is('[')) {
        this.parseBindingTargetLoose();
        if (this.is(':') || this.is(',') || this.is('?') || this.is('=')) return true;
        if (this.is(')')) { this.next(); return this.is('=>'); }
      }
      return false;
    });
  }

  // A destructuring pattern in a function type: read for its shape only.
  parseBindingTargetLoose() {
    const open = this.tok.value;
    const close = open === '{' ? '}' : ']';
    let depth = 0;
    do {
      if (this.is('{') || this.is('[') || this.is('(')) depth++;
      else if (this.is('}') || this.is(']') || this.is(')')) depth--;
      if (this.tok.type === 'eof') this.unexpected();
      this.next();
    } while (depth > 0);
    void close;
  }

  parseFunctionType() {
    if (this.is('<')) this.parseTypeParameters(false);
    this.parseParams();
    this.expect('=>');
    this.parseReturnType();
  }

  parseUnionType() {
    this.eat('|');
    this.parseIntersectionType();
    while (this.is('|')) { this.next(); this.parseIntersectionType(); }
  }

  parseIntersectionType() {
    this.eat('&');
    this.parseTypeOperator();
    while (this.is('&')) { this.next(); this.parseTypeOperator(); }
  }

  parseTypeOperator() {
    if ((this.isName('keyof') || this.isName('unique') || this.isName('readonly')) && this.peekStartsType()) {
      this.next();
      this.parseTypeOperator();
      return;
    }
    if (this.isName('infer') && this.peek().type === 'name') {
      this.next();
      this.parseIdentName();
      if (this.isName('extends')) {
        // `infer U extends X ? A : B` is a conditional: the constraint only
        // holds when no `?` follows it
        this.tryParse(() => {
          this.next();
          this.parseType(true);
          return this.disallowCond || !this.is('?');
        });
      }
      return;
    }
    this.parsePostfixType();
  }

  peekStartsType() {
    const p = this.peek();
    if (p.nl && false) return false;
    return p.type === 'name' || p.type === 'string' || p.type === 'num' || p.type === 'bigint' || p.type === 'template' ||
      (p.type === 'punct' && ['(', '[', '{', '<', '-', '|', '&'].includes(p.value));
  }

  parsePostfixType() {
    this.parsePrimaryType();
    while (!this.tok.nl) {
      if (this.is('[')) {
        this.next();
        if (!this.is(']')) this.parseType();
        this.expect(']');
      } else if (this.is('!')) {
        this.next();
      } else {
        break;
      }
    }
  }

  parsePrimaryType() {
    const t = this.tok;
    if (t.type === 'string' || t.type === 'num' || t.type === 'bigint') { this.next(); return; }
    if (t.type === 'template') { this.parseTemplateType(); return; }
    if (t.type === 'punct') {
      switch (t.value) {
        case '-': {
          const p = this.peek();
          if (p.type === 'num' || p.type === 'bigint') { this.next(); this.next(); return; }
          break;
        }
        case '{':
          if (this.isMappedType()) this.parseMappedType(); else this.parseTypeMembers();
          return;
        case '[': this.parseTupleType(); return;
        case '(': {
          this.next();
          this.parseType();
          this.expect(')');
          return;
        }
      }
      this.typeExpected();
    }
    if (t.type !== 'name') this.typeExpected();
    if (this.isName('typeof')) {
      this.next();
      if (this.isName('import')) this.parseImportType();
      else {
        this.parseIdentName();
        while (this.is('.') || this.is('?.')) { this.next(); if (this.tok.type === 'private') this.next(); else this.parseIdentName(); }
      }
      if (this.is('<') && !this.tok.nl) this.parseTypeArguments();
      return;
    }
    if (this.isName('import')) { this.parseImportType(); return; }
    if (this.isName('asserts') && this.peek().type === 'name' && !this.peek().nl) {
      this.next();
      this.next();
      if (this.isName('is')) { this.next(); this.parseType(); }
      return;
    }
    if (this.isName('this')) {
      this.next();
      if (this.isName('is') && !this.tok.nl) { this.next(); this.parseType(); }
      return;
    }
    // a type reference: A.B.C<D>
    if (['break', 'case', 'catch', 'class', 'const', 'continue', 'debugger', 'default', 'delete', 'do', 'else', 'enum',
      'export', 'extends', 'finally', 'for', 'function', 'if', 'in', 'instanceof', 'return', 'super', 'switch',
      'throw', 'try', 'var', 'while', 'with'].includes(t.value) && !t.escaped) this.typeExpected();
    this.next();
    while (this.is('.')) { this.next(); this.parseIdentName(); }
    if (this.is('<') && !this.tok.nl) this.parseTypeArguments();
  }

  parseImportType() {
    this.next(); // import
    this.expect('(');
    if (this.tok.type !== 'string') this.typeExpected();
    this.next();
    if (this.eat(',')) {
      if (!this.is(')')) { this.parseObjectLiteral(); this.eat(','); }
    }
    this.expect(')');
    while (this.is('.')) { this.next(); this.parseIdentName(); }
    if (this.is('<') && !this.tok.nl) this.parseTypeArguments();
  }

  parseTemplateType() {
    // `a${T}b`: the substitutions are types
    while (!this.tok.tail) {
      this.next();
      this.parseType();
      if (!this.is('}')) this.expect('}');
      this.continueTemplate();
    }
    this.next();
  }

  parseTupleType() {
    this.expect('[');
    while (!this.is(']')) {
      if (this.eat('...')) {
        if (this.tok.type === 'name' && this.peek().value === ':') { this.next(); this.next(); }
        this.parseType();
      } else if (this.tok.type === 'name' && (this.peek().value === ':' || (this.peek().value === '?' && this.peek(2).value === ':'))) {
        this.next();
        this.eat('?');
        this.expect(':');
        this.parseType();
      } else {
        this.parseType();
        this.eat('?');
      }
      if (!this.is(']')) this.expect(',');
    }
    this.next();
  }

  isMappedType() {
    // { readonly? +/- [ K in
    let n = 1;
    let p = this.peek(n);
    if (p.type === 'punct' && (p.value === '+' || p.value === '-')) { n++; p = this.peek(n); }
    if (p.type === 'name' && p.value === 'readonly') { n++; p = this.peek(n); }
    if (!(p.type === 'punct' && p.value === '[')) return false;
    const q = this.peek(n + 1);
    const r = this.peek(n + 2);
    return q.type === 'name' && r.type === 'name' && r.value === 'in';
  }

  parseMappedType() {
    this.expect('{');
    if (this.is('+') || this.is('-')) this.next();
    this.eatName('readonly');
    this.expect('[');
    this.parseIdentName();
    this.next(); // in
    this.parseType();
    if (this.eatName('as')) this.parseType();
    this.expect(']');
    if (this.is('+') || this.is('-')) { this.next(); this.expect('?'); } else this.eat('?');
    if (this.eat(':')) this.parseType();
    this.eat(';') || this.eat(',');
    this.expect('}');
  }

  // { members } of an interface or a type literal
  parseTypeMembers() {
    this.expect('{');
    while (!this.is('}')) {
      if (this.tok.type === 'eof') this.expect('}');
      this.parseTypeMember();
      if (!this.eat(';') && !this.eat(',') && !this.is('}') && !this.tok.nl) {
        throw new ParseError(this.tok.start, this.tok.end, `Expected ';', got '${this.tokText()}'`);
      }
    }
    this.next();
  }

  parseTypeMember() {
    if (this.is('(') || this.is('<')) { this.parseSignatureRest(); return; }
    if (this.isName('new') && (this.peek().value === '(' || this.peek().value === '<')) {
      this.next();
      this.parseSignatureRest();
      return;
    }
    // modifiers
    while (this.isName('readonly') || this.isName('public') || this.isName('private') || this.isName('protected') ||
           this.isName('static') || this.isName('declare') || this.isName('abstract') || this.isName('override')) {
      const p = this.peek();
      if (p.nl || !(p.type === 'name' || p.type === 'string' || p.type === 'num' || (p.type === 'punct' && p.value === '['))) break;
      this.next();
    }
    if (this.is('[') && this.isIndexSignature()) {
      this.next();
      this.parseIdentName();
      this.parseTypeAnnotationNoBlank();
      this.expect(']');
      if (this.is(':')) this.parseTypeAnnotationNoBlank();
      return;
    }
    if ((this.isName('get') || this.isName('set')) && this.isKeyAhead(this.peek()) && !this.peek().nl) this.next();
    if (this.is('[')) {
      this.next();
      this.parseAssign();
      this.expect(']');
    } else if (this.tok.type === 'name' || this.tok.type === 'string' || this.tok.type === 'num' || this.tok.type === 'bigint' ||
               this.tok.type === 'private') {
      this.next();
    } else {
      this.typeExpected();
    }
    this.eat('?');
    if (this.is('(') || this.is('<')) { this.parseSignatureRest(); return; }
    if (this.is(':')) this.parseTypeAnnotationNoBlank();
  }

  parseSignatureRest() {
    if (this.is('<')) this.parseTypeParameters(false);
    this.parseParams();
    if (this.is(':')) {
      this.next();
      this.inType++;
      this.parseReturnType();
      this.inType--;
    }
  }

  parseTypeAnnotationNoBlank() {
    this.expect(':');
    this.inType++;
    this.parseType();
    this.inType--;
  }

  // <T extends U = V, ...>: blanked
  parseTypeParameters(blankIt = true) {
    const start = this.tok.start;
    this.expect('<');
    while (!this.is('>')) {
      while ((this.isName('const') || this.isName('in') || this.isName('out')) && this.peek().type === 'name') this.next();
      this.parseIdentName();
      if (this.eatName('extends')) this.parseType();
      if (this.eat('=')) this.parseType();
      if (!this.is('>')) this.expect(',');
    }
    this.next();
    if (blankIt || true) this.blank(start, this.lastEnd);
  }

  parseTypeArguments() {
    this.expect('<');
    this.inType++;
    while (!this.is('>')) {
      this.parseType();
      if (!this.is('>')) this.expect(',');
    }
    this.inType--;
    this.next();
  }

  parseTypeArgumentsBlanked() {
    const start = this.tok.start;
    this.parseTypeArguments();
    this.blank(start, this.lastEnd);
  }

  // A name with type arguments, as after `extends` in an interface or
  // after `implements`.
  parseTypeReferenceLike() {
    this.parseIdentName();
    while (this.eat('.')) this.parseIdentName();
    if (this.is('<')) this.parseTypeArguments();
  }

  // ── Expressions ──

  // Returns { start, end, kind, ... } of the expression read.
  parseExpression() {
    const start = this.tok.start;
    let e = this.parseAssign();
    if (this.is(',')) {
      while (this.eat(',')) this.parseAssign();
      e = { start, end: this.lastEnd, kind: 'seq' };
    }
    return e;
  }

  parseAssign(allowRet = true) {
    const start = this.tok.start;
    if (this.isName('yield') && this.inGen) {
      this.next();
      if (!this.tok.nl && !this.is(')') && !this.is(']') && !this.is('}') && !this.is(',') && !this.is(';') &&
          !this.is(':') && this.tok.type !== 'eof' && !this.isName('in') && !this.isName('of')) {
        this.eat('*');
        const arg = this.parseAssign();
        this.fixArrowAfterKeyword(arg);
      }
      return { start, end: this.lastEnd, kind: 'yield' };
    }
    const arrow = this.tryArrow(allowRet);
    if (arrow) return arrow;
    const left = this.parseConditional(allowRet);
    if (this.tok.type === 'punct') {
      let op = this.tok.value;
      if (op === '>') op = this.joinGt();
      else if (op === '<') op = this.joinLt();
      if (assignOps.has(op)) {
        this.consumeOp(op);
        this.parseAssign(allowRet);
        return { start, end: this.lastEnd, kind: 'assign' };
      }
    }
    return left;
  }

  // >= >> >>= >>> >>>= from single `>` tokens next to each other
  joinGt() {
    const s = this.src;
    let i = this.tok.end;
    let op = '>';
    if (s[i] === '>') { op = '>>'; i++; if (s[i] === '>') { op = '>>>'; i++; } }
    if (s[i] === '=' && s[i + 1] !== '=') op += '=';
    else if (s[i] === '=' && op === '>') op = '>=';
    return op;
  }

  // << <<= from single `<` tokens next to each other, so that types can
  // open `Foo<<T>() => T>` one `<` at a time
  joinLt() {
    const s = this.src;
    const i = this.tok.end;
    if (s[i] !== '<') return '<';
    return s[i + 1] === '=' ? '<<=' : '<<';
  }

  consumeOp(op) {
    if (op[0] !== '>' && !op.startsWith('<<')) { this.next(); return; }
    // consume `>`s and `=` making up the operator
    const end = this.tok.start + op.length;
    while (this.tok.end < end) this.next();
    this.next();
  }

  // An arrow function at the current token, or false.
  tryArrow(allowRet = true) {
    const t = this.tok;
    const start = t.start;
    if (t.type === 'name' && !t.escaped) {
      // async x => / async (..) => / async <T>(..) =>
      if (t.value === 'async') {
        const p = this.peek();
        if (!p.nl) {
          if (p.type === 'name' && p.value !== 'function') {
            const q = this.peek(2);
            if (q.type === 'punct' && q.value === '=>' && !q.nl) {
              this.next(); this.next(); this.next();
              this.parseArrowBody(allowRet, true);
              return { start, end: this.lastEnd, kind: 'arrow', async: true };
            }
          }
          if (p.type === 'punct' && (p.value === '(' || p.value === '<')) {
            const r = this.tryParse(() => {
              this.next();
              return this.parseArrowFromParams(start, true, allowRet);
            });
            if (r) return r;
          }
        }
      }
      if (this.isIdent() || t.value === 'yield' || t.value === 'await' || t.value === 'let') {
        const p = this.peek();
        if (p.type === 'punct' && p.value === '=>' && !p.nl) {
          this.next(); this.next();
          this.parseArrowBody(allowRet);
          return { start, end: this.lastEnd, kind: 'arrow' };
        }
      }
      return false;
    }
    if (t.type === 'punct' && (t.value === '(' || t.value === '<')) {
      const r = this.tryParse(() => this.parseArrowFromParams(start, false, allowRet));
      if (r) return r;
    }
    return false;
  }

  // From `(` or `<`: type parameters, parameters, return type, `=>`, body.
  parseArrowFromParams(start, isAsync, allowRet = true) {
    let typeParams = null;
    if (this.is('<')) {
      const ts = this.tok.start;
      this.parseTypeParameters(true);
      typeParams = { start: ts, end: this.lastEnd };
      if (!this.is('(')) return false;
    }
    const lparen = this.tok;
    this.parseParams();
    const rparen = this.tokens[this.tokens.length - 2];
    let ret = null;
    if (this.is(':')) {
      const rs = this.tok.start;
      this.expect(':');
      this.inType++;
      this.parseReturnType();
      this.inType--;
      ret = { start: rs, end: this.lastEnd };
    }
    if (!this.is('=>')) return false;
    const arrowTok = this.tok;
    if (arrowTok.nl) {
      throw new ParseError(start, ret ? ret.end : rparen.end, 'Unexpected line break between arrow head and arrow', true);
    }
    // the edits swc makes for an arrow
    if (typeParams && isAsync && hasNewline(this.src.slice(typeParams.start, typeParams.end))) {
      this.over(lparen.start, ' ');
      this.over(typeParams.start, '(');
    }
    if (ret) {
      this.blank(ret.start, ret.end);
      if (hasNewline(this.src.slice(rparen.start, arrowTok.start))) {
        this.blank(rparen.start, rparen.end);
        this.overLastChar(ret.end, ')');
      }
    }
    this.next(); // =>
    try {
      this.parseArrowBody(allowRet, isAsync);
    } catch (e) {
      // past `=>` it is an arrow function whatever follows
      if (e instanceof ParseError) e.fatal = true;
      throw e;
    }
    if (ret && !allowRet && !this.is(':')) return false;
    return { start, end: this.lastEnd, kind: 'arrow', async: isAsync, typeParams, lparen: lparen.start };
  }

  // `)` written over the last character of the return type; the rest of a
  // character longer than one UTF-8 byte becomes spaces, as amaro does.
  overLastChar(end, ch) {
    let i = end - 1;
    if (i > 0 && this.src.charCodeAt(i) >= 0xDC00 && this.src.charCodeAt(i) <= 0xDFFF) i--;
    const cp = this.src.codePointAt(i);
    const bytes = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
    this.over(i, bytes === 1 ? ch : ch + ' '.repeat(bytes - 1));
  }

  parseArrowBody(allowRet = true, isAsync = false) {
    if (this.is('{')) {
      this.parseFunctionBody(false, isAsync);
    } else {
      const saved = [this.noIn, this.inGen, this.inAsync];
      this.inGen = false;
      this.inAsync = isAsync;
      this.parseAssign(allowRet);
      [this.noIn, this.inGen, this.inAsync] = saved;
    }
  }

  // return/throw/yield <T>\n(a) => a: the `(` moves up to where `<` was
  fixArrowAfterKeyword(arg) {
    if (!arg || arg.kind !== 'arrow' || arg.async || !arg.typeParams) return;
    if (!hasNewline(this.src.slice(arg.typeParams.start, arg.lparen))) return;
    this.over(arg.lparen, ' ');
    this.over(arg.typeParams.start, '(');
  }

  parseConditional(allowRet = true) {
    const start = this.tok.start;
    const test = this.parseBinary(0);
    if (this.is('?')) {
      this.next();
      const saved = this.noIn;
      this.noIn = false;
      this.parseAssign(false);
      this.noIn = saved;
      this.expect(':');
      this.parseAssign(allowRet);
      return { start, end: this.lastEnd, kind: 'cond' };
    }
    return test;
  }

  binaryOp() {
    const t = this.tok;
    if (t.type === 'punct') {
      if (t.value === '>') return this.joinGt();
      if (t.value === '<') return this.joinLt();
      return binaryPrec[t.value] ? t.value : null;
    }
    if (t.type === 'name' && !t.escaped) {
      if (t.value === 'instanceof') return t.value;
      if (t.value === 'in' && !this.noIn) return t.value;
      if ((t.value === 'as' || t.value === 'satisfies') && !t.nl) return t.value;
    }
    return null;
  }

  parseBinary(minPrec) {
    const start = this.tok.start;
    let left;
    if (this.tok.type === 'private' && this.peek().value === 'in') {
      this.next();
      left = { start, end: this.lastEnd, kind: 'private' };
    } else {
      left = this.parseUnary();
    }
    for (;;) {
      const op = this.binaryOp();
      if (!op) break;
      const prec = binaryPrec[op];
      if (prec === undefined || prec <= minPrec && !(op === '**' && prec === minPrec && false)) {
        if (!(op === '**' && prec > minPrec)) break;
      }
      if (prec <= minPrec) break;
      if (op === 'as' || op === 'satisfies') {
        const opTok = this.tok;
        this.next();
        if (op === 'as' && this.isName('const')) {
          this.next();
          // TsConstAssertion: blanked, no `;` written
          this.blank(left.end, this.lastEnd);
        } else {
          this.inType++;
          this.parseType();
          this.inType--;
          this.blank(left.end, this.lastEnd);
          const next = this.tok;
          if (next.nl && ((next.type === 'punct' && (next.value === '(' || next.value === '[')) || (next.type === 'template' && next.noSubst))) {
            this.over(opTok.start, ';');
          }
        }
        left = { start, end: this.lastEnd, kind: 'as', inner: left };
        continue;
      }
      if (op === '**' && left.kind === 'unary') {
        throw new ParseError(this.tok.end + 1, this.tok.end + 2, "'**' cannot be applied to unary/await expression.");
      }
      this.consumeOp(op);
      // ** is right-associative
      this.parseBinary(op === '**' ? prec - 1 : prec);
      left = { start, end: this.lastEnd, kind: 'binary' };
    }
    return left;
  }

  parseUnary() {
    const start = this.tok.start;
    const t = this.tok;
    if (t.type === 'punct') {
      if (['!', '~', '+', '-', '++', '--'].includes(t.value)) {
        this.next();
        this.parseUnary();
        return { start, end: this.lastEnd, kind: t.value === '++' || t.value === '--' ? 'update' : 'unary' };
      }
      if (t.value === '<') {
        // <T>expr: refused; <const>expr: left alone
        const isConst = this.peek().value === 'const' && this.peek(2).value === '>';
        if (isConst) { this.next(); this.next(); this.next(); } else this.parseTypeArguments();
        const inner = this.parseUnary();
        if (!isConst) this.unsupported(start, this.lastEnd, "The angle-bracket syntax for type assertions, `<T>expr`, is not supported in type strip mode. Instead, use the 'as' syntax: `expr as T`.");
        void inner;
        return { start, end: this.lastEnd, kind: 'assertion' };
      }
    }
    if (t.type === 'name' && !t.escaped && ['delete', 'void', 'typeof'].includes(t.value)) {
      this.next();
      this.parseUnary();
      return { start, end: this.lastEnd, kind: 'unary' };
    }
    if (t.type === 'name' && !t.escaped && t.value === 'await' && this.awaitIsOperator()) {
      this.next();
      this.parseUnary();
      return { start, end: this.lastEnd, kind: 'unary' };
    }
    const e = this.parsePostfix();
    return e;
  }

  awaitIsOperator() {
    if (this.inAsync) return true;
    const p = this.peek();
    if (p.nl && !(p.type === 'name' || p.type === 'punct' && ['(', '[', '{'].includes(p.value))) return false;
    return !(p.type === 'punct' && [')', ']', '}', ',', ';', ':', '=', '=>', '.', '?.', '?'].includes(p.value)) && p.type !== 'eof';
  }

  parsePostfix() {
    const start = this.tok.start;
    const e = this.parseLeftHandSide(true);
    if ((this.is('++') || this.is('--')) && !this.tok.nl) {
      this.next();
      return { start, end: this.lastEnd, kind: 'update' };
    }
    return e;
  }

  // Calls, members, `new`, non-null `!`, type arguments.
  parseLeftHandSide(allowCalls) {
    const start = this.tok.start;
    let e;
    if (this.isName('new')) {
      this.next();
      if (this.is('.')) {
        this.next();
        this.parseIdentName(); // new.target
        e = { start, end: this.lastEnd, kind: 'meta' };
      } else {
        this.parseLeftHandSide(false);
        if (this.is('<')) this.tryTypeArgumentsInExpression(true);
        if (this.is('(')) this.parseArguments();
        e = { start, end: this.lastEnd, kind: 'new' };
      }
    } else {
      e = this.parsePrimary();
    }
    for (;;) {
      if (this.is('.') || this.is('?.')) {
        const optional = this.is('?.');
        this.next();
        if (optional && this.is('(')) { if (!allowCalls) break; this.parseArguments(); }
        else if (optional && this.is('[')) { this.next(); this.parseExpression(); this.expect(']'); }
        else if (optional && this.is('<')) {
          if (!this.tryTypeArgumentsInExpression(true)) this.unexpected();
          if (this.is('(')) this.parseArguments();
        } else if (this.tok.type === 'private') this.next();
        else this.parseIdentName();
        e = { start, end: this.lastEnd, kind: 'member' };
      } else if (this.is('[')) {
        this.next();
        const saved = this.noIn;
        this.noIn = false;
        this.parseExpression();
        this.noIn = saved;
        this.expect(']');
        e = { start, end: this.lastEnd, kind: 'member' };
      } else if (this.is('(') && allowCalls) {
        this.parseArguments();
        e = { start, end: this.lastEnd, kind: 'call' };
      } else if (this.tok.type === 'template') {
        this.parseTemplate();
        e = { start, end: this.lastEnd, kind: 'tagged' };
      } else if (this.is('!') && !this.tok.nl) {
        // non-null: the `!` is blanked
        this.blank(this.tok.start, this.tok.end);
        this.next();
        e = { start, end: this.lastEnd, kind: 'nonnull' };
      } else if (this.is('<')) {
        const exprEnd = this.lastEnd;
        if (!this.tryTypeArgumentsInExpression(allowCalls)) break;
        if (!(this.is('(') && allowCalls) && this.tok.type !== 'template') {
          // an instantiation expression: f<T>
          this.blank(exprEnd, this.lastEnd);
        }
        e = { start, end: this.lastEnd, kind: 'instantiation' };
      } else {
        break;
      }
    }
    return e;
  }

  // <T>( or <T>` or an instantiation expression, blanked; false when the
  // `<` is a comparison.
  tryTypeArgumentsInExpression(allowCalls = true) {
    return this.tryParse(() => {
      const start = this.tok.start;
      this.parseTypeArguments();
      const end = this.lastEnd;
      if (this.src[end] === '=' || this.src[end] === '>') return false;
      const t = this.tok;
      // what may follow type arguments in an expression, as TypeScript's
      // canFollowTypeArgumentsInExpression
      if (t.type === 'punct' && t.value === '(') { this.blank(start, end); return true; }
      if (t.type === 'template') { this.blank(start, end); return true; }
      if (t.type === 'punct' && (t.value === '<' || t.value === '>' || t.value === '+' || t.value === '-')) return false;
      if (t.nl) { this.blank(start, end); return true; }
      if (t.type === 'name' || t.type === 'num' || t.type === 'string' || t.type === 'bigint' || t.type === 'regex' ||
          t.type === 'private' || (t.type === 'punct' && ['{', '[', '!', '~', '++', '--', '...', '@', '#'].includes(t.value))) {
        if (!(t.type === 'name' && (t.value === 'as' || t.value === 'satisfies' || t.value === 'instanceof' || t.value === 'in'))) return false;
      }
      this.blank(start, end);
      void allowCalls;
      return true;
    });
  }

  parseArguments() {
    this.expect('(');
    const saved = this.noIn;
    this.noIn = false;
    while (!this.is(')')) {
      this.eat('...');
      this.parseAssign();
      if (!this.is(')')) this.expect(',');
    }
    this.noIn = saved;
    this.next();
  }

  parsePrimary() {
    const start = this.tok.start;
    const t = this.tok;
    switch (t.type) {
      case 'num': case 'string': case 'bigint':
        this.next();
        return { start, end: this.lastEnd, kind: 'literal' };
      case 'template':
        this.parseTemplate();
        return { start, end: this.lastEnd, kind: 'template' };
      case 'regex':
        this.next();
        return { start, end: this.lastEnd, kind: 'literal' };
      case 'private':
        this.unexpected();
        break;
      case 'eof':
        throw new ParseError(t.start, t.end, 'Expression expected');
      case 'punct':
        switch (t.value) {
          case '/': case '/=':
            this.readRegex();
            this.next();
            return { start, end: this.lastEnd, kind: 'literal' };
          case '(': {
            this.next();
            const saved = this.noIn;
            this.noIn = false;
            this.parseExpression();
            this.noIn = saved;
            this.expect(')');
            return { start, end: this.lastEnd, kind: 'paren' };
          }
          case '[': {
            this.next();
            while (!this.is(']')) {
              if (this.is(',')) { this.next(); continue; }
              this.eat('...');
              this.parseAssign();
              if (!this.is(']')) this.expect(',');
            }
            this.next();
            return { start, end: this.lastEnd, kind: 'array' };
          }
          case '{':
            this.parseObjectLiteral();
            return { start, end: this.lastEnd, kind: 'object' };
          case '@': {
            const decs = this.parseDecorators();
            this.parseClass(false, this.tok.start, decs);
            return { start, end: this.lastEnd, kind: 'class' };
          }
          case '#':
            this.unexpected();
        }
        throw new ParseError(t.start, t.end, 'Expression expected');
      case 'name':
        break;
    }
    if (!t.escaped) {
      switch (t.value) {
        case 'function': {
          this.next();
          const gen = this.eat('*');
          if (this.tok.type === 'name' && !this.is('(')) this.next();
          this.parseFunctionRest(false, gen, false);
          return { start, end: this.lastEnd, kind: 'function' };
        }
        case 'async': {
          const p = this.peek();
          if (p.type === 'name' && p.value === 'function' && !p.nl) {
            this.next();
            this.next();
            const gen = this.eat('*');
            if (this.tok.type === 'name' && !this.is('(')) this.next();
            this.parseFunctionRest(false, gen, true);
            return { start, end: this.lastEnd, kind: 'function' };
          }
          break;
        }
        case 'class':
          this.parseClass(false, start, []);
          return { start, end: this.lastEnd, kind: 'class' };
        case 'import': {
          this.next();
          if (this.eat('.')) { this.parseIdentName(); return { start, end: this.lastEnd, kind: 'meta' }; }
          if (!this.is('(')) this.unexpected();
          this.parseArguments();
          return { start, end: this.lastEnd, kind: 'call' };
        }
        case 'super': case 'this': case 'null': case 'true': case 'false':
          this.next();
          return { start, end: this.lastEnd, kind: 'literal' };
        case 'new':
          return this.parseLeftHandSide(true);
      }
      if (keywords.has(t.value) && !['yield', 'await', 'let'].includes(t.value)) {
        throw new ParseError(t.start, t.end, 'Expression expected');
      }
    }
    this.next();
    return { start, end: this.lastEnd, kind: 'ident', name: t.value };
  }

  parseTemplate() {
    while (!this.tok.tail) {
      this.next();
      const saved = this.noIn;
      this.noIn = false;
      this.parseExpression();
      this.noIn = saved;
      if (!this.is('}')) this.expect('}');
      this.continueTemplate();
    }
    this.next();
  }

  parseObjectLiteral() {
    this.expect('{');
    const saved = this.noIn;
    this.noIn = false;
    while (!this.is('}')) {
      if (this.eat('...')) {
        this.parseAssign();
      } else {
        this.parseObjectMember();
      }
      if (!this.is('}')) this.expect(',');
    }
    this.noIn = saved;
    this.next();
  }

  parseObjectMember() {
    let isAsync = false;
    let isGenerator = false;
    let kind = 'init';
    if (this.isName('async') && this.isKeyAhead(this.peek()) && !this.peek().nl) { this.next(); isAsync = true; }
    if (this.is('*')) { this.next(); isGenerator = true; }
    if ((this.isName('get') || this.isName('set')) && !isAsync && !isGenerator && this.isKeyAhead(this.peek())) {
      kind = this.tok.value;
      this.next();
    }
    const keyTok = this.tok;
    if (this.is('[')) {
      this.next();
      this.parseAssign();
      this.expect(']');
    } else if (this.tok.type === 'name' || this.tok.type === 'string' || this.tok.type === 'num' || this.tok.type === 'bigint') {
      this.next();
    } else {
      this.unexpected();
    }
    if (kind === 'get') {
      // amaro blanks what is between the parentheses of a getter
      if (this.is('<')) this.parseTypeParameters(true);
      const lp = this.tok;
      this.parseParamsNoEdit();
      const rp = this.tokens[this.tokens.length - 2];
      this.blank(lp.end, rp.start);
      if (this.is(':')) this.parseReturnTypeAnnotation();
      this.parseFunctionBody();
      return;
    }
    if (kind === 'set') {
      if (this.is('<')) this.parseTypeParameters(true);
      this.parseParams();
      if (this.is(':')) this.parseReturnTypeAnnotation();
      this.parseFunctionBody();
      return;
    }
    if (this.is('(') || this.is('<')) {
      this.parseFunctionRest(false, isGenerator, isAsync);
      return;
    }
    if (this.eat(':')) {
      this.parseAssign();
      return;
    }
    // shorthand, maybe with a default (in a pattern)
    if (keyTok.type !== 'name') this.unexpected();
    if (this.eat('=')) this.parseAssign();
  }

  parseParamsNoEdit() {
    const s = this.reps.length;
    this.parseParams();
    this.reps.length = s;
  }
}

// ── Output ───────────────────────────────────────────────────────────────────

function isKeptInBlank(c) {
  return c === 0x09 || c === 0x0B || c === 0x0C || c === 0xFEFF || c === 0x20 || c === 0xA0 || c === 0x1680 ||
    (c >= 0x2000 && c <= 0x200A) || c === 0x202F || c === 0x205F || c === 0x3000 ||
    c === 0x0A || c === 0x0D || c === 0x2028 || c === 0x2029;
}

// Each character of a blanked span becomes white space as long, in UTF-8,
// as it was: amaro writes a space, a no-break space or an en space, so
// that columns stay where they were.
function blankText(s) {
  let out = '';
  for (const ch of s) {
    const c = ch.codePointAt(0);
    if (isKeptInBlank(c)) out += ch;
    else if (c < 0x80) out += ' ';
    else if (c < 0x800) out += '\u00a0';
    else if (c < 0x10000) out += '\u2002';
    else out += ' \ufeff';
  }
  return out;
}

function render(src, reps, overs) {
  if (!reps.length && !overs.length) return src;
  const marks = new Uint8Array(src.length);
  for (const [s, e] of reps) for (let i = s; i < e; i++) marks[i] = 1;
  let out = '';
  let i = 0;
  const overAt = new Map();
  for (const [p, ch] of overs) overAt.set(p, ch);
  while (i < src.length) {
    if (marks[i]) {
      let j = i;
      while (j < src.length && marks[j]) j++;
      out += blankText(src.slice(i, j));
      i = j;
    } else {
      let j = i;
      while (j < src.length && !marks[j]) j++;
      out += src.slice(i, j);
      i = j;
    }
  }
  if (overAt.size) {
    // positions in UTF-16 units; blanking keeps them
    const arr = out.split('');
    for (const [p, ch] of overAt) {
      if (p >= arr.length) continue;
      if (ch.length === 1) arr[p] = ch;
      else { arr[p] = ch[0]; for (let k = 1; k < ch.length && p + k < arr.length; k++) arr[p + k] = ch[k]; }
    }
    out = arr.join('');
  }
  return out;
}

// strip(source) → { code } or { error: { code, message, start, end } }
function strip(src) {
  let p;
  try {
    p = new Parser(src);
    p.parseProgram();
  } catch (e) {
    if (!(e instanceof ParseError)) throw e;
    return { error: { code: 'InvalidSyntax', message: e.message, start: e.start, end: e.end } };
  }
  if (p.modErrs.length || p.unsup.length) {
    const list = p.modErrs.length ? p.modErrs : p.unsup;
    const u = list.reduce((a, b) => (b.start < a.start ? b : a));
    return { error: { code: 'UnsupportedSyntax', message: u.message, start: u.start, end: u.end } };
  }
  return { code: render(src, p.reps, p.overs) };
}

// The columns a character takes in a terminal, as unicode-width counts.
function charWidth(c) {
  if (c === 0) return 0;
  if (c < 0x300) return 1;
  if ((c >= 0x300 && c <= 0x36F) || (c >= 0x200B && c <= 0x200F) || (c >= 0xFE00 && c <= 0xFE0F) ||
      (c >= 0x20D0 && c <= 0x20FF) || (c >= 0xE0100 && c <= 0xE01EF)) return 0;
  if ((c >= 0x1100 && c <= 0x115F) || (c >= 0x2E80 && c <= 0x303E) || (c >= 0x3041 && c <= 0x33FF) ||
      (c >= 0x3400 && c <= 0x4DBF) || (c >= 0x4E00 && c <= 0x9FFF) || (c >= 0xA000 && c <= 0xA4CF) ||
      (c >= 0xAC00 && c <= 0xD7A3) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFE30 && c <= 0xFE4F) ||
      (c >= 0xFF00 && c <= 0xFF60) || (c >= 0xFFE0 && c <= 0xFFE6) || (c >= 0x1F300 && c <= 0x1F64F) ||
      (c >= 0x1F900 && c <= 0x1F9FF) || (c >= 0x1FA70 && c <= 0x1FAFF) || (c >= 0x1F680 && c <= 0x1F6FF) ||
      (c >= 0x20000 && c <= 0x3FFFD)) return 2;
  return 1;
}

// A line as miette shows it: tabs to the next stop of four columns.
function expandTabs(line, startCol = 0) {
  let out = '';
  let col = startCol;
  for (const ch of line) {
    if (ch === '\t') {
      const n = 4 - (col % 4);
      out += ' '.repeat(n);
      col += n;
    } else {
      out += ch;
      col += charWidth(ch.codePointAt(0));
    }
  }
  return { text: out, col };
}

// The snippet amaro's errors carry, as miette draws it: the line before,
// the lines of the span (carets under one line, `>` beside several), the
// line after unless it is empty.
function snippet(src, start, end) {
  const lines = src.split('\n').map((l) => (l.endsWith('\r') ? l.slice(0, -1) : l));
  const starts = [0];
  for (let i = 0; i < src.length; i++) if (src.charCodeAt(i) === 10) starts.push(i + 1);
  const lineOf = (p) => {
    let lo = 0, hi = starts.length - 1;
    while (lo < hi) {
      const mid = (lo + hi + 1) >> 1;
      if (starts[mid] <= p) lo = mid; else hi = mid - 1;
    }
    return lo;
  };
  const l1 = lineOf(start);
  const l2 = Math.max(l1, lineOf(Math.max(start, end - 1)));
  const show = (l) => expandTabs(lines[l]).text;
  const out = [];
  const hasNext = l2 + 1 < lines.length && lines[l2 + 1] !== '';
  if (start >= src.length) {
    // at the end of the source miette draws no carets
    if (l1 > 0) out.push(show(l1 - 1));
    out.push(show(l1));
  } else if (l1 === l2) {
    if (l1 > 0) out.push(show(l1 - 1));
    out.push(show(l1));
    const line = lines[l1];
    const c0 = Math.min(start - starts[l1], line.length);
    const c1 = Math.min(Math.max(end - starts[l1], c0), line.length);
    const pre = expandTabs(line.slice(0, c0));
    const span = expandTabs(line.slice(c0, c1), pre.col);
    out.push(' '.repeat(pre.col) + '^'.repeat(Math.max(1, span.col - pre.col)));
    if (hasNext) out.push(show(l2 + 1));
  } else {
    if (l1 > 0) out.push('    ' + show(l1 - 1));
    for (let l = l1; l <= l2; l++) out.push((l === l1 || l === l2 ? '  > ' : '    ') + show(l));
    if (hasNext) out.push('    ' + show(l2 + 1));
  }
  return { line: l1 + 1, text: out.join('\n') + '\n' };
}

module.exports = { strip, snippet, Parser, ParseError };
