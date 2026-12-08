// node:inspector, as a Node built without the inspector has it once loaded:
// a session cannot connect, there is no debugger to open or wait for.
'use strict';

const EventEmitter = require('events');
const {
  ERR_INSPECTOR_ALREADY_CONNECTED, ERR_INSPECTOR_NOT_ACTIVE, ERR_INSPECTOR_NOT_AVAILABLE,
  ERR_INSPECTOR_NOT_CONNECTED, ERR_INSPECTOR_NOT_WORKER,
} = require('internal/errors').codes;
const { validateString, validateObject, validateFunction } = require('internal/validators');

const kConnection = Symbol('connectionProperty');

class Session extends EventEmitter {
  constructor() {
    super();
    this[kConnection] = null;
  }

  connect() {
    if (this[kConnection]) throw new ERR_INSPECTOR_ALREADY_CONNECTED('The inspector session');
    throw new ERR_INSPECTOR_NOT_AVAILABLE();
  }

  connectToMainThread() {
    throw new ERR_INSPECTOR_NOT_WORKER();
  }

  post(method, params, callback) {
    validateString(method, 'method');
    if (!callback && typeof params === 'function') {
      callback = params;
      params = null;
    }
    if (params) validateObject(params, 'params');
    if (callback) validateFunction(callback, 'callback');
    if (!this[kConnection]) throw new ERR_INSPECTOR_NOT_CONNECTED();
  }

  disconnect() {
    this[kConnection] = null;
  }
}

function open() {
  throw new ERR_INSPECTOR_NOT_AVAILABLE();
}

function waitForDebugger() {
  throw new ERR_INSPECTOR_NOT_ACTIVE();
}

// The console that writes to the inspector only: nothing to write to here.
const inspectorConsole = {};
for (const name of ['debug', 'error', 'info', 'log', 'warn', 'dir', 'dirxml', 'table', 'trace', 'group',
  'groupCollapsed', 'groupEnd', 'clear', 'count', 'countReset', 'assert', 'profile', 'profileEnd', 'time',
  'timeLog', 'timeEnd', 'timeStamp', 'context']) {
  inspectorConsole[name] = { [name]() {} }[name];
}

const Network = {
  requestWillBeSent() {},
  responseReceived() {},
  loadingFinished() {},
  loadingFailed() {},
  dataSent() {},
  dataReceived() {},
};

const NetworkResources = {
  put() {},
};

module.exports = {
  open,
  close() {},
  url() { return undefined; },
  waitForDebugger,
  console: inspectorConsole,
  Session,
  Network,
  NetworkResources,
};
