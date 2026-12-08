// node:internal/worker/js_transferable: there are no workers to transfer
// objects to; the symbols exist so that classes can declare them.
'use strict';

module.exports = {
  kClone: Symbol('kClone'),
  kDeserialize: Symbol('kDeserialize'),
  kTransfer: Symbol('kTransfer'),
  kTransferList: Symbol('kTransferList'),
  markTransferMode() {},
  structuredClone: (value, options) => internal.load('internal_clone').structuredClone(value, options),
};
