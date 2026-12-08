// node:internal/webstreams/transfer: streams move between workers, which
// this node does not have.
'use strict';

module.exports = {
  newCrossRealmReadableStream() { throw internal.codeError(Error, 'ERR_NOT_SUPPORTED', 'transferring streams needs worker threads'); },
  newCrossRealmWritableSink() { throw internal.codeError(Error, 'ERR_NOT_SUPPORTED', 'transferring streams needs worker threads'); },
  CrossRealmTransformReadableSource: class {},
  CrossRealmTransformWritableSink: class {},
  CloneableDOMException: class {},
  InternalCloneableDOMException: class {},
};
