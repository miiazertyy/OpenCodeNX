// node:util/types — what kind of object a value is, from QuickJS's class of
// the object (as V8's checks, a Proxy is a Proxy, not what it wraps).
'use strict';

const classOf = internal.classOf;
const nx = internal.nx;
const is = (name) => (v) => v !== null && (typeof v === 'object' || typeof v === 'function') && classOf(v) === name;
const typedNames = ['Int8Array', 'Uint8Array', 'Uint8ClampedArray', 'Int16Array', 'Uint16Array', 'Int32Array', 'Uint32Array',
  'Float16Array', 'Float32Array', 'Float64Array', 'BigInt64Array', 'BigUint64Array'];
const typedSet = new Set(typedNames);

exports.isArrayBuffer = is('ArrayBuffer');
exports.isSharedArrayBuffer = is('SharedArrayBuffer');
exports.isAnyArrayBuffer = (v) => exports.isArrayBuffer(v) || exports.isSharedArrayBuffer(v);
exports.isTypedArray = (v) => v !== null && typeof v === 'object' && typedSet.has(classOf(v));
exports.isDataView = is('DataView');
exports.isArrayBufferView = (v) => exports.isTypedArray(v) || exports.isDataView(v);
for (const n of typedNames) exports['is' + n] = is(n);
exports.isArgumentsObject = is('Arguments');
exports.isAsyncFunction = (v) => typeof v === 'function' && (classOf(v) === 'AsyncFunction' || classOf(v) === 'AsyncGeneratorFunction');
exports.isGeneratorFunction = (v) => typeof v === 'function' && (classOf(v) === 'GeneratorFunction' || classOf(v) === 'AsyncGeneratorFunction');
exports.isGeneratorObject = (v) => v !== null && typeof v === 'object' && (classOf(v) === 'Generator' || classOf(v) === 'AsyncGenerator');
exports.isNumberObject = is('Number');
exports.isStringObject = is('String');
exports.isBooleanObject = is('Boolean');
exports.isBigIntObject = is('BigInt');
exports.isSymbolObject = is('Symbol');
exports.isBoxedPrimitive = (v) => exports.isNumberObject(v) || exports.isStringObject(v) || exports.isBooleanObject(v) ||
  exports.isBigIntObject(v) || exports.isSymbolObject(v);
exports.isDate = is('Date');
exports.isRegExp = is('RegExp');
exports.isMap = is('Map');
exports.isSet = is('Set');
exports.isWeakMap = is('WeakMap');
exports.isWeakSet = is('WeakSet');
exports.isMapIterator = is('Map Iterator');
exports.isSetIterator = is('Set Iterator');
exports.isPromise = is('Promise');
exports.isProxy = (v) => nx.proxyDetails(v) !== undefined;
exports.isNativeError = is('Error');
exports.isExternal = () => false;
exports.isModuleNamespaceObject = (v) => v !== null && typeof v === 'object' && Object.getPrototypeOf(v) === null &&
  Object.prototype.hasOwnProperty.call(v, Symbol.toStringTag) && v[Symbol.toStringTag] === 'Module' && Object.isSealed(v);
exports.isKeyObject = (v) => v != null && typeof v === 'object' && v[Symbol.for('nx.KeyObject')] === true;
exports.isCryptoKey = (v) => v != null && typeof v === 'object' && v[Symbol.for('nx.CryptoKey')] === true;
