// node:constants — deprecated, the os, fs and crypto constants in one object,
// as Node's lib/constants.js assembles them from its binding.
'use strict';

const os = require('os');
const fs = require('fs');
const crypto = require('crypto');

Object.assign(exports,
              os.constants.dlopen,
              os.constants.errno,
              os.constants.priority,
              os.constants.signals,
              fs.constants,
              crypto.constants);
// lib/crypto.js adds it to crypto.constants: the binding has no such key.
delete exports.defaultCipherList;
Object.freeze(exports);
