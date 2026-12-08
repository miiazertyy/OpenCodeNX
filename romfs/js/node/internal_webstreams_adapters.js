// Node streams to web streams and back: only what stream_web provides.
'use strict';
const fail = (what) => () => {
  throw internal.codeError(Error, 'ERR_NOT_SUPPORTED', `${what} is not available in OpenCodeNX's node`);
};
module.exports = new Proxy({}, { get: (t, k) => typeof k === 'string' ? fail(`stream.${k}`) : undefined });
