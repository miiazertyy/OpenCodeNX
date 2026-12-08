'use strict';
module.exports = {
  get TextDecoder() { return require('util').TextDecoder; },
  get TextEncoder() { return require('util').TextEncoder; },
};
