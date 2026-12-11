# wasm3 0.9.2

The files here are wasm3, the WebAssembly interpreter by Volodymyr Shymanskyy
and Steven Massey, version 0.9.2, from https://github.com/wasm3/wasm3 at
commit 28ecb9af6d2040e474a70f7cb7f43666740141fb (29 September 2026), under
the MIT License (see `LICENSE`). Only `source/` is kept, without its WASI,
libc, tracer and uvwasi APIs (`m3_api_*`), its POSIX and Windows hosts
(`m3_host_posix.h`, `m3_host_win32.h`) and its `extensions/` and `extra/`.

nxsh's `node` runs it as `WebAssembly` (`src/core/nxsh_wasm.cpp`, with the
JavaScript side in `romfs/js/node/internal_wasm.js`). What it compiles is
WebAssembly 2.0 and these proposals: sign extension, saturating
conversions, multiple values, bulk memory, reference types, tail calls,
extended constants, multiple memories, memory64, atomics (threads),
exception handling with `exnref` (`try_table`) and typed function
references. It has no SIMD and no legacy exception handling (`try`).

The changes, each marked `OpenCodeNX` in the source:

* `m3_config.h`: no POSIX or Windows host, no stack switching, snapshots,
  gas metering, wide arithmetic or compact imports.
* Traps as V8 tells them apart: a remainder by zero has its own
  (`m3Err_trapRemainderByZero`), and a float out of an integer's range is
  the same trap as NaN (`m3_math_utils.h`).
* `m3_MemoryGrown`: a hook the host sets, called after each `memory.grow`
  that succeeds, a grow by 0 included, so that it can detach the memory's
  old `ArrayBuffer` (`m3_env.h`, `m3_env.c`, `m3_exec.h`).
* Each turn of a loop calls `m3_Yield()`, as each call does, so that a
  loop that never calls can be stopped (`m3_exec.h`).
* The validator rejects an opcode the compiler cannot compile when it
  checks the function, not when the function first runs (`m3_validate.c`).
* A table may declare a maximum above 10,000,000 elements, as V8 allows; it
  still grows no further than that, and a maximum of 0 holds
  (`m3_parse.c`, `m3_exec.h`).
* Threads sharing a memory, for nxsh's WASI layer (wasi-threads,
  `src/core/nxsh_wasi.cpp`): a memory header holds a pointer to the bytes
  (`m3MemData`, `m3_core.h`, `m3_exec_defs.h`); in a runtime whose
  `sharedMemoryCapacity` is set, a shared memory is allocated once and never
  moves, another runtime's module can attach its imported memory to it
  (`shareSource`), and a grow through any of them reaches them all
  (`Memory_GrowShared`, `m3_env.h`, `m3_env.c`, `m3_exec.h`); atomic
  accesses are real atomics (`m3_atomic.h`), and `memory.atomic.wait` and
  `notify` on such a memory go to the host's hooks (`m3_exec_atomic.h`).

The Makefile builds these files with `-Os`; CMake globs them for the host
build.
