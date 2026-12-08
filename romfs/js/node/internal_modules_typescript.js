// node:internal/modules/typescript: TypeScript's types stripped from code,
// as Node 22 does it with amaro (internal_ts_strip.js does the stripping).
'use strict';

const {
  validateBoolean,
  validateOneOf,
  validateObject,
  validateString,
} = require('internal/validators');
const { emitExperimentalWarning, kEmptyObject } = require('internal/util');
const {
  ERR_INVALID_TYPESCRIPT_SYNTAX,
  ERR_UNSUPPORTED_NODE_MODULES_TYPE_STRIPPING,
  ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX,
} = require('internal/errors').codes;
const path = require('path');
const { Buffer } = require('buffer');
const { strip, snippet } = internal.load('internal_ts_strip');

// Errors that carry their own snippet: the fatal printer adds no arrow of
// its own to them, as Node's `node-do-not-add-exception-line`.
const kNoArrow = Symbol.for('nx.noArrow');

// An error's stack with Node's own frames on top: the part of Node's stack
// that is the same every time (the loader's frames below differ).
function withFrames(err, frames, lead = '') {
  const own = String(err.stack);
  const nl = own.indexOf('\n');
  const header = nl === -1 ? own : own.slice(0, nl);
  const rest = nl === -1 ? '' : own.slice(nl);
  const stack = `${lead}${header}\n${frames.map((f) => `    at ${f}`).join('\n')}${rest}`;
  Object.defineProperty(err, 'stack', { value: stack, writable: true, configurable: true, enumerable: false });
  Object.defineProperty(err, kNoArrow, { value: true, enumerable: false, configurable: true });
  return err;
}

// The code stripped, or amaro's error: its message, and its stack led by
// the file, the line, and the snippet that shows where.
function parseTypeScript(source, filename, caller) {
  const r = strip(source);
  if (!r.error) return r.code;
  const { code, message, start, end } = r.error;
  const unsupported = code === 'UnsupportedSyntax';
  const err = unsupported ? new ERR_UNSUPPORTED_TYPESCRIPT_SYNTAX(message) : new ERR_INVALID_TYPESCRIPT_SYNTAX(message);
  const where = snippet(source, start, end);
  throw withFrames(err, [
    `parseTypeScript (node:internal/modules/typescript:${unsupported ? '63:40' : '67:36'})`,
    'processTypeScriptCode (node:internal/modules/typescript:133:42)',
    caller,
  ], `${filename}:${where.line}\n${where.text}\n`);
}

// Strip-only output keeps every character where it was (UTF-16 offsets
// included), so its source map maps each line onto itself.
function identityMap(code, filename) {
  const lines = code.split('\n').length;
  const mappings = lines ? 'AAAA' + ';AACA'.repeat(lines - 1) : '';
  return JSON.stringify({ version: 3, sources: [filename || '<anon>'], names: [], mappings });
}

function processTypeScriptCode(code, options, caller) {
  const out = parseTypeScript(code, options.filename, caller);
  if (options.sourceMap) {
    const map = Buffer.from(identityMap(code, options.filename)).toString('base64');
    return `${out}\n\n//# sourceMappingURL=data:application/json;base64,${map}`;
  }
  if (options.filename) return `${out}\n\n//# sourceURL=${options.filename}`;
  return out;
}

function stripTypeScriptTypes(code, options = kEmptyObject) {
  emitExperimentalWarning('stripTypeScriptTypes');
  validateString(code, 'code');
  validateObject(options, 'options');
  const { sourceMap = false, sourceUrl = '' } = options;
  const { mode = 'strip' } = options;
  validateOneOf(mode, 'options.mode', ['strip', 'transform']);
  validateBoolean(sourceMap, 'options.sourceMap');
  validateString(sourceUrl, 'options.sourceUrl');
  if (mode === 'strip') validateOneOf(sourceMap, 'options.sourceMap', [false, undefined]);
  return processTypeScriptCode(code, { mode, sourceMap, filename: sourceUrl },
                               'Function.stripTypeScriptTypes (node:internal/modules/typescript:118:10)');
}

function isUnderNodeModules(filename) {
  return path.normalize(path.resolve(filename)).split(path.sep).includes('node_modules');
}

// For the loaders: a .ts, .mts or .cts file's code, or -e's.
function stripTypeScriptModuleTypes(source, filename) {
  if (typeof source !== 'string') throw new TypeError('source must be a string');
  if (isUnderNodeModules(filename)) {
    throw withFrames(new ERR_UNSUPPORTED_NODE_MODULES_TYPE_STRIPPING(filename),
                     ['stripTypeScriptModuleTypes (node:internal/modules/typescript:156:11)']);
  }
  return processTypeScriptCode(source, { mode: 'strip-only', sourceMap: false, filename },
                               'stripTypeScriptModuleTypes (node:internal/modules/typescript:163:10)');
}

module.exports = { stripTypeScriptModuleTypes, stripTypeScriptTypes, kNoArrow };
