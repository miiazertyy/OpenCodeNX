// node:inspector/promises: node:inspector, its Session's post a promise.
'use strict';

const inspector = require('inspector');

class Session extends inspector.Session {
  async post(method, params) {
    return new Promise((resolve, reject) => {
      super.post(method, params, (err, result) => (err ? reject(err) : resolve(result)));
    });
  }
}

module.exports = {
  open: inspector.open,
  close: inspector.close,
  url: inspector.url,
  waitForDebugger: inspector.waitForDebugger,
  console: inspector.console,
  Session,
  Network: inspector.Network,
  NetworkResources: inspector.NetworkResources,
};
