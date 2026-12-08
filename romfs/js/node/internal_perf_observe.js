// node:internal/perf/observe — what Node's network modules use to time
// their work for a PerformanceObserver (perf_hooks.js keeps the observers;
// before it loads there are none).
'use strict';

function hasObserver(type) {
  return internal.perfHooks ? internal.perfHooks.hasObserver(type) : false;
}

function startPerf(target, key, context = {}) {
  target[key] = { ...context, startTime: internal.perfHooks ? internal.perfHooks.now() : 0 };
}

function stopPerf(target, key, context = {}) {
  const ctx = target[key];
  if (!ctx || !internal.perfHooks) return;
  const startTime = ctx.startTime;
  internal.perfHooks.nodeEntry(ctx.name, ctx.type, startTime, internal.perfHooks.now() - startTime,
    { ...ctx.detail, ...context.detail });
}

module.exports = { hasObserver, startPerf, stopPerf };
