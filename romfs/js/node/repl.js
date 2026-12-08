// node:repl: the read-eval-print loop on readline, as Node's: its prompts,
// multi-line input, `_` and `_error`, the dot commands, top-level await and
// the "Uncaught" errors with the REPL's own frames cut off.
'use strict';

const { Interface } = require('readline');
const vm = require('vm');
const fs = require('fs');
const { inspect } = require('util');
const { Console } = require('console');
const Module = require('module');

const REPL_MODE_SLOPPY = Symbol('repl-sloppy');
const REPL_MODE_STRICT = Symbol('repl-strict');
const kBufferedCommand = Symbol('bufferedCommand');
const kPending = Symbol('kPending');   // commands still awaiting
const kOnLine = Symbol('kOnLine');

let replCount = 0;   // REPL1, REPL2...: the file name of each command

class Recoverable extends SyntaxError {
  constructor(err) {
    super();
    this.err = err;
  }
}

const writer = (obj) => inspect(obj, writer.options);
writer.options = { ...inspect.defaultOptions, showProxy: true };

// The globals of a new context, which the REPL's own context does not copy.
let globalBuiltins;
function builtinGlobals() {
  if (!globalBuiltins) globalBuiltins = new Set(vm.runInNewContext('Object.getOwnPropertyNames(globalThis)'));
  return globalBuiltins;
}

// Whether more lines could complete code: the error is at the end of the
// input, or a template, a comment or a continued string is still open.
function isRecoverableError(e, code) {
  if (/^\s*\{/.test(code) && isRecoverableError(e, `(${code}`)) return true;
  if (!e || e.name !== 'SyntaxError') return false;
  if (e.message === 'Unexpected end of input') return true;
  return openAtEnd(code);
}

function openAtEnd(code) {
  const stack = [];   // '`' for a template, '{' for a ${} in one
  let i = 0;
  const n = code.length;
  while (i < n) {
    const c = code[i];
    const top = stack[stack.length - 1];
    if (top === '`') {
      if (c === '\\') i += 2;
      else if (c === '`') { stack.pop(); i++; } else if (c === '$' && code[i + 1] === '{') { stack.push('{'); i += 2; } else i++;
      continue;
    }
    if (c === '/' && code[i + 1] === '*') {
      const end = code.indexOf('*/', i + 2);
      if (end < 0) return true;
      i = end + 2;
    } else if (c === '/' && code[i + 1] === '/') {
      const end = code.indexOf('\n', i);
      i = end < 0 ? n : end;
    } else if (c === '\'' || c === '"') {
      let j = i + 1;
      while (j < n && code[j] !== c && code[j] !== '\n') j += code[j] === '\\' ? 2 : 1;
      if (j >= n || code[j] === '\n') {
        // A string open at the end: continued by a backslash before the newline.
        return /\\(?:\r\n?|\n|\u2028|\u2029)$/.test(code.slice(i, j + 1)) && j + 1 >= n;
      }
      i = j + 1;
    } else if (c === '`') {
      stack.push('`');
      i++;
    } else if (c === '{' && stack.length) {
      stack.push('{');
      i++;
    } else if (c === '}' && top === '{') {
      stack.pop();
      i++;
    } else i++;
  }
  return stack.includes('`');
}

// `const x = await y` and the like, as Node's REPL runs them: in an async
// function whose declarations stay global.
function processTopLevelAwait(code) {
  if (!/\bawait\b/.test(code)) return null;
  const trimmed = code.trim().replace(/;$/, '');
  const asExpression = `(async () => { return (${trimmed}\n) })()`;
  try {
    new vm.Script(asExpression);
    return asExpression;
  } catch {}
  const hoisted = [];
  const body = code.replace(/^(\s*)(const|let|var)\s+([A-Za-z_$][\w$]*)\s*=/gm, (m, sp, kind, name) => {
    hoisted.push(`${kind === 'var' ? 'var' : 'let'} ${name};`);
    return `${sp}void (${name} =`;
  }).replace(/void \(([A-Za-z_$][\w$]*) =([^\n;]*)(;?)$/gm, 'void ($1 =$2)$3');
  const wrapped = `${hoisted.join(' ')}(async () => { ${body}\n})()`;
  try {
    new vm.Script(wrapped);
    return wrapped;
  } catch {
    return null;
  }
}

function REPLServer(prompt, stream, eval_, useGlobal, ignoreUndefined, replMode) {
  if (!(this instanceof REPLServer)) return new REPLServer(prompt, stream, eval_, useGlobal, ignoreUndefined, replMode);
  let options;
  if (prompt !== null && typeof prompt === 'object') {
    options = { ...prompt };
    stream = options.stream || options.socket;
    eval_ = options.eval;
    useGlobal = options.useGlobal;
    ignoreUndefined = options.ignoreUndefined;
    prompt = options.prompt;
    replMode = options.replMode;
  } else {
    options = {};
  }
  if (!options.input && !options.output) {
    stream ||= process;
    options.input = stream.stdin || stream;
    options.output = stream.stdout || stream;
  }
  if (options.terminal === undefined) options.terminal = Boolean(options.output.isTTY);
  options.terminal = Boolean(options.terminal);
  if (options.terminal && options.useColors === undefined) {
    options.useColors = typeof options.output.hasColors === 'function' ? options.output.hasColors() : true;
  }

  this.useColors = Boolean(options.useColors);
  this.useGlobal = Boolean(useGlobal);
  this.ignoreUndefined = Boolean(ignoreUndefined);
  this.replMode = replMode || REPL_MODE_SLOPPY;
  this.underscoreAssigned = false;
  this.last = undefined;
  this.underscoreErrAssigned = false;
  this.lastError = undefined;
  this.breakEvalOnSigint = Boolean(options.breakEvalOnSigint);
  this.editorMode = false;
  this._initialPrompt = prompt === undefined ? '> ' : `${prompt}`;
  this[kBufferedCommand] = '';
  this[kPending] = 0;

  Function.prototype.call.call(Interface, this, {
    input: options.input,
    output: options.output,
    completer: options.completer || ((line, cb) => this.complete(line, cb)),
    terminal: options.terminal,
    historySize: options.historySize,
    prompt: this._initialPrompt,
  });

  this.commands = { __proto__: null };
  defineDefaultCommands(this);
  this.writer = options.writer || writer;
  if (this.writer === writer) {
    writer.options.colors = this.useColors;
    if (options[Symbol.for('nodejs.repl.writerOptions')]) Object.assign(writer.options, options[Symbol.for('nodejs.repl.writerOptions')]);
  }
  this.eval = eval_ || defaultEval;
  this.lines = [];
  this.lines.level = [];
  this.resetContext();

  this.on('line', (cmd) => this[kOnLine](cmd));
  this.on('SIGINT', () => {
    if (this[kBufferedCommand] || this.line) {
      this.clearBufferedCommand();
      this.output.write('\n');
      this.displayPrompt();
    } else {
      this.output.write('(To exit, press Ctrl+C again or Ctrl+D or type .exit)\n');
      this.displayPrompt();
    }
  });
  // The end of input waits for the commands still awaiting, as Node's.
  this.once('close', () => {
    if (this[kPending]) this.once('idle', () => this.emit('exit'));
    else this.emit('exit');
  });
  this.displayPrompt();
}
Object.setPrototypeOf(REPLServer.prototype, Interface.prototype);
Object.setPrototypeOf(REPLServer, Interface);

REPLServer.prototype.close = function close() {
  if (this.terminal && this.historyManager && this.historyManager.isFlushing) return;
  Interface.prototype.close.call(this);
};

// A line of input: a dot command, or code to run once complete (lines come
// on while a command awaits, as in Node).
REPLServer.prototype[kOnLine] = function onLine(cmd) {
  const self = this;
  cmd = cmd || '';
  if (this.editorMode) {
    this[kBufferedCommand] += cmd + '\n';
    this.lines.push(cmd);
    return;
  }
  const trimmedCmd = cmd.trim();
  if (trimmedCmd && trimmedCmd[0] === '.' && trimmedCmd[1] !== '.' && Number.isNaN(parseFloat(trimmedCmd))) {
    const matches = /^\.([^\s]+)\s*(.*)$/.exec(trimmedCmd);
    const keyword = matches && matches[1];
    const rest = matches && matches[2];
    if (this.parseREPLKeyword(keyword, rest) === true) return;
    if (!this[kBufferedCommand]) {
      this.output.write('Invalid REPL keyword\n');
      finish(null);
      return;
    }
  }
  const evalCmd = this[kBufferedCommand] + cmd + '\n';
  this[kPending]++;
  let done = false;
  this.eval(evalCmd, this.context, `REPL${++replCount}`, function evalDone(e, ret, threw) {
    if (!done) {
      done = true;
      if (--self[kPending] === 0) process.nextTick(() => { if (!self[kPending]) self.emit('idle'); });
    }
    // A line that threw as it ran is not kept for .save: in Node its REPL's
    // domain takes the error before finish.
    if (threw === true) {
      self._handleError(e);
      return;
    }
    Reflect.apply(finish, this, arguments);
  });

  function finish(e, ret) {
    self.lines.push(cmd);   // what .save writes
    if (e) {
      if (e instanceof Recoverable) {
        self[kBufferedCommand] += cmd + '\n';
        self.displayPrompt();
        return;
      }
      self._handleError(e.err || e);
    }
    self.clearBufferedCommand();
    // Only a value given prints: an empty line or a bad keyword does not.
    if (!e && arguments.length >= 2 && (!self.ignoreUndefined || ret !== undefined)) {
      if (!self.underscoreAssigned) self.last = ret;
      self.output.write(self.writer(ret) + '\n');
    }
    if (!e) self.displayPrompt();
  }
};

REPLServer.prototype._handleError = function _handleError(e) {
  let errStack = '';
  if (typeof e === 'object' && e !== null) {
    if (typeof e.stack === 'string') {
      if (e.name === 'SyntaxError') {
        e.stack = e.stack.replace(/^REPL\d+:\d+\r?\n/, '').replace(/^\s+at\s.*\n?/gm, '');
      } else {
        // The frames of the REPL's own code: from its command down.
        const lines = e.stack.split('\n');
        let cut = -1;
        for (let i = lines.length - 1; i > 0; i--) {
          if (/^\s+at REPL\d+:\d+:\d+$/.test(lines[i]) || /^\s+at (?:async )?REPL\d+:\d+:\d+$/.test(lines[i])) {
            cut = i;
            break;
          }
        }
        if (cut > 0) e.stack = lines.slice(0, cut).join('\n');
      }
    }
    if (!this.underscoreErrAssigned) this.lastError = e;
  } else if (!this.underscoreErrAssigned) {
    this.lastError = e;
  }
  errStack = this.writer(e);
  if (typeof e === 'object' && e !== null && e instanceof Error && errStack[0] === '[' && errStack[errStack.length - 1] === ']') {
    errStack = errStack.slice(1, -1);
  }
  const lines = errStack.split(/(?<=\n)/);
  let matched = false;
  errStack = '';
  for (const line of lines) {
    if (!matched && /^\[?([A-Z][a-z0-9_]*)*Error/.test(line)) {
      errStack += writer.options.breakLength >= line.length ? `Uncaught ${line}` : `Uncaught:\n${line}`;
      matched = true;
    } else {
      errStack += line;
    }
  }
  if (!matched) errStack = `Uncaught${lines.length === 1 ? ' ' : ':\n'}${errStack}`;
  if (!errStack.endsWith('\n')) errStack += '\n';
  this.output.write(errStack);
  this.clearBufferedCommand();
  this.lines.level = [];
  this.displayPrompt();
};

REPLServer.prototype.createContext = function createContext() {
  let context;
  if (this.useGlobal) {
    context = globalThis;
  } else {
    context = vm.createContext();
    const own = builtinGlobals();
    for (const name of Object.getOwnPropertyNames(globalThis)) {
      if (own.has(name) || name === 'console' || name === 'global') continue;
      Object.defineProperty(context, name, { __proto__: null, ...Object.getOwnPropertyDescriptor(globalThis, name) });
    }
    context.global = context;
    Object.defineProperty(context, 'console', { configurable: true, writable: true, value: new Console(this.output) });
  }
  const replModule = new Module('<repl>');
  replModule.paths = Module._resolveLookupPaths('<repl>', null) || [];
  Object.defineProperty(context, 'module', { configurable: true, writable: true, value: replModule });
  Object.defineProperty(context, 'require', { configurable: true, writable: true, value: Module.createRequire(`${process.cwd()}/<repl>`) });
  addBuiltinLibsToObject(context);
  return context;
};

// Each built-in module as a global of the REPL: `fs`, `path`, `os`...
function addBuiltinLibsToObject(object) {
  for (const name of Module.builtinModules) {
    if (name.startsWith('_') || name.includes('/') || name in object) continue;
    Object.defineProperty(object, name, {
      configurable: true,
      enumerable: false,
      get() {
        const lib = require(name);
        Object.defineProperty(object, name, { configurable: true, writable: true, enumerable: false, value: lib });
        return lib;
      },
      set(val) {
        Object.defineProperty(object, name, { configurable: true, writable: true, enumerable: true, value: val });
      },
    });
  }
}

REPLServer.prototype.resetContext = function resetContext() {
  this.context = this.createContext();
  this.underscoreAssigned = false;
  this.underscoreErrAssigned = false;
  this.lines = [];
  this.lines.level = [];
  Object.defineProperty(this.context, '_', {
    configurable: true,
    get: () => this.last,
    set: (value) => {
      this.last = value;
      if (!this.underscoreAssigned) {
        this.underscoreAssigned = true;
        this.output.write('Expression assignment to _ now disabled.\n');
      }
    },
  });
  Object.defineProperty(this.context, '_error', {
    configurable: true,
    get: () => this.lastError,
    set: (value) => {
      this.lastError = value;
      if (!this.underscoreErrAssigned) {
        this.underscoreErrAssigned = true;
        this.output.write('Expression assignment to _error now disabled.\n');
      }
    },
  });
  this.emit('reset', this.context);
};

REPLServer.prototype.displayPrompt = function displayPrompt(preserveCursor) {
  let prompt = this._initialPrompt;
  if (this[kBufferedCommand].length) {
    prompt = '...';
    const len = this.lines.level.length ? this.lines.level.length - 1 : 0;
    prompt += '..'.repeat(len) + ' ';
  }
  Interface.prototype.setPrompt.call(this, prompt);
  this.prompt(preserveCursor);
};

REPLServer.prototype.setPrompt = function setPrompt(prompt) {
  this._initialPrompt = prompt;
  Interface.prototype.setPrompt.call(this, prompt);
};

REPLServer.prototype.clearBufferedCommand = function clearBufferedCommand() {
  this[kBufferedCommand] = '';
};

REPLServer.prototype.parseREPLKeyword = function parseREPLKeyword(keyword, rest) {
  const cmd = this.commands[keyword];
  if (cmd) {
    cmd.action.call(this, rest);
    return true;
  }
  return false;
};

REPLServer.prototype.defineCommand = function defineCommand(keyword, cmd) {
  if (typeof cmd === 'function') cmd = { action: cmd };
  else if (typeof cmd.action !== 'function') throw internal.argTypeError('cmd.action', 'Function', cmd.action);
  this.commands[keyword] = cmd;
};

// Completion: the properties of the expression before the last dot, or the
// globals and keywords for a bare word.
REPLServer.prototype.complete = function complete(line, callback) {
  const m = /(?:^|[^\w$.])((?:[A-Za-z_$][\w$]*\.)*)([A-Za-z_$][\w$]*)?$/.exec(line);
  const base = m ? m[1].replace(/\.$/, '') : '';
  const word = (m && m[2]) || '';
  let names = [];
  try {
    if (base) {
      let obj = this.useGlobal ? vm.runInThisContext(base) : vm.runInContext(base, this.context);
      const seen = new Set();
      for (; obj !== null && obj !== undefined; obj = Object.getPrototypeOf(Object(obj))) {
        for (const k of Object.getOwnPropertyNames(Object(obj))) if (/^[A-Za-z_$][\w$]*$/.test(k)) seen.add(k);
        if (seen.size > 1000) break;
      }
      names = [...seen].map((k) => `${base}.${k}`);
    } else {
      names = [...new Set([...Object.getOwnPropertyNames(this.context), ...Object.getOwnPropertyNames(globalThis),
        'async', 'await', 'break', 'case', 'catch', 'class', 'const', 'continue', 'debugger', 'default', 'delete', 'do',
        'else', 'export', 'extends', 'false', 'finally', 'for', 'function', 'if', 'import', 'in', 'instanceof', 'let',
        'new', 'null', 'return', 'super', 'switch', 'this', 'throw', 'true', 'try', 'typeof', 'var', 'void', 'while',
        'with', 'yield'])];
    }
  } catch {}
  const prefix = base ? `${base}.${word}` : word;
  const hits = names.filter((n) => n.startsWith(prefix)).sort();
  callback(null, [hits, prefix]);
};


function defaultEval(code, context, file, cb) {
  const self = this;
  let result;
  let script;
  let wrappedErr;
  let err = null;
  let wrappedCmd = false;
  let awaitPromise = false;
  const input = code;
  // `{ a: 1 }` is an object, not a block, when it can be one.
  if (/^\s*\{/.test(code) && !/;\s*$/.test(code) && isValidSyntax(code)) {
    code = `(${code.trim()})\n`;
    wrappedCmd = true;
  }
  if (code.includes('await')) {
    let plain = true;
    try { new vm.Script(code); } catch { plain = false; }
    if (!plain) {
      const wrapped = processTopLevelAwait(code);
      if (wrapped !== null) {
        code = wrapped;
        wrappedCmd = true;
        awaitPromise = true;
      }
    }
  }
  if (code === '\n') return cb(null);
  for (;;) {
    try {
      if (self.replMode === REPL_MODE_STRICT && !/^\s*$/.test(code)) code = `'use strict'; void 0;\n${code}`;
      script = new vm.Script(code, { filename: file, displayErrors: true });
    } catch (e) {
      if (wrappedCmd) {
        wrappedCmd = false;
        awaitPromise = false;
        code = input;
        wrappedErr = e;
        continue;
      }
      const error = wrappedErr || e;
      err = isRecoverableError(error, code) ? new Recoverable(error) : error;
    }
    break;
  }
  if (!err) {
    try {
      const scriptOptions = { displayErrors: false, breakOnSigint: self.breakEvalOnSigint };
      result = self.useGlobal ? script.runInThisContext(scriptOptions) : script.runInContext(context, scriptOptions);
    } catch (e) {
      return cb(e, undefined, true);
    }
    if (awaitPromise) {
      Promise.resolve(result).then((value) => cb(null, value), (e) => cb(e, undefined, true));
      return;
    }
  }
  cb(err, result);
}

function defineDefaultCommands(repl) {
  repl.defineCommand('break', {
    help: 'Sometimes you get stuck, this gets you out',
    action() {
      this.clearBufferedCommand();
      this.displayPrompt();
    },
  });
  repl.defineCommand('clear', {
    help: repl.useGlobal ? 'Alias for .break' : 'Break, and also clear the local context',
    action() {
      this.clearBufferedCommand();
      if (!this.useGlobal) {
        this.output.write('Clearing context...\n');
        this.resetContext();
      }
      this.displayPrompt();
    },
  });
  repl.defineCommand('exit', {
    help: 'Exit the REPL',
    action() { this.close(); },
  });
  repl.defineCommand('help', {
    help: 'Print this help message',
    action() {
      const names = Object.keys(this.commands).sort();
      const longest = Math.max(...names.map((n) => n.length));
      for (const name of names) {
        const cmd = this.commands[name];
        const spaces = ' '.repeat(longest - name.length + 3);
        this.output.write(`.${name}${cmd.help ? spaces + cmd.help : ''}\n`);
      }
      this.output.write('\nPress Ctrl+C to abort current expression, Ctrl+D to exit the REPL\n');
      this.displayPrompt();
    },
  });
  repl.defineCommand('save', {
    help: 'Save all evaluated commands in this REPL session to a file',
    action(file) {
      try {
        fs.writeFileSync(file, this.lines.join('\n'));
        this.output.write(`Session saved to: ${file}\n`);
      } catch {
        this.output.write(`Failed to save: ${file}\n`);
      }
      this.displayPrompt();
    },
  });
  repl.defineCommand('load', {
    help: 'Load JS from a file into the REPL session',
    action(file) {
      try {
        const stats = fs.statSync(file);
        if (stats && stats.isFile()) {
          // As Node's: the file goes in as editor-mode lines, then an empty
          // line runs them all.
          this.editorMode = true;
          const data = fs.readFileSync(file, 'utf8');
          this.write(data);
          this.editorMode = false;
          this.setPrompt(this._initialPrompt);
          this.write('\n');
        } else {
          this.output.write(`Failed to load: ${file} is not a valid file\n`);
        }
      } catch {
        this.output.write(`Failed to load: ${file}\n`);
      }
      this.displayPrompt();
    },
  });
  if (repl.terminal) {
    repl.defineCommand('editor', {
      help: 'Enter editor mode',
      action() {
        this.editorMode = true;
        this.output.write('// Entering editor mode (Ctrl+D to finish, Ctrl+C to cancel)\n');
        this.displayPrompt();
      },
    });
  }
}

function start(prompt, source, eval_, useGlobal, ignoreUndefined, replMode) {
  return new REPLServer(prompt, source, eval_, useGlobal, ignoreUndefined, replMode);
}

// Whether input parses, as a program or as an expression (`_=input`), with
// await allowed at its top.
function isValidSyntax(input) {
  for (const code of [input, `_=${input}`, `(async () => {\n${input}\n})`, `(async () => {\n_=${input}\n})`]) {
    try {
      new vm.Script(code);
      return true;
    } catch {}
  }
  return false;
}

module.exports = {
  start,
  writer,
  REPLServer,
  REPL_MODE_SLOPPY,
  REPL_MODE_STRICT,
  Recoverable,
  isValidSyntax,
};
