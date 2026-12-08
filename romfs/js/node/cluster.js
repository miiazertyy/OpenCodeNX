// node:cluster, as a primary that cannot fork: workers need a second node
// process with an IPC channel, which this console does not have.
'use strict';

const EventEmitter = require('events');

const SCHED_NONE = 1;
const SCHED_RR = 2;

// A worker, as cluster.workers would list it.
function Worker(options) {
  if (!(this instanceof Worker)) return new Worker(options);
  EventEmitter.call(this);
  if (options === null || typeof options !== 'object') options = {};
  this.exitedAfterDisconnect = undefined;
  this.state = options.state || 'none';
  this.id = options.id | 0;
  if (options.process) this.process = options.process;
}
Object.setPrototypeOf(Worker.prototype, EventEmitter.prototype);
Object.setPrototypeOf(Worker, EventEmitter);
Worker.prototype.kill = function kill() { this.destroy(); };
Worker.prototype.send = function send(...args) {
  return this.process ? this.process.send(...args) : false;
};
Worker.prototype.isDead = function isDead() {
  return !this.process || this.process.exitCode != null || this.process.signalCode != null;
};
Worker.prototype.isConnected = function isConnected() {
  return Boolean(this.process && this.process.connected);
};
Worker.prototype.disconnect = function disconnect() {
  this.exitedAfterDisconnect = true;
  return this;
};
Worker.prototype.destroy = function destroy() {
  this.exitedAfterDisconnect = true;
  if (this.process && !this.isDead()) this.process.kill();
};

const cluster = new EventEmitter();
let initialized = false;

cluster.isWorker = false;
cluster.isMaster = true;
cluster.isPrimary = true;
cluster.Worker = Worker;
cluster.workers = {};
cluster.settings = {};
cluster.SCHED_NONE = SCHED_NONE;
cluster.SCHED_RR = SCHED_RR;
const policy = process.env.NODE_CLUSTER_SCHED_POLICY;
cluster.schedulingPolicy = policy === 'rr' ? SCHED_RR : policy === 'none' ? SCHED_NONE : SCHED_RR;

cluster.setupPrimary = function setupPrimary(options) {
  const settings = {
    args: process.argv.slice(2),
    exec: process.argv[1],
    execArgv: process.execArgv,
    silent: false,
    ...cluster.settings,
    ...options,
  };
  cluster.settings = settings;
  if (!initialized) {
    initialized = true;
    if (cluster.schedulingPolicy !== SCHED_NONE && cluster.schedulingPolicy !== SCHED_RR) {
      throw new Error(`Bad cluster.schedulingPolicy: ${cluster.schedulingPolicy}`);
    }
  }
  process.nextTick(() => cluster.emit('setup', settings));
};
cluster.setupMaster = cluster.setupPrimary;

cluster.fork = function fork() {
  cluster.setupPrimary();
  throw internal.codeError(Error, 'ERR_NOT_SUPPORTED', "cluster.fork() is not available in OpenCodeNX's node: it needs a second node process");
};

cluster.disconnect = function disconnect(cb) {
  process.nextTick(() => {
    cluster.emit('disconnect');
    if (typeof cb === 'function') cb();
  });
};

module.exports = cluster;
