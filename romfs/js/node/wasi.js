// node:wasi: the WASI class, its options checked as Node checks them. A
// module cannot start: this console's JavaScript has no WebAssembly.
'use strict';

const { validateArray, validateBoolean, validateFunction, validateInt32, validateObject, validateString, validateUndefined } = require('internal/validators');
const { ERR_INVALID_ARG_VALUE, ERR_WASI_ALREADY_STARTED } = require('internal/errors').codes;

process.emitWarning('WASI is an experimental feature and might change at any time', 'ExperimentalWarning');

const kStarted = Symbol('kStarted');
const kVersion = Symbol('kVersion');
const ENOSYS = 52;

const syscalls = ['args_get', 'args_sizes_get', 'clock_res_get', 'clock_time_get', 'environ_get',
  'environ_sizes_get', 'fd_advise', 'fd_allocate', 'fd_close', 'fd_datasync', 'fd_fdstat_get',
  'fd_fdstat_set_flags', 'fd_fdstat_set_rights', 'fd_filestat_get', 'fd_filestat_set_size',
  'fd_filestat_set_times', 'fd_pread', 'fd_prestat_get', 'fd_prestat_dir_name', 'fd_pwrite', 'fd_read',
  'fd_readdir', 'fd_renumber', 'fd_seek', 'fd_sync', 'fd_tell', 'fd_write', 'path_create_directory',
  'path_filestat_get', 'path_filestat_set_times', 'path_link', 'path_open', 'path_readlink',
  'path_remove_directory', 'path_rename', 'path_symlink', 'path_unlink_file', 'poll_oneoff', 'proc_exit',
  'proc_raise', 'random_get', 'sched_yield', 'sock_accept', 'sock_recv', 'sock_send', 'sock_shutdown'];

class WASI {
  constructor(options = {}) {
    validateObject(options, 'options');
    validateString(options.version, 'options.version');
    if (options.version !== 'unstable' && options.version !== 'preview1') {
      throw new ERR_INVALID_ARG_VALUE('options.version', options.version, 'unsupported WASI version');
    }
    this[kVersion] = options.version;
    if (options.args !== undefined) validateArray(options.args, 'options.args');
    if (options.env !== undefined) validateObject(options.env, 'options.env');
    if (options.preopens !== undefined) validateObject(options.preopens, 'options.preopens');
    for (const fd of ['stdin', 'stdout', 'stderr']) {
      if (options[fd] !== undefined) validateInt32(options[fd], `options.${fd}`, 0);
    }
    if (options.returnOnExit !== undefined) validateBoolean(options.returnOnExit, 'options.returnOnExit');
    const wasiImport = {};
    for (const name of syscalls) wasiImport[name] = { [name]() { return ENOSYS; } }[name];
    this.wasiImport = wasiImport;
    this[kStarted] = false;
  }

  #check(instance, start) {
    if (this[kStarted]) throw new ERR_WASI_ALREADY_STARTED();
    this[kStarted] = true;   // as Node's: even when the instance is not one
    validateObject(instance, 'instance');
    validateObject(instance.exports, 'instance.exports');
    const { _initialize, _start } = instance.exports;
    if (start) {
      validateFunction(_start, 'instance.exports._start');
      validateUndefined(_initialize, 'instance.exports._initialize');
    } else {
      validateUndefined(_start, 'instance.exports._start');
      if (_initialize !== undefined) validateFunction(_initialize, 'instance.exports._initialize');
    }
    throw internal.codeError(Error, 'ERR_NOT_SUPPORTED', "WebAssembly is not available in OpenCodeNX's node");
  }

  start(instance) { this.#check(instance, true); }

  initialize(instance) { this.#check(instance, false); }

  getImportObject() {
    return { [this[kVersion] === 'unstable' ? 'wasi_unstable' : 'wasi_snapshot_preview1']: this.wasiImport };
  }
}

module.exports = { WASI };
