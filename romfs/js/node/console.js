// node:console — the global console and Console, writing as Node's does
// (lib/internal/console/constructor.js, MIT): group indentation, counters,
// timers, trace, assert and table with the same output.
'use strict';

const { inspect, formatWithOptions } = require('util');
const { getStringWidth } = internal.load('internal_inspect');
const types = require('util/types');

const kSecond = 1000, kMinute = 60 * kSecond, kHour = 60 * kMinute;
function pad(v) { return String(v).padStart(2, '0'); }
function formatTime(ms) {
  let hours = 0, minutes = 0, seconds = 0;
  if (ms >= kSecond) {
    if (ms >= kMinute) {
      if (ms >= kHour) {
        hours = Math.floor(ms / kHour);
        ms %= kHour;
      }
      minutes = Math.floor(ms / kMinute);
      ms %= kMinute;
    }
    seconds = ms / kSecond;
  }
  if (hours !== 0 || minutes !== 0) {
    const [s, m] = seconds.toFixed(3).split('.');
    const res = hours !== 0 ? `${hours}:${pad(minutes)}` : minutes;
    return `${res}:${pad(s)}.${m} (${hours !== 0 ? 'h:m' : ''}m:ss.mmm)`;
  }
  if (seconds !== 0) return `${seconds.toFixed(3)}s`;
  return `${Number(ms.toFixed(3))}ms`;
}

const tableChars = {
  middleMiddle: '─', rowMiddle: '┼', topRight: '┐', topLeft: '┌', leftMiddle: '├', topMiddle: '┬', bottomRight: '┘',
  bottomLeft: '└', bottomMiddle: '┴', rightMiddle: '┤', left: '│ ', right: ' │', middle: ' │ ',
};
function renderRow(row, widths) {
  let out = tableChars.left;
  for (let i = 0; i < row.length; i++) {
    const cell = row[i];
    out += cell + ' '.repeat(Math.ceil(widths[i] - getStringWidth(cell)));
    if (i !== row.length - 1) out += tableChars.middle;
  }
  return out + tableChars.right;
}
function cliTable(head, columns) {
  const rows = [];
  const widths = head.map((h) => getStringWidth(h));
  const longest = Math.max(0, ...columns.map((a) => a.length));
  for (let i = 0; i < head.length; i++) {
    const column = columns[i];
    for (let j = 0; j < longest; j++) {
      if (rows[j] === undefined) rows[j] = [];
      const value = rows[j][i] = Object.prototype.hasOwnProperty.call(column, j) ? column[j] : '';
      widths[i] = Math.max(widths[i] || 0, getStringWidth(value));
    }
  }
  const divider = widths.map((w) => tableChars.middleMiddle.repeat(w + 2));
  let result = tableChars.topLeft + divider.join(tableChars.topMiddle) + tableChars.topRight + '\n' +
    renderRow(head, widths) + '\n' +
    tableChars.leftMiddle + divider.join(tableChars.rowMiddle) + tableChars.rightMiddle + '\n';
  for (const row of rows) result += `${renderRow(row, widths)}\n`;
  return result + tableChars.bottomLeft + divider.join(tableChars.bottomMiddle) + tableChars.bottomRight;
}

const kStdout = Symbol('kStdout'), kStderr = Symbol('kStderr'), kOptions = Symbol('kOptions');
const kCounts = Symbol('counts'), kTimers = Symbol('kTimers'), kGroupIndent = Symbol('kGroupIndent');

function Console(options, stderr, ignoreErrors) {
  if (!new.target) return Reflect.construct(Console, arguments);
  if (!options || typeof options.write === 'function') {
    options = { stdout: options, stderr, ignoreErrors };
  }
  const { stdout, stderr: err = stdout, ignoreErrors: ign = true, colorMode = 'auto', inspectOptions, groupIndentation = 2 } = options;
  if (!stdout || typeof stdout.write !== 'function') throw internal.codeError(TypeError, 'ERR_CONSOLE_WRITABLE_STREAM', 'The "stdout" argument must be a writable stream');
  if (!err || typeof err.write !== 'function') throw internal.codeError(TypeError, 'ERR_CONSOLE_WRITABLE_STREAM', 'The "stderr" argument must be a writable stream');
  Object.defineProperty(this, kStdout, { value: stdout, writable: true });
  Object.defineProperty(this, kStderr, { value: err, writable: true });
  Object.defineProperty(this, kOptions, { value: { ignoreErrors: ign, colorMode, inspectOptions, groupIndentation }, writable: true });
  Object.defineProperty(this, kCounts, { value: new Map(), writable: true });
  Object.defineProperty(this, kTimers, { value: new Map(), writable: true });
  Object.defineProperty(this, kGroupIndent, { value: '', writable: true });
  // Methods bound to this console, as Node's (console.log can be passed around).
  for (const k of Object.keys(Console.prototype)) {
    this[k] = Console.prototype[k].bind(this);
    Object.defineProperty(this[k], 'name', { value: k });
  }
}

function useColors(con, stream) {
  const mode = con[kOptions].colorMode;
  if (mode !== 'auto') return mode === true;
  return Boolean(stream && stream.isTTY && (typeof stream.hasColors === 'function' ? stream.hasColors() : false));
}
function inspectOptions(con, stream) {
  const o = con[kOptions].inspectOptions;
  const colors = useColors(con, stream);
  if (o) return o.colors === undefined ? { ...o, colors } : o;
  return colors ? { colors: true } : {};
}

function write(con, useStderr, args) {
  const stream = useStderr ? con[kStderr] : con[kStdout];
  let string = formatWithOptions(inspectOptions(con, stream), ...args);
  const indent = con[kGroupIndent];
  if (indent.length) {
    if (string.includes('\n')) string = string.replace(/\n/g, `\n${indent}`);
    string = indent + string;
  }
  string += '\n';
  if (con[kOptions].ignoreErrors === false) return stream.write(string);
  try {
    stream.write(string, (e) => {});
  } catch (e) {
    if (e && e.name === 'RangeError' && /stack/i.test(e.message)) throw e;
  }
}

const methods = {
  log(...args) { write(this, false, args); },
  warn(...args) { write(this, true, args); },
  dir(object, options) {
    write(this, false, [inspect(object, { customInspect: false, ...inspectOptions(this, this[kStdout]), ...options })]);
  },
  time(label = 'default') {
    label = `${label}`;
    if (this[kTimers].has(label)) {
      internal.process.emitWarning(`Label '${label}' already exists for console.time()`);
      return;
    }
    this[kTimers].set(label, internal.nx.monoNs());
  },
  timeEnd(label = 'default') {
    label = `${label}`;
    if (timeLog(this, label, 'timeEnd', [])) this[kTimers].delete(label);
  },
  timeLog(label = 'default', ...data) {
    timeLog(this, `${label}`, 'timeLog', data);
  },
  trace(...args) {
    const err = { name: 'Trace', message: formatWithOptions(inspectOptions(this, this[kStderr]), ...args) };
    Error.captureStackTrace(err, methods.trace);
    this.error(err.stack);
  },
  assert(expression, ...args) {
    if (!expression) {
      if (args.length && typeof args[0] === 'string') args[0] = `Assertion failed: ${args[0]}`;
      else args.unshift('Assertion failed');
      this.warn(...args);
    }
  },
  clear() {
    const out = this[kStdout];
    if (out.isTTY && internal.process.env.TERM !== 'dumb') out.write('\u001b[1;1H\u001b[0J');
  },
  count(label = 'default') {
    label = `${label}`;
    const n = (this[kCounts].get(label) || 0) + 1;
    this[kCounts].set(label, n);
    this.log(`${label}: ${n}`);
  },
  countReset(label = 'default') {
    label = `${label}`;
    if (!this[kCounts].has(label)) {
      internal.process.emitWarning(`Count for '${label}' does not exist`);
      return;
    }
    this[kCounts].delete(label);
  },
  group(...data) {
    if (data.length > 0) this.log(...data);
    this[kGroupIndent] += ' '.repeat(this[kOptions].groupIndentation);
  },
  groupEnd() {
    this[kGroupIndent] = this[kGroupIndent].slice(0, this[kGroupIndent].length - this[kOptions].groupIndentation);
  },
  table(tabularData, properties) {
    if (properties !== undefined && !Array.isArray(properties)) throw internal.argTypeError('properties', 'Array', properties);
    if (tabularData === null || typeof tabularData !== 'object') return this.log(tabularData);
    const final = (k, v) => this.log(cliTable(k, v));
    const isArr = (v) => Array.isArray(v) || types.isTypedArray(v);
    const _inspect = (v) => {
      const depth = v !== null && typeof v === 'object' && !isArr(v) && Object.keys(v).length > 2 ? -1 : 0;
      return inspect(v, { depth, maxArrayLength: 3, breakLength: Infinity, ...inspectOptions(this, this[kStdout]) });
    };
    const getIndexArray = (length) => Array.from({ length }, (_, i) => _inspect(i));
    if (types.isMap(tabularData)) {
      const keys = [], values = [];
      let length = 0;
      for (const [k, v] of tabularData) {
        keys.push(_inspect(k));
        values.push(_inspect(v));
        length++;
      }
      return final(['(iteration index)', 'Key', 'Values'], [getIndexArray(length), keys, values]);
    }
    if (types.isSet(tabularData)) {
      const values = [];
      let length = 0;
      for (const v of tabularData) {
        values.push(_inspect(v));
        length++;
      }
      return final(['(iteration index)', 'Values'], [getIndexArray(length), values]);
    }
    const map = { __proto__: null };
    let hasPrimitives = false;
    const valuesKeyArray = [];
    const indexKeyArray = Object.keys(tabularData);
    for (let i = 0; i < indexKeyArray.length; i++) {
      const item = tabularData[indexKeyArray[i]];
      const primitive = item === null || (typeof item !== 'function' && typeof item !== 'object');
      if (properties === undefined && primitive) {
        hasPrimitives = true;
        valuesKeyArray[i] = _inspect(item);
      } else {
        const keys = properties || Object.keys(item);
        for (const key of keys) {
          map[key] ??= [];
          if ((primitive && properties) || !Object.prototype.hasOwnProperty.call(item, key)) map[key][i] = '';
          else map[key][i] = _inspect(item[key]);
        }
      }
    }
    const keys = Object.keys(map);
    const values = Object.values(map);
    if (hasPrimitives) {
      keys.push('Values');
      values.push(valuesKeyArray);
    }
    keys.unshift('(index)');
    values.unshift(indexKeyArray);
    return final(keys, values);
  },
  profile() {}, profileEnd() {}, timeStamp() {},
};

function timeLog(con, label, name, data) {
  const start = con[kTimers].get(label);
  if (start === undefined) {
    internal.process.emitWarning(`No such label '${label}' for console.${name}()`);
    return false;
  }
  const ms = (internal.nx.monoNs() - start) / 1e6;
  const formatted = formatTime(ms);
  if (name === 'timeEnd') con.log('%s: %s', label, formatted);
  else con.log('%s: %s', label, formatted, ...data);
  return true;
}

Object.assign(Console.prototype, methods);
Console.prototype.info = Console.prototype.log;
Console.prototype.debug = Console.prototype.log;
Console.prototype.error = Console.prototype.warn;
Console.prototype.dirxml = Console.prototype.log;
Console.prototype.groupCollapsed = Console.prototype.group;
Object.defineProperty(Console, Symbol.hasInstance, {
  value(instance) { return instance !== null && typeof instance === 'object' && kStdout in instance; },
});

const globalConsole = Object.create({});
{
  const proc = internal.process;
  Object.defineProperty(globalConsole, kStdout, { get: () => proc.stdout });
  Object.defineProperty(globalConsole, kStderr, { get: () => proc.stderr });
  Object.defineProperty(globalConsole, kOptions, { value: { ignoreErrors: true, colorMode: 'auto', groupIndentation: 2 }, writable: true });
  Object.defineProperty(globalConsole, kCounts, { value: new Map(), writable: true });
  Object.defineProperty(globalConsole, kTimers, { value: new Map(), writable: true });
  Object.defineProperty(globalConsole, kGroupIndent, { value: '', writable: true });
  // In V8's order.
  for (const k of ['log', 'info', 'debug', 'warn', 'error', 'dir', 'time', 'timeEnd', 'timeLog', 'trace', 'assert', 'clear', 'count',
    'countReset', 'group', 'groupEnd', 'table', 'dirxml', 'groupCollapsed']) {
    const fn = Console.prototype[k].bind(globalConsole);
    Object.defineProperty(fn, 'name', { value: k });
    globalConsole[k] = fn;
  }
  globalConsole.Console = Console;
  // The inspector's: nothing to show them to here.
  globalConsole.profile = function profile() {};
  globalConsole.profileEnd = function profileEnd() {};
  globalConsole.timeStamp = function timeStamp() {};
  globalConsole.context = function context() { return globalConsole; };
  globalConsole.createTask = function createTask() { return { run: (fn) => fn() }; };
  Object.defineProperty(globalConsole, Symbol.toStringTag, { value: 'console', configurable: true, writable: false, enumerable: false });
}

module.exports = globalConsole;
