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
* `js_malloc_usable_size` returns 0 on the Switch (newlib has no
  `malloc_usable_size()`), as it does under Emscripten.
* `getTimezoneOffset()` takes the Windows path on the Switch: newlib's
  `struct tm` has no `tm_gmtoff`.

The Makefile builds these files with `NDEBUG` and the flags in
`QJS_FLAGS`; CMake globs them for the host build.
