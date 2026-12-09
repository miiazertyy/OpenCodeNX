// Node's callback scopes (MakeCallback's InternalCallbackScope), shared by the
// bindings that call into JS from the loop: http2's and tls's.
'use strict';

const nx = internal.nx;

// Node's callback scopes. A call into JS (MakeCallback) is a scope; when it
// ends and no other is open, the ticks and microtasks queued run, there and
// then. Reads and write completions come from the loop with none open, so
// each core.js callback they lead to gets its ticks run before nghttp2 goes
// on, as in Node.
let scopeDepth = 0;
let loopEntries = 0;
function fromLoop(fn) {
  if (scopeDepth > 0) return fn();
  loopEntries++;
  try {
    return fn();
  } finally {
    loopEntries--;
  }
}
// A throw with no JS below (an entry from the loop) is an uncaught exception
// there and then, as V8's message listener makes it in Node; the binding
// goes on. With JS below, it goes up to that JS.
function mc(fn, thisArg, ...args) {
  if (typeof fn !== 'function') return undefined;
  const outermost = scopeDepth === 0 && loopEntries > 0;
  scopeDepth++;
  let ret;
  try {
    ret = Reflect.apply(fn, thisArg, args);
  } catch (err) {
    if (!outermost) throw err;
    internal.fatal(err, 'uncaughtException');
    return undefined;
  } finally {
    scopeDepth--;
  }
  if (outermost) {
    for (;;) {
      try {
        do {
          internal.drainTicks();
          nx.runMicrotasks();
        } while (internal.hasTicks());
        break;
      } catch (err) {
        internal.fatal(err, 'uncaughtException');
      }
    }
  }
  return ret;
}

module.exports = { fromLoop, mc };
