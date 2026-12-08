// node:internal/process/task_queues — nextTick and queueMicrotask, the
// loop's (bootstrap.js).
'use strict';

module.exports = {
  nextTick: process.nextTick,
  queueMicrotask: globalThis.queueMicrotask,
  runNextTicks() { internal.drainTicks(); },
  setHasTickScheduled() {},
  setTickCallback() {},
};
