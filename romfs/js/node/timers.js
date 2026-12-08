// node:timers: the event loop's timers (bootstrap.js keeps them).
'use strict';

const t = internal.timers;

function unenroll(item) {
  if (item && item._timer) t.clearTimeout(item._timer);
}
function enroll(item, msecs) {
  item._idleTimeout = msecs;
}
function active(item) {
  unenroll(item);
  if (item && typeof item._onTimeout === 'function' && item._idleTimeout >= 0) {
    item._timer = t.setTimeout(() => item._onTimeout(), item._idleTimeout);
  }
}

module.exports = {
  setTimeout: t.setTimeout,
  clearTimeout: t.clearTimeout,
  setInterval: t.setInterval,
  clearInterval: t.clearTimeout,
  setImmediate: t.setImmediate,
  clearImmediate: t.clearImmediate,
  active,
  _unrefActive: active,
  unenroll: require('util').deprecate(unenroll, 'timers.unenroll() is deprecated. Please use clearTimeout instead.', 'DEP0096'),
  enroll: require('util').deprecate(enroll, 'timers.enroll() is deprecated. Please use setTimeout instead.', 'DEP0095'),
};
Object.defineProperty(module.exports, 'promises', {
  enumerable: true, configurable: true,
  get() { return require('timers/promises'); },
});
