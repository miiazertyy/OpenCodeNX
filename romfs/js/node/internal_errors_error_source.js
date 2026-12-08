// node:internal/errors/error_source — after Node.js lib/internal/errors/error_source.js
// (MIT). Node asks V8 for the place an error was made; here it is the first
// frame of its stack, and the line is read from the file. Acorn's tokenizer
// is replaced by a small one, enough to find where the expression ends.
'use strict';

const nx = internal.nx;

// file:line:col of the first frame of `error`'s stack (made by
// Error.captureStackTrace, not read before).
function getErrorSourcePositions(error) {
  const stack = typeof error?.stack === 'string' ? error.stack : '';
  for (const line of stack.split('\n').slice(1)) {
    const m = /\((.*):(\d+):(\d+)\)$/.exec(line) || /^ {4}at (.*):(\d+):(\d+)$/.exec(line);
    if (!m) continue;
    return { scriptResourceName: m[1], lineNumber: +m[2], startColumn: +m[3] - 1 };
  }
  return undefined;
}

const lineCache = new Map();
function sourceLine(file, lineNumber) {
  let lines = lineCache.get(file);
  if (lines === undefined) {
    let text = null;
    try {
      const buf = nx.readFile(file.startsWith('file://') ? decodeURIComponent(file.slice(7)) : file);
      if (buf) text = nx.utf8Decode(buf);
    } catch {
      text = null;
    }
    lines = text === null ? null : text.split(/\r?\n/);
    lineCache.set(file, lines);
  }
  return lines ? lines[lineNumber - 1] : undefined;
}

function getErrorSourceLocation(error) {
  const pos = getErrorSourcePositions(error);
  if (!pos) return undefined;
  const line = sourceLine(pos.scriptResourceName, pos.lineNumber);
  if (line === undefined) return undefined;
  return { sourceLine: line, startColumn: pos.startColumn };
}

// Tokens as acorn labels them, for the few the search below looks at.
const regexAfter = new Set(['name', 'num', 'string', 'template', 'regexp', ')', ']', '}']);
function* tokenizer(code) {
  const n = code.length;
  let i = 0, prev = null;
  while (i < n) {
    const c = code[i];
    if (c === ' ' || c === '\t' || c === '\r' || c === '\n' || c === '\v' || c === '\f' || c === ' ' || c === '﻿') {
      i++;
      continue;
    }
    if (c === '/' && code[i + 1] === '/') return;
    if (c === '/' && code[i + 1] === '*') {
      const e = code.indexOf('*/', i + 2);
      i = e < 0 ? n : e + 2;
      continue;
    }
    const start = i;
    let label;
    if (/[A-Za-z_$#\\\u0080-￿]/.test(c)) {
      i++;
      while (i < n && /[\w$\\\u0080-￿]/.test(code[i])) i++;
      label = 'name';
    } else if (/[0-9]/.test(c) || (c === '.' && /[0-9]/.test(code[i + 1] || ''))) {
      i++;
      while (i < n && /[\w.]/.test(code[i])) i++;
      label = 'num';
    } else if (c === '"' || c === "'") {
      i++;
      while (i < n && code[i] !== c) i += code[i] === '\\' ? 2 : 1;
      i++;
      label = 'string';
    } else if (c === '`') {
      i++;
      let depth = 0;
      while (i < n) {
        if (code[i] === '\\') {
          i += 2;
          continue;
        }
        if (depth === 0 && code[i] === '`') {
          i++;
          break;
        }
        if (code[i] === '$' && code[i + 1] === '{') {
          depth++;
          i += 2;
          continue;
        }
        if (depth > 0 && code[i] === '}') depth--;
        i++;
      }
      label = 'template';
    } else if (c === '?' && code[i + 1] === '.' && !/[0-9]/.test(code[i + 2] || '')) {
      i += 2;
      label = '?.';
    } else if (c === '.' && code[i + 1] === '.' && code[i + 2] === '.') {
      i += 3;
      label = '...';
    } else if (c === '/' && !(prev && regexAfter.has(prev))) {
      i++;
      let cls = false;
      while (i < n) {
        if (code[i] === '\\') {
          i += 2;
          continue;
        }
        if (code[i] === '[') cls = true;
        else if (code[i] === ']') cls = false;
        else if (code[i] === '/' && !cls) break;
        i++;
      }
      i++;
      while (i < n && /\w/.test(code[i])) i++;
      label = 'regexp';
    } else if ('()[]{};,.'.includes(c)) {
      i++;
      label = c;
    } else {
      i++;
      while (i < n && /[=+\-*%&|^<>!~?:]/.test(code[i])) i++;
      label = code.slice(start, i);
    }
    prev = label;
    yield { type: { label }, start, end: i };
  }
}

const memberAccessTokens = ['.', '?.', '[', ']'];
const memberNameTokens = ['name', 'string', 'num'];

// The first expression in a line of code at startColumn (Node's, as is).
function getFirstExpression(code, startColumn) {
  let lastToken;
  let firstMemberAccessNameToken;
  let terminatingCol;
  let parenLvl = 0;
  for (const token of tokenizer(code)) {
    if (token.start < startColumn) {
      if (token.type.label === ';') {
        firstMemberAccessNameToken = null;
        continue;
      }
      if (memberAccessTokens.includes(token.type.label) && lastToken?.type.label === 'name') {
        firstMemberAccessNameToken ??= lastToken;
      } else if (!memberAccessTokens.includes(token.type.label) &&
        !memberNameTokens.includes(token.type.label)) {
        firstMemberAccessNameToken = null;
      }
      lastToken = token;
      continue;
    }
    if (token.type.label === '(') {
      parenLvl++;
      continue;
    }
    if (token.type.label === ')') {
      parenLvl--;
      if (parenLvl === 0) {
        terminatingCol = token.start + 1;
        break;
      }
      continue;
    }
    if (token.type.label === ';') {
      terminatingCol = token;
      break;
    }
  }
  const start = firstMemberAccessNameToken?.start ?? startColumn;
  return code.slice(start, terminatingCol);
}

function getErrorSourceExpression(error) {
  const loc = getErrorSourceLocation(error);
  if (loc === undefined) return;
  const { sourceLine, startColumn } = loc;
  return getFirstExpression(sourceLine, startColumn);
}

module.exports = {
  getErrorSourceLocation,
  getErrorSourceExpression,
};
