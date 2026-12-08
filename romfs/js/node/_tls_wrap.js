// node:_tls_wrap — Node.js lib/_tls_wrap.js (MIT), its primordials written out.
'use strict';

const { TLSSocket, Server, createServer, connect } = require('internal/tls/wrap');
module.exports = {
  TLSSocket,
  Server,
  createServer,
  connect,
};
