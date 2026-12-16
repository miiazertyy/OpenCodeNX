# TinyCC 0.9.28rc

The files here are TinyCC (the Tiny C Compiler) by Fabrice Bellard and its
contributors, version 0.9.28rc, from the `mob` branch of
https://repo.or.cz/tinycc.git at commit 6b8bc7f, under the GNU Lesser
General Public License 2.1 (see `COPYING`).

Kept: the compiler (`libtcc.c` and the files it includes: `tccpp.c`,
`tccgen.c`, `tccdbg.c`, `tccasm.c`, `tccelf.c`, `tccrun.c` and their
headers), the AArch64 back end (`arm64-*`) the console uses, the x86-64
back end (`x86_64-*`, `i386-asm.*`) the PC build and its tests use, and
`lib/va_list.c` (x86-64 `va_arg`). Its `tcc.c` driver, `tcctools.c`, the
other back ends, `lib/`'s other files, `win32/`, `tests/` and the build
files are left out. Its `include/` is in `romfs/tcc/include/` without
`varargs.h`, `stdatomic.h` and `tgmath.h`, next to the C library headers
OpenCodeNX writes for it.

nxsh's `tcc` command runs it (`src/core/nxsh_tcc.cpp`, with the C library
table in `src/core/nxsh_tcc_libc.c`): programs are compiled into memory
and run inside the app with `-run`, and `-c` and `-E` work as usual.

OpenCodeNX's own files:

* `config.h`: a static build with no backtraces, bounds checking or
  semaphore, `tccdefs.h` read from the include folder, and the run memory
  given by the app.
* `ocnx_tcc.h`: sends `exit`, `printf`, `open`, `fopen`, `unlink` and
  `realpath` to the app, so that files are nxsh's own paths, and declares
  the run memory hooks (`ocnx_runmem_*`).
* `ocnx_driver.c` and `ocnx_driver.h`: the `tcc` command line, written
  after `tcc.c`'s `main` for the console (no executables or archives, the
  C library given by the app).

The changes, each marked `OpenCodeNX` in the source:

* `tcc.h`: includes `ocnx_tcc.h`, and `TCCState` holds the app's run
  memory and how far past their address writes go while a program loads.
* `tccrun.c`: the memory a program runs in comes from the app
  (`ocnx_runmem_alloc`, `ocnx_runmem_ready`, `ocnx_runmem_protect`,
  `ocnx_runmem_free`): on the console, code memory mapped twice or a
  process code mapping; on a PC, memory mapped twice. Its built-in symbol
  table is empty, as the app gives the symbols.
* `libtcc.c`: `realpath` compares nxsh's own names, `-` reads the
  command's stdin, and `ocnx_driver.c` is included at the end.
