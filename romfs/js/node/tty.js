// node:tty, and the streams of process.stdin, stdout and stderr. The output
// goes to the command's output at once (nx.write); the input is what the
// command was given on its standard input.
'use strict';

const { Writable, Readable } = require('stream');
const {
  codes: { ERR_INVALID_FD },
} = require('internal/errors');

const nx = internal.nx;

const COLORS_2 = 1;
const COLORS_16 = 4;
const COLORS_256 = 8;
const COLORS_16m = 24;

function isatty(fd) {
  return Number.isInteger(fd) && fd >= 0 && fd <= 2147483647 && nx.isatty(fd);
}

// The colours a terminal shows: Node's lib/internal/tty.js getColorDepth.
const TERM_ENVS = {
  'eterm': COLORS_16, 'cons25': COLORS_16, 'console': COLORS_16, 'cygwin': COLORS_16, 'dtterm': COLORS_16,
  'gnome': COLORS_16, 'hurd': COLORS_16, 'jfbterm': COLORS_16, 'konsole': COLORS_16, 'kterm': COLORS_16,
  'mlterm': COLORS_16, 'mosh': COLORS_16m, 'putty': COLORS_16, 'st': COLORS_16, 'rxvt-unicode-24bit': COLORS_16m,
  'terminator': COLORS_16m, 'xterm-kitty': COLORS_16m,
};
const CI_ENVS_MAP = { APPVEYOR: COLORS_256, BUILDKITE: COLORS_256, CIRCLECI: COLORS_16m, DRONE: COLORS_256,
  GITEA_ACTIONS: COLORS_16m, GITHUB_ACTIONS: COLORS_16m, GITLAB_CI: COLORS_256, TRAVIS: COLORS_256 };
const TERM_ENVS_REG_EXP = [/ansi/, /color/, /linux/, /direct/, /^con[0-9]*x[0-9]/, /^rxvt/, /^screen/, /^xterm/, /^vt100/, /^vt220/];

function getColorDepth(env = process.env) {
  if (env.FORCE_COLOR !== undefined) {
    switch (env.FORCE_COLOR) {
      case '': case '1': case 'true': return COLORS_16;
      case '2': return COLORS_256;
      case '3': return COLORS_16m;
      default: return COLORS_2;
    }
  }
  if (env.NODE_DISABLE_COLORS !== undefined || env.NO_COLOR !== undefined || env.TERM === 'dumb') return COLORS_2;
  if (env.TMUX) return COLORS_16m;
  if (env.CI) {
    for (const k of Object.keys(CI_ENVS_MAP)) if (k in env) return CI_ENVS_MAP[k];
    if (env.CI_NAME === 'codeship') return COLORS_256;
    return COLORS_2;
  }
  if ('TEAMCITY_VERSION' in env) return /^(9\.(0*[1-9]\d*)\.|\d{2,}\.)/.test(env.TEAMCITY_VERSION) ? COLORS_16 : COLORS_2;
  switch (env.TERM_PROGRAM) {
    case 'iTerm.app':
      if (!env.TERM_PROGRAM_VERSION || /^[0-2]\./.test(env.TERM_PROGRAM_VERSION)) return COLORS_256;
      return COLORS_16m;
    case 'HyperTerm': case 'MacTerm': return COLORS_16m;
    case 'Apple_Terminal': return COLORS_256;
  }
  if (env.COLORTERM === 'truecolor' || env.COLORTERM === '24bit') return COLORS_16m;
  if (env.TERM) {
    if (/truecolor/.test(env.TERM)) return COLORS_16m;
    if (/^xterm-256/.test(env.TERM)) return COLORS_256;
    const termEnv = env.TERM.toLowerCase();
    if (TERM_ENVS[termEnv]) return TERM_ENVS[termEnv];
    if (TERM_ENVS_REG_EXP.some((term) => term.test(termEnv))) return COLORS_16;
  }
  if (env.COLORTERM) return COLORS_16;
  return COLORS_2;
}

function hasColors(count, env) {
  if (env === undefined && (count === undefined || (typeof count === 'object' && count !== null))) {
    env = count;
    count = 16;
  } else if (count === undefined) count = 16;
  return count <= 2 ** getColorDepth(env);
}

// stderr and stdout keep their file descriptor open: destroying one only ends it.
function dummyDestroy(err, cb) {
  cb(err);
  this._undestroy();
  if (!this._writableState.emitClose) process.nextTick(() => this.emit('close'));
}

class WriteStream extends Writable {
  constructor(fd, tty = isatty(fd)) {
    if (!Number.isInteger(fd) || fd < 0) throw new ERR_INVALID_FD(fd);
    super({ decodeStrings: false, emitClose: false, autoDestroy: true });
    this.fd = fd;
    this._type = tty ? 'tty' : 'pipe';
    this._isStdio = fd <= 2;
    this._handle = { fd, setBlocking() { return 0; }, getWindowSize() { return 0; } };
    if (tty) {
      this.isTTY = true;
      this._refreshSize();
    }
  }
  _write(chunk, encoding, cb) {
    try {
      nx.write(this.fd, typeof chunk === 'string' && encoding !== 'utf8' && encoding !== 'utf-8' && encoding !== 'buffer'
        ? require('buffer').Buffer.from(chunk, encoding) : chunk);
    } catch (e) {
      cb(e);
      return;
    }
    cb();
  }
  _destroy(err, cb) {
    if (this._isStdio) dummyDestroy.call(this, err, cb);
    else cb(err);
  }
  destroySoon() { this.destroy(); }
  _refreshSize() {
    const env = process.env;
    this.columns = +env.COLUMNS > 0 ? +env.COLUMNS : 80;
    this.rows = +env.LINES > 0 ? +env.LINES : 24;
  }
  getWindowSize() { return [this.columns || 80, this.rows || 24]; }
  getColorDepth(env) { return getColorDepth(env); }
  hasColors(count, env) { return hasColors(count, env); }
  cursorTo(x, y, cb) { return require('readline').cursorTo(this, x, y, cb); }
  moveCursor(dx, dy, cb) { return require('readline').moveCursor(this, dx, dy, cb); }
  clearLine(dir, cb) { return require('readline').clearLine(this, dir, cb); }
  clearScreenDown(cb) { return require('readline').clearScreenDown(this, cb); }
}
WriteStream.prototype.isTTY = false;

// Standard input: the bytes the command was given, then the end.
class ReadStream extends Readable {
  constructor(fd, tty = isatty(fd)) {
    if (!Number.isInteger(fd) || fd < 0) throw new ERR_INVALID_FD(fd);
    super({ highWaterMark: 65536 });
    this.fd = fd;
    this._type = tty ? 'tty' : 'pipe';
    this._isStdio = fd === 0;
    this._done = false;
    this._handle = { fd, setBlocking() { return 0; }, setRawMode() { return 0; } };
    if (tty) {
      this.isTTY = true;
      this.isRaw = false;
    }
  }
  _read() {
    if (this._done) return;
    // A raw terminal (an MCP server's line to OpenCodeNX): its bytes as they
    // come, looked for every 10 ms while the stream wants more.
    if (this.fd === 0 && nx.ttyRaw && nx.ttyRaw()) {
      if (this._ttyTimer) return;
      const d = nx.ttyRead(0);
      if (d === null) {
        this._done = true;
        this.push(null);
      } else if (d.byteLength) {
        this.push(require('buffer').Buffer.from(d));
      } else {
        this._ttyTimer = setTimeout(() => { this._ttyTimer = null; this._read(); }, 10);
      }
      return;
    }
    this._done = true;
    const data = this.fd === 0 ? nx.stdin() : null;
    if (data && data.byteLength) this.push(require('buffer').Buffer.from(data));
    this.push(null);
  }
  setRawMode(flag) {
    this.isRaw = Boolean(flag);
    return this;
  }
  ref() { return this; }
  unref() { return this; }
}

function _stdio(fd) {
  const s = fd === 0 ? new ReadStream(0) : new WriteStream(fd);
  if (fd === 0) {
    // Like Node: stdin starts paused and reading starts on the first listener.
    s.fd = 0;
  }
  return s;
}

module.exports = { isatty, ReadStream, WriteStream };
Object.defineProperty(module.exports, '_stdio', { value: _stdio });   // process.stdin, stdout, stderr
