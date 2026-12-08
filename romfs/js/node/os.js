// node:os: the console as Node describes a system.
'use strict';

const { codes: { ERR_INVALID_ARG_TYPE } } = require('internal/errors');
const { validateInteger } = require('internal/validators');
const nx = internal.nx;

const info = nx.sysinfo();
const onSwitch = info.hostname === 'nintendo-switch';

const constants = {
  UV_UDP_REUSEADDR: 4,
  dlopen: { RTLD_LAZY: 1, RTLD_NOW: 2, RTLD_GLOBAL: 256, RTLD_LOCAL: 0, RTLD_DEEPBIND: 8 },
  errno: {
    E2BIG: 7, EACCES: 13, EADDRINUSE: 98, EADDRNOTAVAIL: 99, EAFNOSUPPORT: 97, EAGAIN: 11, EALREADY: 114, EBADF: 9,
    EBADMSG: 74, EBUSY: 16, ECANCELED: 125, ECHILD: 10, ECONNABORTED: 103, ECONNREFUSED: 111, ECONNRESET: 104,
    EDEADLK: 35, EDESTADDRREQ: 89, EDOM: 33, EDQUOT: 122, EEXIST: 17, EFAULT: 14, EFBIG: 27, EHOSTUNREACH: 113,
    EIDRM: 43, EILSEQ: 84, EINPROGRESS: 115, EINTR: 4, EINVAL: 22, EIO: 5, EISCONN: 106, EISDIR: 21, ELOOP: 40,
    EMFILE: 24, EMLINK: 31, EMSGSIZE: 90, EMULTIHOP: 72, ENAMETOOLONG: 36, ENETDOWN: 100, ENETRESET: 102,
    ENETUNREACH: 101, ENFILE: 23, ENOBUFS: 105, ENODATA: 61, ENODEV: 19, ENOENT: 2, ENOEXEC: 8, ENOLCK: 37,
    ENOLINK: 67, ENOMEM: 12, ENOMSG: 42, ENOPROTOOPT: 92, ENOSPC: 28, ENOSR: 63, ENOSTR: 60, ENOSYS: 38,
    ENOTCONN: 107, ENOTDIR: 20, ENOTEMPTY: 39, ENOTSOCK: 88, ENOTSUP: 95, ENOTTY: 25, ENXIO: 6, EOPNOTSUPP: 95,
    EOVERFLOW: 75, EPERM: 1, EPIPE: 32, EPROTO: 71, EPROTONOSUPPORT: 93, EPROTOTYPE: 91, ERANGE: 34, EROFS: 30,
    ESPIPE: 29, ESRCH: 3, ESTALE: 116, ETIME: 62, ETIMEDOUT: 110, ETXTBSY: 26, EWOULDBLOCK: 11, EXDEV: 18,
  },
  signals: {
    SIGHUP: 1, SIGINT: 2, SIGQUIT: 3, SIGILL: 4, SIGTRAP: 5, SIGABRT: 6, SIGIOT: 6, SIGBUS: 7, SIGFPE: 8, SIGKILL: 9,
    SIGUSR1: 10, SIGSEGV: 11, SIGUSR2: 12, SIGPIPE: 13, SIGALRM: 14, SIGTERM: 15, SIGCHLD: 17, SIGSTKFLT: 16,
    SIGCONT: 18, SIGSTOP: 19, SIGTSTP: 20, SIGTTIN: 21, SIGTTOU: 22, SIGURG: 23, SIGXCPU: 24, SIGXFSZ: 25,
    SIGVTALRM: 26, SIGPROF: 27, SIGWINCH: 28, SIGIO: 29, SIGPOLL: 29, SIGPWR: 30, SIGSYS: 31,
  },
  priority: {
    PRIORITY_LOW: 19, PRIORITY_BELOW_NORMAL: 10, PRIORITY_NORMAL: 0, PRIORITY_ABOVE_NORMAL: -7, PRIORITY_HIGH: -14,
    PRIORITY_HIGHEST: -20,
  },
};
Object.freeze(constants.dlopen);
Object.freeze(constants.errno);
Object.freeze(constants.signals);
Object.freeze(constants.priority);
Object.freeze(constants);

const env = () => process.env;
const bootTime = Date.now() - performance.now();

function homedir() {
  return env().HOME || (onSwitch ? '/' : '/root');
}
function tmpdir() {
  let path = env().TMPDIR || env().TMP || env().TEMP || '/tmp';
  if (path.length > 1 && path.endsWith('/')) path = path.slice(0, -1);
  return path;
}

function cpus() {
  const model = onSwitch ? 'ARM Cortex-A57' : (info.arch === 'arm64' ? 'ARM' : 'CPU');
  const speed = onSwitch ? 1020 : 0;
  const up = Math.floor((Date.now() - bootTime) / 10);
  return Array.from({ length: info.cpus }, () => ({ model, speed, times: { user: up, nice: 0, sys: 0, idle: 0, irq: 0 } }));
}

const totalMem = onSwitch ? 4 * 1024 * 1024 * 1024 : 8 * 1024 * 1024 * 1024;

function userInfo(options = undefined) {
  if (options != null && typeof options !== 'object') throw new ERR_INVALID_ARG_TYPE('options', 'Object', options);
  const name = env().USER || 'switch';
  const out = { __proto__: null, uid: 0, gid: 0, username: name, homedir: homedir(), shell: '/bin/sh' };
  if (options?.encoding === 'buffer') {
    const { Buffer } = require('buffer');
    out.username = Buffer.from(out.username);
    out.homedir = Buffer.from(out.homedir);
    out.shell = Buffer.from(out.shell);
  }
  return out;
}

const priorities = new Map();
function getPriority(pid = 0) {
  validateInteger(pid, 'pid');
  return priorities.get(pid) ?? 0;
}
function setPriority(pid, priority) {
  if (priority === undefined) {
    priority = pid;
    pid = 0;
  }
  validateInteger(pid, 'pid');
  validateInteger(priority, 'priority', -20, 19);
  priorities.set(pid, priority);
}

module.exports = {
  arch: () => process.arch,
  availableParallelism: () => info.cpus,
  cpus,
  endianness: () => 'LE',
  freemem: () => Math.max(0, totalMem - nx.sysinfo().rss - 512 * 1024 * 1024),
  getPriority,
  homedir,
  hostname: () => info.hostname,
  loadavg: () => [0, 0, 0],
  networkInterfaces: () => ({
    lo: [{ address: '127.0.0.1', netmask: '255.0.0.0', family: 'IPv4', mac: '00:00:00:00:00:00', internal: true, cidr: '127.0.0.1/8' }],
  }),
  platform: () => process.platform,
  release: () => (onSwitch ? '20.0.0' : '6.0.0'),
  setPriority,
  tmpdir,
  totalmem: () => totalMem,
  type: () => 'Linux',
  userInfo,
  uptime: () => Math.floor((Date.now() - bootTime) / 1000),
  version: () => (onSwitch ? 'Horizon (Nintendo Switch)' : `#1 SMP QuickJS ${info.quickjs}`),
  machine: () => (info.arch === 'arm64' ? 'aarch64' : 'x86_64'),
  constants,
  EOL: '\n',
  devNull: '/dev/null',
};
for (const k of ['arch', 'availableParallelism', 'cpus', 'endianness', 'freemem', 'getPriority', 'homedir', 'hostname',
  'loadavg', 'networkInterfaces', 'platform', 'release', 'setPriority', 'tmpdir', 'totalmem', 'type', 'userInfo',
  'uptime', 'version', 'machine']) {
  module.exports[k][Symbol.toPrimitive] = () => module.exports[k]();
}
