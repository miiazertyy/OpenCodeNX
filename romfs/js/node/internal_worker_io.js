// node:internal/worker/io: message ports, which need worker threads.
'use strict';

function unavailable(name) {
  const C = class {
    constructor() {
      throw internal.codeError(Error, 'ERR_NOT_SUPPORTED', `${name} is not available in OpenCodeNX's node`);
    }
  };
  Object.defineProperty(C, 'name', { value: name });
  return C;
}

module.exports = {
  MessageChannel: unavailable('MessageChannel'),
  MessagePort: unavailable('MessagePort'),
  BroadcastChannel: unavailable('BroadcastChannel'),
};
