// node:worker_threads, as the main thread sees it. Messages between ports in
// this thread are real (internal/worker_messaging); a Worker, which needs a
// second JavaScript thread, is not there yet.
'use strict';

const EventEmitter = require('events');
const messaging = internal.load('internal_worker_messaging');

const environmentData = new Map();

class Worker extends EventEmitter {
  constructor(filename) {
    super();
    if (typeof filename !== 'string' && !(filename instanceof URL)) {
      throw internal.argTypeError('filename', ['string', 'an instance of URL'], filename);
    }
    throw internal.codeError(Error, 'ERR_NOT_SUPPORTED', "Worker threads are not available in OpenCodeNX's node");
  }
}

module.exports = {
  isInternalThread: false,
  isMainThread: true,
  MessagePort: messaging.MessagePort,
  MessageChannel: messaging.MessageChannel,
  markAsUncloneable: messaging.markAsUncloneable,
  markAsUntransferable: messaging.markAsUntransferable,
  isMarkedAsUntransferable: messaging.isMarkedAsUntransferable,
  moveMessagePortToContext: messaging.moveMessagePortToContext,
  receiveMessageOnPort: messaging.receiveMessageOnPort,
  resourceLimits: {},
  async postMessageToThread(threadId) {
    if (threadId === 0) throw internal.codeError(Error, 'ERR_WORKER_MESSAGING_SAME_THREAD', 'Cannot sent a message to the same thread');
    throw internal.codeError(Error, 'ERR_WORKER_MESSAGING_FAILED', 'Cannot find the destination thread or listener');
  },
  threadId: 0,
  threadName: '',
  SHARE_ENV: Symbol.for('nodejs.worker_threads.SHARE_ENV'),
  Worker,
  parentPort: null,
  workerData: null,
  BroadcastChannel: messaging.BroadcastChannel,
  setEnvironmentData(key, value) {
    if (value === undefined) environmentData.delete(key);
    else environmentData.set(key, value);
  },
  getEnvironmentData(key) { return environmentData.get(key); },
};
