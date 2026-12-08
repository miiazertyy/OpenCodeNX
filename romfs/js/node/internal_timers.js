// node:internal/timers — the parts of Node's lib/internal/timers.js its
// network modules use, on the loop's timers (bootstrap.js).
'use strict';

const { validateNumber } = require('internal/validators');
const { codes: { ERR_OUT_OF_RANGE } } = require('internal/errors');

const TIMEOUT_MAX = 2 ** 31 - 1;
const kTimeout = Symbol('timeout');
const kRefed = Symbol('refed');

// A timer that does not hold the process open.
function setUnrefTimeout(callback, after) {
  return internal.timers.setTimeout(callback, after).unref();
}

function getTimerDuration(msecs, name) {
  validateNumber(msecs, name);
  if (msecs < 0 || !Number.isFinite(msecs)) {
    throw new ERR_OUT_OF_RANGE(name, 'a non-negative finite number', msecs);
  }
  if (msecs > TIMEOUT_MAX) {
    process.emitWarning(`${msecs} does not fit into a 32-bit signed integer.` +
                        `\nTimer duration was truncated to ${TIMEOUT_MAX}.`,
                        'TimeoutOverflowWarning');
    return TIMEOUT_MAX;
  }
  return msecs;
}

module.exports = {
  TIMEOUT_MAX,
  kTimeout,
  kRefed,
  setUnrefTimeout,
  getTimerDuration,
  Timeout: internal.Timeout,
  Immediate: internal.Immediate,
};
