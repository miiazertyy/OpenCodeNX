# QuickJS 2026-06-04

The files here are QuickJS by Fabrice Bellard and Charlie Gordon, version
2026-06-04, from https://bellard.org/quickjs/quickjs-2026-06-04.tar.xz
(SHA-256 b376e839b322978313d929fd20663b11ba58b75df5a46c126dd19ea2fa70ad2a),
under the MIT License (see `LICENSE`). `qjs.c`, `qjsc.c` and
`quickjs-libc.c` are left out: nxsh gives the engine its own runtime
(`src/core/nxsh_js.cpp`), with Node's library in `romfs/js/node`.

nxsh runs it as its `qjs` and `node` commands, inside the app. The changes,
each marked `OpenCodeNX` in the source:

* `JS_SetLazyErrorStack()`: the frames of a new error go to a private
  property instead of `stack`, so the runtime can build `stack` the way V8
  does (its first line is "Name: message", made when it is first read).
  `JS_GetErrorBacktrace()` reads that property.
* `JS_GetProxyDetails()`: the target or handler of a proxy without running
  its traps, for `util.inspect()` and `util.types.isProxy()`.
* Stack positions as V8 has them: a call at the callee's name (`f(`,
  `a.f(`; the `new` of `new F(`), a property read at its name, and a
  `return f()` at the call rather than the `return`.
* V8's frame names when the lazy stack is on: `Type.fn [as method]`,
  `new F`, a class's name before its static methods. The receiver and the
  call flags are kept in each `JSStackFrame` for this, and class
  constructors are marked in their bytecode (`is_class_constructor`).
* V8's error messages when the lazy stack is on (`V8_MESSAGES`), so
  `node` scripts and their tests see the text Node prints:
  * calls and `new` name the callee as written (`o.f is not a function`),
    reading a property of `null` says which one, and `for…of`, spread and
    destructuring name what was not iterable or could not be
    destructured. The compiler records where `for…of`, `...x` and the
    patterns read their value for this.
  * `JSON.parse` failures are scanned again as V8's parser reads them, for
    its position, line and column, and `JSON.stringify` describes the
    circle it found.
  * syntax errors name the token found ("Unexpected identifier 'b'"), and
    regular expressions, private fields, `in`, `instanceof`, BigInt
    mixing, read-only and non-extensible objects and the built-ins'
    receiver checks use V8's words. `v8_translate()` rewrites the fixed
    messages in one table.
* `JS_SetArrayBufferWasmMemory()` and `JS_SetArrayBufferData()`, for
  `WebAssembly.Memory`: its buffer cannot be transferred
  ("ArrayBuffer is not detachable and could not be cloned."), and a
  shared memory's `SharedArrayBuffer` follows its bytes when it grows.
* `JS_NewSharedArrayBufferFrom()` and `JS_GetSharedArrayBuffer()`, so a
  `SharedArrayBuffer` can be shared with a Worker's runtime (one may be
  growable when its memory was allocated at its maximum size), and
  `Atomics.wait()` waits in steps of 20 ms, asking the interrupt handler
  between them, so a terminated Worker or a cancelled run stops waiting.
* A native function's source text is on one line, as V8 prints it
  (`function max() { [native code] }`).
* `js_malloc_usable_size` returns 0 on the Switch (newlib has no
  `malloc_usable_size()`), as it does under Emscripten.
* `getTimezoneOffset()` asks the console's time zone setting on the
  Switch (newlib's local time is always UTC).
* `opencodenx_local_offset`: the embedder can give local time itself, to
  the second, for `node` under a `TZ` of its own (V8's choice of the
  earlier time where clocks go back, and the time before a gap).

The Makefile builds these files with `NDEBUG` and the flags in
`QJS_FLAGS`; CMake globs them for the host build.
