'use strict';
module.exports = { addAbortListener: (signal, listener) => require('events').addAbortListener(signal, listener) };
