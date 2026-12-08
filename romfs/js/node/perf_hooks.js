// node:perf_hooks: performance (now, marks, measures, timerify), the
// performance observers and histograms, as Node's lib/perf_hooks.js.
'use strict';

const { inspect } = require('internal/util/inspect');
const { codes: { ERR_INVALID_ARG_TYPE, ERR_INVALID_ARG_VALUE, ERR_ILLEGAL_CONSTRUCTOR, ERR_MISSING_ARGS } } = require('internal/errors');
const kInspect = Symbol.for('nodejs.util.inspect.custom');

const nx = internal.nx;
const startMono = internal.startMono;
const timeOrigin = Date.now() - (nx.monoNs() / 1e6 - startMono);
function now() {
  return nx.monoNs() / 1e6 - startMono;
}

const kConstruct = Symbol('kConstruct');
class PerformanceEntry {
  constructor(key, name, type, start, duration, detail) {
    if (key !== kConstruct) throw new ERR_ILLEGAL_CONSTRUCTOR();
    this._name = name;
    this._type = type;
    this._start = start;
    this._duration = duration;
    this._detail = detail;
  }
  get name() { return this._name; }
  get entryType() { return this._type; }
  get startTime() { return this._start; }
  get duration() { return this._duration; }
  get detail() { return this._detail; }
  toJSON() {
    return { name: this.name, entryType: this.entryType, startTime: this.startTime, duration: this.duration, detail: this.detail };
  }
  [kInspect](depth, options) {
    if (depth < 0) return this;
    return `${this.constructor.name} ${inspect(this.toJSON(), { ...options, depth: options.depth == null ? null : options.depth - 1 })}`;
  }
}
for (const k of ['_name', '_type', '_start', '_duration', '_detail']) {
  Object.defineProperty(PerformanceEntry.prototype, k, { writable: true, enumerable: false, value: undefined });
}
function hide(obj) {
  for (const k of ['_name', '_type', '_start', '_duration', '_detail']) {
    Object.defineProperty(obj, k, { enumerable: false, writable: true, value: obj[k] });
  }
  return obj;
}

class PerformanceMark extends PerformanceEntry {
  constructor(name, options = undefined) {
    if (arguments.length === 0) throw new ERR_MISSING_ARGS('name');
    if (options != null && typeof options !== 'object') throw new ERR_INVALID_ARG_TYPE('options', 'Object', options);
    const start = options?.startTime ?? now();
    if (typeof start !== 'number') throw new ERR_INVALID_ARG_TYPE('options.startTime', 'number', start);
    if (start < 0) throw new ERR_INVALID_ARG_VALUE('options.startTime', start);
    super(kConstruct, `${name}`, 'mark', start, 0, options?.detail === undefined ? null : structuredClone(options.detail));
    hide(this);
  }
}
class PerformanceMeasure extends PerformanceEntry {}
class PerformanceResourceTiming extends PerformanceEntry {}

const entries = [];
const observers = new Set();
function enqueue(entry) {
  entries.push(entry);
  for (const o of observers) o._queue(entry);
}

function mark(name, options) {
  const m = new PerformanceMark(name, options);
  enqueue(m);
  return m;
}

function timeOf(name, what) {
  if (name === undefined) return undefined;
  if (typeof name === 'number') {
    if (name < 0) throw new ERR_INVALID_ARG_VALUE(what, name);
    return name;
  }
  for (let i = entries.length - 1; i >= 0; i--) {
    if (entries[i].entryType === 'mark' && entries[i].name === name) return entries[i].startTime;
  }
  if (name === 'nodeStart' || name === 'v8Start' || name === 'environment' || name === 'bootstrapComplete') return 0;
  throw internal.load('internal_event_target').DOMException
    ? new (internal.load('internal_event_target').DOMException)(`The "${name}" performance mark has not been set`, 'SyntaxError')
    : new Error(`The "${name}" performance mark has not been set`);
}

function measure(name, startOrOptions, endMark) {
  let start, end, duration, detail = null;
  if (startOrOptions !== null && typeof startOrOptions === 'object') {
    ({ start, end, duration, detail = null } = startOrOptions);
    start = timeOf(start, 'startOrMeasureOptions.start');
    end = timeOf(end, 'startOrMeasureOptions.end');
    if (start !== undefined && end === undefined && duration !== undefined) end = start + duration;
    if (start === undefined && end !== undefined && duration !== undefined) start = end - duration;
  } else {
    start = timeOf(startOrOptions, 'startOrMeasureOptions');
    end = timeOf(endMark, 'endMark');
  }
  if (start === undefined) start = 0;
  if (end === undefined) end = now();
  const m = new PerformanceMeasure(kConstruct, `${name}`, 'measure', start, end - start, detail === null ? null : structuredClone(detail));
  hide(m);
  enqueue(m);
  return m;
}

function clear(type, name) {
  for (let i = entries.length - 1; i >= 0; i--) {
    if (entries[i].entryType === type && (name === undefined || entries[i].name === `${name}`)) entries.splice(i, 1);
  }
}

function timerify(fn, options = {}) {
  if (typeof fn !== 'function') throw new ERR_INVALID_ARG_TYPE('fn', 'Function', fn);
  function timerified(...args) {
    const start = now();
    const result = new.target ? Reflect.construct(fn, args, fn) : Reflect.apply(fn, this, args);
    const done = () => {
      const e = hide(new PerformanceEntry(kConstruct, fn.name, 'function', start, now() - start, args));
      for (const o of observers) o._queue(e);
    };
    if (!new.target && result && typeof result.finally === 'function') return result.finally(done);
    done();
    return result;
  }
  Object.defineProperties(timerified, {
    length: { value: fn.length, configurable: true },
    name: { value: `timerified ${fn.name}`, configurable: true },
  });
  void options;
  return timerified;
}

function eventLoopUtilization(util1, util2) {
  const t = now();
  const res = { idle: 0, active: t, utilization: 1 };
  if (util1) {
    const base = util2 || res;
    const active = base.active - util1.active;
    const idle = base.idle - util1.idle;
    return { idle, active, utilization: active / (active + idle || 1) };
  }
  return res;
}

class PerformanceNodeTiming {
  get name() { return 'node'; }
  get entryType() { return 'node'; }
  get startTime() { return 0; }
  get duration() { return now(); }
  get nodeStart() { return 0; }
  get v8Start() { return 0; }
  get environment() { return 0; }
  get bootstrapComplete() { return 0; }
  get loopStart() { return 0; }
  get loopExit() { return -1; }
  get idleTime() { return 0; }
  get uvMetricsInfo() { return { loopCount: 0, events: 0, eventsWaiting: 0 }; }
  toJSON() {
    return { name: 'node', entryType: 'node', startTime: 0, duration: this.duration, nodeStart: 0, v8Start: 0,
      bootstrapComplete: 0, environment: 0, loopStart: 0, loopExit: -1, idleTime: 0 };
  }
  [kInspect](depth, options) {
    if (depth < 0) return this;
    return `PerformanceNodeTiming ${inspect(this.toJSON(), { ...options, depth: options.depth == null ? null : options.depth - 1 })}`;
  }
}
const nodeTiming = new PerformanceNodeTiming();

class Performance extends (require('events')) {
  get timeOrigin() { return timeOrigin; }
  get nodeTiming() { return nodeTiming; }
  now() { return now(); }
  mark(name, options) { return mark(name, options); }
  measure(name, a, b) { return measure(name, a, b); }
  clearMarks(name) { clear('mark', name); }
  clearMeasures(name) { clear('measure', name); }
  clearResourceTimings(name) { clear('resource', name); }
  getEntries() { return entries.slice(); }
  getEntriesByName(name, type) { return entries.filter((e) => e.name === `${name}` && (type === undefined || e.entryType === type)); }
  getEntriesByType(type) { return entries.filter((e) => e.entryType === `${type}`); }
  setResourceTimingBufferSize() {}
  timerify(fn, options) { return timerify(fn, options); }
  eventLoopUtilization(a, b) { return eventLoopUtilization(a, b); }
  markResourceTiming() {}
  toJSON() { return { nodeTiming: nodeTiming.toJSON(), timeOrigin, eventLoopUtilization: eventLoopUtilization() }; }
  [kInspect](depth, options) {
    if (depth < 0) return this;
    return `Performance ${inspect({ nodeTiming, timeOrigin, eventLoopUtilization: this.eventLoopUtilization }, { ...options, depth: options.depth == null ? null : options.depth - 1 })}`;
  }
}
Object.defineProperty(Performance.prototype, Symbol.toStringTag, { value: 'Performance', configurable: true });
const performance = new Performance();
for (const k of Object.keys(performance)) Object.defineProperty(performance, k, { enumerable: false });

class PerformanceObserverEntryList {
  constructor(list) { this._list = list; Object.defineProperty(this, '_list', { enumerable: false }); }
  getEntries() { return this._list.slice(); }
  getEntriesByName(name, type) { return this._list.filter((e) => e.name === `${name}` && (type === undefined || e.entryType === type)); }
  getEntriesByType(type) { return this._list.filter((e) => e.entryType === `${type}`); }
}

const supportedEntryTypes = Object.freeze(['dns', 'function', 'gc', 'http', 'http2', 'mark', 'measure', 'net', 'resource']);
class PerformanceObserver {
  constructor(callback) {
    if (typeof callback !== 'function') throw new ERR_INVALID_ARG_TYPE('callback', 'Function', callback);
    Object.defineProperties(this, {
      _callback: { value: callback },
      _types: { value: new Set(), writable: true },
      _buffer: { value: [], writable: true },
      _scheduled: { value: false, writable: true },
    });
  }
  static get supportedEntryTypes() { return supportedEntryTypes; }
  observe(options = {}) {
    if (options === null || typeof options !== 'object') throw new ERR_INVALID_ARG_TYPE('options', 'Object', options);
    const { entryTypes, type, buffered } = options;
    if (entryTypes === undefined && type === undefined) throw new ERR_MISSING_ARGS('options.entryTypes', 'options.type');
    const list = entryTypes !== undefined ? entryTypes : [type];
    for (const t of list) if (supportedEntryTypes.includes(t)) this._types.add(t);
    observers.add(this);
    if (buffered) for (const e of entries) this._queue(e);
  }
  disconnect() {
    observers.delete(this);
    this._buffer = [];
  }
  takeRecords() {
    const list = this._buffer;
    this._buffer = [];
    return list;
  }
  _queue(entry) {
    if (!this._types.has(entry.entryType)) return;
    this._buffer.push(entry);
    if (!this._scheduled) {
      this._scheduled = true;
      setImmediate(() => {
        this._scheduled = false;
        if (!this._buffer.length) return;
        const list = new PerformanceObserverEntryList(this.takeRecords());
        this._callback.call(this, list, this);
      });
    }
  }
  [kInspect](depth, options) {
    return `PerformanceObserver ${inspect({ connected: observers.has(this), pending: this._buffer.length > 0, entryTypes: [...this._types], buffer: this._buffer }, options)}`;
  }
}

// Histograms: record values, read their statistics.
class RecordableHistogram {
  constructor() { this.reset(); }
  reset() {
    Object.defineProperty(this, '_values', { value: [], writable: true, configurable: true, enumerable: false });
  }
  record(v) {
    if (typeof v === 'bigint') v = Number(v);
    if (typeof v !== 'number') throw new ERR_INVALID_ARG_TYPE('val', ['number', 'bigint'], v);
    this._values.push(v);
  }
  recordDelta() {
    const t = nx.monoNs();
    if (this._last !== undefined) this.record(t - this._last);
    Object.defineProperty(this, '_last', { value: t, writable: true, configurable: true, enumerable: false });
  }
  get count() { return this._values.length; }
  get countBigInt() { return BigInt(this._values.length); }
  get min() { return this._values.length ? Math.min(...this._values) : 9223372036854776000; }
  get minBigInt() { return BigInt(Math.round(this.min)); }
  get max() { return this._values.length ? Math.max(...this._values) : 0; }
  get maxBigInt() { return BigInt(Math.round(this.max)); }
  get mean() { return this._values.length ? this._values.reduce((a, b) => a + b, 0) / this._values.length : NaN; }
  get stddev() {
    const n = this._values.length;
    if (!n) return NaN;
    const m = this.mean;
    return Math.sqrt(this._values.reduce((a, b) => a + (b - m) ** 2, 0) / n);
  }
  get exceeds() { return 0; }
  get exceedsBigInt() { return 0n; }
  percentile(p) {
    if (typeof p !== 'number') throw new ERR_INVALID_ARG_TYPE('percentile', 'number', p);
    if (!(p > 0 && p <= 100)) throw internal.outOfRange('percentile', '> 0 && <= 100', p);
    if (!this._values.length) return 0;
    const v = this._values.slice().sort((a, b) => a - b);
    return v[Math.min(v.length - 1, Math.ceil((p / 100) * v.length) - 1)];
  }
  percentileBigInt(p) { return BigInt(Math.round(this.percentile(p))); }
  get percentiles() {
    const m = new Map();
    if (this._values.length) for (const p of [0, 50, 75, 87.5, 93.75, 96.875, 98.4375, 99.21875, 100]) m.set(p, p === 0 ? this.min : this.percentile(p));
    else m.set(100, 0);
    return m;
  }
  get percentilesBigInt() { return new Map([...this.percentiles].map(([k, v]) => [k, BigInt(Math.round(v))])); }
  add(other) { this._values.push(...other._values); }
  toJSON() {
    return { count: this.count, min: this.min, max: this.max, mean: this.mean, exceeds: 0, stddev: this.stddev, percentiles: Object.fromEntries(this.percentiles) };
  }
  [kInspect](depth, options) {
    return `${this.constructor.name} ${inspect({ min: this.min, max: this.max, mean: this.mean, exceeds: 0, stddev: this.stddev, count: this.count, percentiles: this.percentiles }, options)}`;
  }
}
class IntervalHistogram extends RecordableHistogram {
  enable() {
    if (this._timer) return false;
    Object.defineProperty(this, '_timer', {
      value: setInterval(() => this.recordDelta(), this._resolution || 10).unref(), writable: true, configurable: true, enumerable: false,
    });
    return true;
  }
  disable() {
    if (!this._timer) return false;
    clearInterval(this._timer);
    this._timer = undefined;
    return true;
  }
}

function createHistogram() { return new RecordableHistogram(); }
function monitorEventLoopDelay(options = {}) {
  const h = new IntervalHistogram();
  Object.defineProperty(h, '_resolution', { value: options.resolution || 10, enumerable: false });
  return h;
}

const constants = {
  NODE_PERFORMANCE_GC_MAJOR: 4, NODE_PERFORMANCE_GC_MINOR: 1, NODE_PERFORMANCE_GC_INCREMENTAL: 8,
  NODE_PERFORMANCE_GC_WEAKCB: 16, NODE_PERFORMANCE_GC_FLAGS_NO: 0, NODE_PERFORMANCE_GC_FLAGS_CONSTRUCT_RETAINED: 2,
  NODE_PERFORMANCE_GC_FLAGS_FORCED: 4, NODE_PERFORMANCE_GC_FLAGS_SYNCHRONOUS_PHANTOM_PROCESSING: 8,
  NODE_PERFORMANCE_GC_FLAGS_ALL_AVAILABLE_GARBAGE: 16, NODE_PERFORMANCE_GC_FLAGS_ALL_EXTERNAL_MEMORY: 32,
  NODE_PERFORMANCE_GC_FLAGS_SCHEDULE_IDLE: 64,
};

// For internal/perf/observe: the entries of node:net, node:dns and node:http.
internal.perfHooks = {
  now,
  hasObserver(type) {
    for (const o of observers) if (o._types.has(type)) return true;
    return false;
  },
  nodeEntry(name, type, start, duration, detail) {
    const e = hide(new PerformanceEntry(kConstruct, name, type, start, duration, detail));
    for (const o of observers) o._queue(e);
  },
};

module.exports = {
  Performance, PerformanceEntry, PerformanceMark, PerformanceMeasure, PerformanceObserver,
  PerformanceObserverEntryList, PerformanceResourceTiming, monitorEventLoopDelay, createHistogram,
  performance, constants,
};
