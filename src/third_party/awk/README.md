# The One True AWK, inside OpenCodeNX

The `awk` of Aho, Weinberger and Kernighan (version 20231127, the second
edition with UTF-8 and `--csv`), from the source package `original-awk`
(`original-awk_2023-11-27.orig.tar.gz`, SHA-256
`f47081a2117813ea58f00252950df62c7fdbdac3e927db42033fd93af547c5ba`).
See `LICENSE`.

## Changes

The Switch can't start other programs, so awk runs in the app's own
process, called by the shell (`src/core/nxsh_awk.cpp`):

* The `.c` files are renamed `awk_*.c`: the build puts every object in one
  folder, and `main.o` is the app's.
* `awk.h` includes `nxawk.h`, which sends stdin/stdout/stderr, files,
  pipes, `system()`, `exit()` and every allocation to the shell (see the
  comment at its top).
* `main()` is `nxawk_main()`, without `setlocale()` or signal handlers.
* Function-level static buffers start again with every run
  (`NXAWK_FRESH`), and each file has a `nxawk_reset_*()` that puts its
  globals back as they are at start-up.
* `execute()` stops a program that nests too deeply before the stack runs
  out.
* `openfile()` doesn't set `FD_CLOEXEC`, and closing `/dev/stdout` keeps the
  shell's stream open.

`awk_gram.c` and `awkgram.tab.h` are made from `awkgram.y` by
`bison -d awkgram.y` (bison 3.8.2). `awk_proctab.c` is the table that
awk's `maketab` writes, made from the same list.
