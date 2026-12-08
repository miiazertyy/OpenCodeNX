// node:_tls_common — Node.js lib/_tls_common.js (MIT), its primordials written out.
'use strict';

const { SecureContext, createSecureContext, translatePeerCertificate } = require('internal/tls/common');
module.exports = {
  SecureContext,
  createSecureContext,
  translatePeerCertificate,
};
