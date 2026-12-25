// OpenCodeNX's plugin host. It loads OpenCode plugins, in both of OpenCode's
// shapes: a plugin function returning hooks (OpenCode's @opencode-ai/plugin),
// and Plugin.define({ id, setup }) (OpenCode's @opencode/plugin). It speaks
// JSON-RPC with the agent on standard input and output, like a local MCP
// server: the plugins' tools come out of tools/list and tools/call, their
// hooks run on "opencodenx/hook", and the agent's events arrive as
// "notifications/opencodenx/event". nxsh's node runs it (engine: plugins.cpp).
'use strict';
const fs = require('fs');
const path = require('path');
const util = require('util');
const readline = require('readline');
const Module = require('module');
const cp = require('child_process');
const { pathToFileURL, fileURLToPath } = require('url');

const DIR = process.env.OPENCODENX_DIR || process.cwd();
const DATA = process.env.OPENCODENX_DATA || '/switch/OpenCodeNX';
const VERSION = process.env.OPENCODENX_VERSION || '0.0.0';
const SPECS = JSON.parse(process.env.OPENCODENX_PLUGINS || '[]');

const send = m => process.stdout.write(JSON.stringify(m) + '\n');
// What plugins print goes to standard error, where the agent keeps it as the
// host's log, so it never mixes with the messages.
for (const k of ['log', 'info', 'debug']) console[k] = (...a) => process.stderr.write(util.format(...a) + '\n');

// ── Asking the agent ──
let nextId = 1;
const waiting = new Map();
function ask(method, params) {
  const id = 'h' + nextId++;
  send({ jsonrpc: '2.0', id, method, params });
  return new Promise((resolve, reject) => waiting.set(id, { resolve, reject }));
}
let server;
const serverInfo = () => (server ??= ask('opencodenx/server', {}).catch(() => ({})));

// ── OpenCode's SDK client, on the console's own server ──
const ROUTES = {
  'app.log': ['POST', '/log'], 'app.agents': ['GET', '/agent'],
  'config.get': ['GET', '/config'], 'config.providers': ['GET', '/config/providers'],
  'project.current': ['GET', '/project/current'], 'path.get': ['GET', '/path'],
  'session.list': ['GET', '/session'], 'session.get': ['GET', '/session/{id}'], 'session.create': ['POST', '/session'],
  'session.delete': ['DELETE', '/session/{id}'], 'session.update': ['PATCH', '/session/{id}'],
  'session.children': ['GET', '/session/{id}/children'], 'session.todo': ['GET', '/session/{id}/todo'],
  'session.messages': ['GET', '/session/{id}/message'], 'session.message': ['GET', '/session/{id}/message/{messageID}'],
  'session.prompt': ['POST', '/session/{id}/message'], 'session.promptAsync': ['POST', '/session/{id}/prompt_async'],
  'session.command': ['POST', '/session/{id}/command'], 'session.shell': ['POST', '/session/{id}/shell'],
  'session.abort': ['POST', '/session/{id}/abort'], 'session.summarize': ['POST', '/session/{id}/summarize'],
  'session.share': ['POST', '/session/{id}/share'], 'session.revert': ['POST', '/session/{id}/revert'],
  'file.read': ['GET', '/file/content'], 'file.list': ['GET', '/file'], 'file.status': ['GET', '/file/status'],
  'find.text': ['GET', '/find'], 'find.files': ['GET', '/find/file'],
  'tui.showToast': ['POST', '/tui/show-toast'], 'tui.appendPrompt': ['POST', '/tui/append-prompt'],
  'mcp.status': ['GET', '/mcp'],
};
async function call(route, opts = {}) {
  const [method, tpl] = ROUTES[route];
  const p = opts.path || {};
  let url = tpl.replace(/\{(\w+)\}/g, (_, k) => encodeURIComponent(p[k] ?? p.sessionID ?? ''));
  const q = new URLSearchParams();
  for (const [k, v] of Object.entries(opts.query || {})) if (v !== undefined) q.set(k, String(v));
  if ([...q].length) url += '?' + q;
  const s = await serverInfo();
  if (!s.url) return { error: { message: 'the console\'s server is not running' } };
  const headers = { 'Content-Type': 'application/json' };
  if (s.key) headers.Authorization = 'Bearer ' + s.key;
  try {
    const res = await fetch(s.url.replace(/\/$/, '') + url, { method, headers, body: opts.body === undefined ? undefined : JSON.stringify(opts.body) });
    const text = await res.text();
    let data;
    try { data = text ? JSON.parse(text) : undefined; } catch { data = text; }
    if (!res.ok) {
      if (opts.throwOnError) throw new Error(`${method} ${url}: ${res.status} ${typeof data === 'string' ? data : JSON.stringify(data)}`);
      return { error: data ?? { status: res.status }, response: res };
    }
    return { data, response: res };
  } catch (e) {
    if (opts.throwOnError) throw e;
    return { error: { message: String(e && e.message || e) } };
  }
}
function makeClient() {
  const ns = {};
  for (const r of Object.keys(ROUTES)) {
    const [a, b] = r.split('.');
    (ns[a] ??= {})[b] = opts => call(r, opts);
  }
  ns.event = { subscribe: async () => ({ stream: subscribe() }) };
  return ns;
}

// ── Bun's $ and a little of Bun, which OpenCode's plugins often use ──
const quote = v => Array.isArray(v) ? v.map(quote).join(' ') : v && typeof v === 'object' && 'raw' in v ? String(v.raw)
  : "'" + String(v).replace(/'/g, "'\\''") + "'";
const shellDefaults = { cwd: DIR, env: undefined, nothrow: false };
class ShellPromise {
  constructor(cmd) { this.cmd = cmd; this.o = { ...shellDefaults, quiet: false }; }
  quiet() { this.o.quiet = true; return this; }
  nothrow() { this.o.nothrow = true; return this; }
  throws(v) { this.o.nothrow = !v; return this; }
  cwd(d) { this.o.cwd = d; return this; }
  env(e) { this.o.env = e; return this; }
  run() {
    return this.p ??= new Promise((resolve, reject) => {
      cp.exec(this.cmd, { cwd: this.o.cwd, env: this.o.env ? { ...process.env, ...this.o.env } : undefined, encoding: 'buffer', maxBuffer: 64 << 20 },
        (err, stdout, stderr) => {
          const exitCode = err ? (typeof err.code === 'number' ? err.code : 1) : 0;
          const r = { stdout, stderr, exitCode, text: () => stdout.toString(), json: () => JSON.parse(stdout.toString()),
            lines: () => stdout.toString().split('\n').filter(Boolean) };
          if (exitCode && !this.o.nothrow) return reject(Object.assign(new Error(`Failed with exit code ${exitCode}\n${stderr}`), r));
          resolve(r);
        });
    });
  }
  text() { return this.run().then(r => r.text()); }
  json() { return this.run().then(r => r.json()); }
  lines() { return this.run().then(r => r.lines()); }
  then(a, b) { return this.run().then(a, b); }
  catch(b) { return this.run().catch(b); }
  finally(f) { return this.run().finally(f); }
}
function $(strings, ...vals) {
  let cmd = strings[0];
  vals.forEach((v, i) => { cmd += quote(v) + strings[i + 1]; });
  return new ShellPromise(cmd);
}
$.cwd = d => { shellDefaults.cwd = d; return $; };
$.env = e => { shellDefaults.env = e; return $; };
$.nothrow = () => { shellDefaults.nothrow = true; return $; };
$.throws = v => { shellDefaults.nothrow = !v; return $; };
$.escape = s => quote(s);
globalThis.Bun ??= {
  $, env: process.env, version: '0.0.0-opencodenx',
  file: p => ({ text: async () => fs.readFileSync(String(p), 'utf8'), json: async () => JSON.parse(fs.readFileSync(String(p), 'utf8')),
    exists: async () => fs.existsSync(String(p)), arrayBuffer: async () => fs.readFileSync(String(p)).buffer, get size() { try { return fs.statSync(String(p)).size; } catch { return 0; } } }),
  write: async (p, d) => { const b = typeof d === 'string' || d instanceof Uint8Array ? d : d && d.text ? await d.text() : JSON.stringify(d); fs.writeFileSync(String(p), b); return b.length; },
  sleep: ms => new Promise(r => setTimeout(r, ms)),
  which: () => null,
};

// ── A little of zod, as @opencode-ai/plugin's tool.schema ──
class S {
  constructor(j, extra) { this.j = j; this.opt = false; Object.assign(this, extra); this.__ocnx = true; }
  derive(j, extra) { const s = new S({ ...this.j, ...j }, { opt: this.opt, def: this.def, inner: this.inner, shape: this.shape }); return Object.assign(s, extra); }
  describe(d) { return this.derive({ description: d }); }
  optional() { return this.derive({}, { opt: true }); }
  nullable() { return this.derive({ type: [].concat(this.j.type || []).concat('null') }); }
  nullish() { return this.nullable().optional(); }
  default(v) { return this.derive({ default: typeof v === 'function' ? v() : v }, { opt: true, def: v }); }
  min(n) { return this.derive(this.j.type === 'string' ? { minLength: n } : this.j.type === 'array' ? { minItems: n } : { minimum: n }); }
  max(n) { return this.derive(this.j.type === 'string' ? { maxLength: n } : this.j.type === 'array' ? { maxItems: n } : { maximum: n }); }
  int() { return this.derive({ type: 'integer' }); }
  positive() { return this.derive({ exclusiveMinimum: 0 }); }
  nonnegative() { return this.derive({ minimum: 0 }); }
  url() { return this.derive({ format: 'uri' }); }
  email() { return this.derive({ format: 'email' }); }
  regex(r) { return this.derive({ pattern: r.source }); }
  nonempty() { return this.min(1); }
  passthrough() { return this; } strict() { return this; } trim() { return this; }
  array() { return z.array(this); }
  or(o) { return z.union([this, o]); }
  toJSONSchema() { return this.j; }
  parse(v) { return v === undefined && this.def !== undefined ? (typeof this.def === 'function' ? this.def() : this.def) : v; }
  safeParse(v) { return { success: true, data: this.parse(v) }; }
}
const z = {
  string: () => new S({ type: 'string' }), number: () => new S({ type: 'number' }), boolean: () => new S({ type: 'boolean' }),
  bigint: () => new S({ type: 'integer' }), any: () => new S({}), unknown: () => new S({}), null: () => new S({ type: 'null' }),
  date: () => new S({ type: 'string', format: 'date-time' }),
  literal: v => new S({ const: v, type: typeof v }),
  enum: vs => new S({ type: 'string', enum: Array.isArray(vs) ? vs : Object.values(vs) }),
  nativeEnum: e => new S({ enum: Object.values(e) }),
  array: item => new S({ type: 'array', items: jsonSchema(item) }),
  record: (a, b) => new S({ type: 'object', additionalProperties: jsonSchema(b || a) }),
  union: opts => new S({ anyOf: opts.map(jsonSchema) }),
  object: shape => new S(objectSchema(shape), { shape }),
};
z.coerce = { string: z.string, number: z.number, boolean: z.boolean };

// JSON Schema from this zod, from real zod (3 and 4), or JSON Schema as is.
function zdef(s) { return s && (s._zod ? s._zod.def : s._def); }
function ztype(s) { const d = zdef(s); return d ? d.type && typeof d.type === 'string' ? d.type : String(d.typeName || '').replace(/^Zod/, '').toLowerCase() : ''; }
function optional(s) {
  if (s && s.__ocnx) return s.opt;
  const t = ztype(s);
  return t === 'optional' || t === 'default' || (typeof s?.isOptional === 'function' && (() => { try { return s.isOptional(); } catch { return false; } })());
}
function objectSchema(shape) {
  const properties = {}, required = [];
  for (const [k, v] of Object.entries(shape || {})) {
    properties[k] = jsonSchema(v);
    if (!optional(v)) required.push(k);
  }
  return required.length ? { type: 'object', properties, required } : { type: 'object', properties };
}
function jsonSchema(s) {
  if (!s || typeof s !== 'object') return {};
  if (s.__ocnx) return s.j;
  const d = zdef(s);
  if (!d) {
    if (s.ast) return effectSchema(s);
    return s;   // already JSON Schema
  }
  const t = ztype(s), desc = s.description ?? d.description;
  let o;
  switch (t) {
    case 'string': o = { type: 'string' }; break;
    case 'number': o = { type: (d.checks || []).some(c => (c.kind || c._zod?.def?.format) === 'int' || c._zod?.def?.format === 'safeint') ? 'integer' : 'number' }; break;
    case 'int': case 'bigint': o = { type: 'integer' }; break;
    case 'boolean': o = { type: 'boolean' }; break;
    case 'null': o = { type: 'null' }; break;
    case 'date': o = { type: 'string', format: 'date-time' }; break;
    case 'array': o = { type: 'array', items: jsonSchema(d.element || (typeof d.type === 'object' ? d.type : undefined)) }; break;
    case 'object': o = objectSchema(typeof d.shape === 'function' ? d.shape() : d.shape); break;
    case 'enum': o = { type: 'string', enum: Array.isArray(d.values) ? d.values : Object.values(d.entries || d.values || {}) }; break;
    case 'nativeenum': o = { enum: Object.values(d.values || {}) }; break;
    case 'literal': o = { const: Array.isArray(d.values) ? d.values[0] : d.value }; break;
    case 'union': case 'discriminatedunion': o = { anyOf: [].concat(d.options || []).map(jsonSchema) }; break;
    case 'optional': o = jsonSchema(d.innerType); break;
    case 'nullable': o = { anyOf: [jsonSchema(d.innerType), { type: 'null' }] }; break;
    case 'default': o = { ...jsonSchema(d.innerType), default: typeof d.defaultValue === 'function' ? d.defaultValue() : d.defaultValue }; break;
    case 'record': o = { type: 'object', additionalProperties: jsonSchema(d.valueType) }; break;
    case 'effects': o = jsonSchema(d.schema); break;
    case 'pipe': case 'pipeline': o = jsonSchema(d.in); break;
    default: o = {};
  }
  return desc ? { ...o, description: desc } : o;
}
let effectJSON;
function effectSchema(s) {
  if (effectJSON === undefined) {
    effectJSON = null;
    for (const base of [DIR, DATA]) {
      try { effectJSON = Module.createRequire(path.join(base, 'x.js'))('effect').JSONSchema; break; } catch {}
    }
  }
  try { if (effectJSON) { const j = { ...effectJSON.make(s) }; delete j.$schema; return j; } } catch {}
  return { type: 'object' };
}

// ── The modules plugins import ──
function tool(def) { return def; }
tool.schema = z;
const Plugin = { define: p => p };
globalThis.__opencodenx_plugin = { tool, z, Plugin };
const SHIMS = {
  '@opencode-ai/plugin': 'opencode-ai-plugin.cjs', '@opencode-ai/plugin/tool': 'opencode-ai-plugin.cjs',
  '@opencode/plugin': 'opencode-plugin.cjs', '@opencode/plugin/promise': 'opencode-plugin.cjs',
};
const shimDir = path.join(DATA, 'cache', 'plugin-modules');
fs.mkdirSync(shimDir, { recursive: true });
const shimSrc = {
  'opencode-ai-plugin.cjs': "const p = globalThis.__opencodenx_plugin;\nexports.tool = p.tool;\nexports.z = p.z;\n",
  'opencode-plugin.cjs': "const p = globalThis.__opencodenx_plugin;\nexports.Plugin = p.Plugin;\nexports.tool = p.tool;\n",
};
for (const [f, src] of Object.entries(shimSrc)) {
  const p = path.join(shimDir, f);
  try { if (fs.readFileSync(p, 'utf8') === src) continue; } catch {}
  fs.writeFileSync(p, src);
}
if (typeof Module.registerHooks === 'function') {
  Module.registerHooks({
    resolve(specifier, context, next) {
      const f = SHIMS[specifier];
      if (f && !findPackage(specifier, context.parentURL)) return { url: pathToFileURL(path.join(shimDir, f)).href, shortCircuit: true, format: 'commonjs' };
      return next(specifier, context);
    },
  });
}
// A package the plugin brings in its own node_modules wins over the shims.
function findPackage(name, parentURL) {
  let dir;
  try { dir = path.dirname(parentURL && parentURL.startsWith('file:') ? fileURLToPath(parentURL) : path.join(DIR, 'x')); } catch { return false; }
  for (;;) {
    if (fs.existsSync(path.join(dir, 'node_modules', name, 'package.json'))) return true;
    const up = path.dirname(dir);
    if (up === dir) return false;
    dir = up;
  }
}

// ── Finding a plugin ──
function packageEntry(dir) {
  let pkg = {};
  try { pkg = JSON.parse(fs.readFileSync(path.join(dir, 'package.json'), 'utf8')); } catch {}
  const pick = e => typeof e === 'string' ? e : Array.isArray(e) ? pick(e[0]) : e && typeof e === 'object'
    ? pick(e['.'] ?? e.import ?? e.node ?? e.default ?? e.require) : undefined;
  const rel = pick(pkg.exports) || pkg.module || pkg.main || 'index.js';
  return path.join(dir, rel);
}
function resolveSpec(spec) {
  if (spec.startsWith('file://')) return fileURLToPath(spec);
  if (path.isAbsolute(spec)) return spec;
  if (spec.startsWith('~/')) return path.join(process.env.HOME || '/', spec.slice(2));
  if (spec.startsWith('./') || spec.startsWith('../')) return path.resolve(DIR, spec);
  const name = spec.replace(/^(@?[^@]+)@.*$/, '$1');
  for (const base of [DIR, DATA]) {
    let dir = base;
    for (;;) {
      const d = path.join(dir, 'node_modules', name);
      if (fs.existsSync(d)) return packageEntry(d);
      const up = path.dirname(dir);
      if (up === dir) break;
      dir = up;
    }
  }
  throw new Error(`the package ${name} isn't on the SD card: install it on a PC (npm install ${name}) and copy its node_modules folder to ${DATA}/node_modules`);
}

// ── What the plugins registered ──
const plugins = [];          // { name, spec, status, error, tools, hooks }
const hooks = {};            // OpenCode's hook name -> [fn(input, output)]
const v2 = { 'tool.execute.before': [], 'tool.execute.after': [], 'permission.evaluate': [], 'shell.create.before': [], 'session': [] };
const tools = new Map();     // name -> { description, schema, run(args, ctx) }
const subscribers = new Set();
const notUsed = new Set(['auth', 'config', 'chat.headers', 'chat.message', 'command.execute.before', 'experimental.session.compacting',
  'experimental.text.complete', 'experimental.chat.messages.transform']);

function addHook(entry, name, fn) {
  if (typeof fn !== 'function') return;
  (hooks[name] ??= []).push(fn);
  entry.hooks.push(name);
}
function v1Tool(entry, name, def) {
  const shape = def.args || {};
  tools.set(name, {
    description: def.description || '',
    schema: objectSchema(shape),
    run: async (args, ctx) => {
      for (const [k, s] of Object.entries(shape)) {
        if (s && typeof s.parse === 'function' && !s.__ocnx) args[k] = s.parse(args[k]);
        else if (s && s.__ocnx) { const v = s.parse(args[k]); if (v !== undefined) args[k] = v; }
      }
      const r = await def.execute(args, ctx);
      return typeof r === 'string' ? r : r && typeof r.output === 'string' ? r.output : r === undefined ? '' : JSON.stringify(r);
    },
  });
  entry.tools.push(name);
}
function v2Tool(entry, info) {
  if (!info || !info.name) return;
  tools.set(info.name, {
    description: info.description || '',
    schema: (() => { const j = jsonSchema(info.input); return j.type ? j : { type: 'object', ...j }; })(),
    run: async (args, ctx) => {
      const r = await info.execute(args, { ...ctx, id: ctx.callID, progress: async () => {} });
      if (!r) return '';
      const c = r.content;
      if (typeof c === 'string') return c;
      if (Array.isArray(c)) return c.map(x => x && (x.text ?? (x.type ? `[${x.type}]` : ''))).join('\n');
      return r.output === undefined ? '' : typeof r.output === 'string' ? r.output : JSON.stringify(r.output);
    },
  });
  entry.tools.push(info.name);
}
const registration = () => Promise.resolve({ dispose: async () => {} });
function v2Context(entry, options) {
  const toolEditor = {
    list: () => [...tools].map(([id, t]) => ({ id, name: id, description: t.description })),
    get: id => tools.has(id) ? { id, name: id, description: tools.get(id).description } : undefined,
    namespace: () => {}, add: info => v2Tool(entry, info), update: () => {}, remove: id => { tools.delete(id); },
  };
  const domainHook = (domain, map) => (name, cb) => {
    const k = map[name];
    if (k && typeof cb === 'function') { v2[k].push(cb); entry.hooks.push(domain + '.' + name); }
    else entry.unused.push(domain + '.' + name);
    return registration();
  };
  const client = makeClient();
  const known = {
    app: { name: 'opencodenx', version: VERSION, channel: 'switch' },
    location: { directory: DIR, worktree: DIR },
    options: options || {},
    tool: {
      transform: cb => { try { cb(toolEditor); } catch (e) { entry.error = String(e && e.stack || e); } return registration(); },
      reload: async () => {}, list: async () => toolEditor.list(),
      hook: domainHook('tool', { 'execute.before': 'tool.execute.before', 'execute.after': 'tool.execute.after' }),
    },
    permission: { hook: domainHook('permission', { evaluate: 'permission.evaluate' }) },
    shell: { hook: domainHook('shell', { 'create.before': 'shell.create.before' }) },
    event: { subscribe: opts => subscribe(opts) },
    session: Object.assign({}, client.session, { hook: domainHook('session', {}), synthetic: async ({ sessionID, text }) => client.session.promptAsync({ path: { id: sessionID }, body: { parts: [{ type: 'text', text, synthetic: true }] } }) }),
  };
  // The domains OpenCodeNX has no part for answer, and do nothing.
  const quiet = name => new Proxy(function () {}, {
    get: (_, k) => k === 'then' ? undefined : k === 'transform' || k === 'hook' ? (...a) => { entry.unused.push(name + '.' + (k === 'hook' ? a[0] : k)); return registration(); } : quiet(name + '.' + String(k)),
    apply: () => Promise.resolve(undefined),
  });
  return new Proxy(known, { get: (t, k) => k in t ? t[k] : typeof k === 'string' ? quiet(k) : undefined });
}
function subscribe(opts) {
  const types = opts && opts.type ? new Set([].concat(opts.type)) : null;
  const queue = [], waiters = [];
  const sub = ev => {
    if (types && !types.has(ev.type)) return;
    if (waiters.length) waiters.shift()({ value: ev, done: false }); else if (queue.length < 1000) queue.push(ev);
  };
  subscribers.add(sub);
  return {
    [Symbol.asyncIterator]() { return this; },
    next: () => queue.length ? Promise.resolve({ value: queue.shift(), done: false }) : new Promise(r => waiters.push(r)),
    return: () => { subscribers.delete(sub); return Promise.resolve({ done: true, value: undefined }); },
  };
}

async function load(spec) {
  const s = typeof spec === 'string' ? { spec } : spec;
  const entry = { name: path.basename(String(s.spec)).replace(/\.(m|c)?(j|t)s$/, ''), spec: s.spec, status: 'loaded', tools: [], hooks: [], unused: [] };
  plugins.push(entry);
  try {
    const file = resolveSpec(String(s.spec));
    entry.file = file;
    if (!fs.existsSync(file)) throw new Error(`${file} doesn't exist`);
    const mod = await import(pathToFileURL(file).href);
    const seen = new Set();
    const input = {
      client: makeClient(), $, directory: DIR, worktree: DIR,
      project: { id: 'ocnx-' + Buffer.from(DIR).toString('hex').slice(-16), worktree: DIR, vcs: fs.existsSync(path.join(DIR, '.git')) ? 'git' : undefined, time: { created: Date.now() } },
      serverUrl: new URL((await serverInfo()).url || 'http://127.0.0.1:4096'),
    };
    let found = 0;
    for (const [k, v] of Object.entries(mod)) {
      if (seen.has(v) || (k === 'default' && v && seen.has(v.default))) continue;
      seen.add(v);
      if (v && typeof v === 'object' && typeof v.setup === 'function') {   // Plugin.define
        found++;
        if (v.id) entry.name = String(v.id);
        const cleanup = await v.setup(v2Context(entry, s.options));
        if (typeof cleanup === 'function') entry.cleanup = cleanup;
      } else if (typeof v === 'function' || (v && typeof v === 'object' && typeof v.server === 'function')) {
        found++;
        if (v.id) entry.name = String(v.id);
        const h = await (typeof v === 'function' ? v : v.server)(input, s.options || {});
        for (const [name, fn] of Object.entries(h || {})) {
          if (name === 'tool') for (const [tn, def] of Object.entries(fn || {})) v1Tool(entry, tn, def);
          else if (notUsed.has(name)) entry.unused.push(name);
          else addHook(entry, name, fn);
        }
      }
    }
    if (!found) throw new Error('it exports no plugin (a function, or Plugin.define({ id, setup }))');
  } catch (e) {
    entry.status = 'failed';
    entry.error = String(e && (e.message || e));
    console.error(`${entry.name}: ${e && e.stack || e}`);
  }
}

// ── The hooks the agent runs ──
async function runHook(name, input, output) {
  for (const fn of hooks[name] || []) await fn(input, output);
  if (name === 'tool.execute.before') {
    for (const cb of v2['tool.execute.before']) {
      const ev = { tool: input.tool, sessionID: input.sessionID, agent: input.agent, messageID: input.messageID, id: input.callID, codemode: false, input: output.args };
      await cb(ev);
      output.args = ev.input;
    }
  } else if (name === 'tool.execute.after') {
    for (const cb of v2['tool.execute.after']) {
      const ev = { tool: input.tool, sessionID: input.sessionID, agent: input.agent, messageID: input.messageID, id: input.callID, codemode: false,
        input: input.args, status: output.error ? 'error' : 'completed', result: { output: output.output, content: output.output, metadata: output.metadata } };
      await cb(ev);
      const c = ev.result && ev.result.content;
      if (typeof c === 'string') output.output = c;
      else if (Array.isArray(c)) output.output = c.map(x => x && x.text || '').join('\n');
    }
  } else if (name === 'permission.ask') {
    for (const cb of v2['permission.evaluate']) {
      const ev = { sessionID: input.sessionID, agent: input.agent, action: input.type, resources: [].concat(input.pattern || []), metadata: input.metadata, effect: output.status };
      await cb(ev);
      output.status = ev.effect;
      if (ev.message) output.message = ev.message;
    }
  } else if (name === 'shell.env') {
    for (const cb of v2['shell.create.before']) {
      const ev = { command: input.command || '', cwd: input.cwd, timeout: input.timeout || 0, shell: 'nxsh', env: output.env };
      await cb(ev);
      output.env = ev.env;
    }
  }
  return output;
}
function hookNames() {
  const n = new Set(Object.keys(hooks));
  if (v2['tool.execute.before'].length) n.add('tool.execute.before');
  if (v2['tool.execute.after'].length) n.add('tool.execute.after');
  if (v2['permission.evaluate'].length) n.add('permission.ask');
  if (v2['shell.create.before'].length) n.add('shell.env');
  if (subscribers.size) n.add('event');
  return [...n];
}
let events = Promise.resolve();
function event(ev) {
  for (const s of subscribers) s(ev);
  const fns = hooks.event || [];
  if (!fns.length) return;
  events = events.then(async () => {
    for (const fn of fns) { try { await fn({ event: ev }); } catch (e) { console.error(`event hook: ${e && e.stack || e}`); } }
  });
}

// ── The messages ──
const reply = (id, result) => send({ jsonrpc: '2.0', id, result });
const fail = (id, e) => send({ jsonrpc: '2.0', id, error: { code: -32000, message: String(e && (e.message || e)) } });
const running = new Map();   // call id -> AbortController
let loaded;
async function handle(m) {
  if (m.id !== undefined && !m.method) {   // the agent's answer
    const w = waiting.get(m.id);
    if (!w) return;
    waiting.delete(m.id);
    if (m.error) w.reject(new Error(m.error.message)); else w.resolve(m.result);
    return;
  }
  const p = m.params || {};
  switch (m.method) {
    case 'initialize':
      loaded ??= (async () => { for (const s of SPECS) await load(s); })();
      await loaded;
      return reply(m.id, {
        protocolVersion: p.protocolVersion || '2025-06-18',
        serverInfo: { name: 'OpenCodeNX plugins', version: VERSION },
        capabilities: { tools: {}, experimental: { opencodenx: { hooks: hookNames(),
          plugins: plugins.map(e => ({ name: e.name, spec: e.spec, file: e.file, status: e.status, error: e.error, tools: e.tools, hooks: [...new Set(e.hooks)], unused: [...new Set(e.unused)] })) } } },
      });
    case 'notifications/initialized': return;
    case 'ping': return reply(m.id, {});
    case 'tools/list':
      return reply(m.id, { tools: [...tools].map(([name, t]) => ({ name, description: t.description, inputSchema: t.schema })) });
    case 'tools/call': {
      const t = tools.get(p.name);
      if (!t) return fail(m.id, `no plugin tool ${p.name}`);
      const meta = p._meta || {}, ac = new AbortController();
      running.set(m.id, ac);
      const ctx = { sessionID: meta.sessionID || '', messageID: meta.messageID || '', agent: meta.agent || 'build', callID: meta.callID || '',
        directory: meta.directory || DIR, worktree: DIR, abort: ac.signal, signal: ac.signal, metadata: () => {}, ask: async () => {} };
      try {
        const text = await t.run({ ...(p.arguments || {}) }, ctx);
        reply(m.id, { content: [{ type: 'text', text: String(text) }] });
      } catch (e) {
        reply(m.id, { content: [{ type: 'text', text: String(e && (e.message || e)) }], isError: true });
      } finally { running.delete(m.id); }
      return;
    }
    case 'notifications/cancelled': {
      const ac = running.get(p.requestId);
      if (ac) ac.abort();
      return;
    }
    case 'opencodenx/hook':
      try { reply(m.id, { output: await runHook(p.name, p.input || {}, p.output || {}) }); } catch (e) { fail(m.id, e); }
      return;
    case 'notifications/opencodenx/event': return event(p.event || {});
    default:
      if (m.id !== undefined) send({ jsonrpc: '2.0', id: m.id, error: { code: -32601, message: `no method ${m.method}` } });
  }
}
readline.createInterface({ input: process.stdin }).on('line', line => {
  let m;
  try { m = JSON.parse(line); } catch { return; }
  handle(m).catch(e => console.error(e && e.stack || e));
}).on('close', async () => {
  for (const e of plugins) if (e.cleanup) { try { await e.cleanup(); } catch {} }
  process.exit(0);
});
