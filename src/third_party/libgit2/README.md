# libgit2 1.9.7

The Git library under OpenCodeNX's `git` (src/core/nxsh_git.cpp). From
Debian's source of libgit2 1.9.7, `libgit2_1.9.7+ds.orig.tar.xz`
(https://deb.debian.org/debian/pool/main/libg/libgit2/, SHA-256
9fa36a88e816cebe0fa9b526800f24550a46de248b989b1560de0990fb8746cc), which is
the upstream release with the bundled zlib, PCRE, llhttp, NTLM and WinHTTP
copies taken out. Its `include/`, `deps/xdiff/` and the `src/libgit2/` and
`src/util/` files a Unix build with Mbed TLS and libssh2 uses: left out are
the command-line program (`src/cli/`), the Windows, macOS and OpenSSL
backends (`src/util/win32/`, `streams/schannel.c`, `streams/stransport.c`,
`streams/openssl_dynamic.c`, `streams/openssl_legacy.c`, the hash backends
other than SHA-1 collision detection and Mbed TLS), GSSAPI, NTLM, SSPI and
WinHTTP authentication, `transports/ssh_exec.c` and `util/unix/process.c`
(SSH through an `ssh` program), and the CMake files. Their headers are kept,
because the files that are compiled include them.

`deps/llhttp/` is llhttp 9.5.0, the HTTP parser libgit2 bundles, from
`deps/llhttp/` of Node.js v24.24.0's source (`node-v24.24.0.tar.xz`,
https://nodejs.org/dist/v24.24.0/, SHA-256
8ee4652b61182ed3770d20d2d2e3ac9cdab571328ebd3f0289359ae2392fbbdd):
`llhttp.h` and `src/{api,http,llhttp}.c`. MIT: see deps/llhttp/LICENSE.

Licenses: libgit2 is GPLv2 with a linking exception; xdiff (`deps/xdiff/`)
is LGPL 2.1 or later; the SHA-1 collision detection, wildmatch and the other
parts each have their notice in COPYING, which has every license's text.

It runs on the app's Mbed TLS (src/third_party/mbedtls) and libssh2
(src/third_party/libssh2). What OpenCodeNX changed or added:

- `src/util/git2_features.h` is OpenCodeNX's, in place of the one libgit2's
  CMake writes from `git2_features.h.in`: threads, nanosecond times, regcomp,
  HTTPS on Mbed TLS with the bundled llhttp, SSH on libssh2, SHA-1 collision
  detection, SHA-256 on Mbed TLS, zlib and poll. On the Switch: no mmap, no
  futimens, no getentropy and no qsort_r.
- `src/libgit2/streams/mbedtls.c` starts PSA (TLS 1.3 in Mbed TLS 3 needs
  it), reads certificate files and folders with stdio (this Mbed TLS is
  built without its file functions), and when no certificate location is
  set, trusts the roots the app's other TLS does (`git_oc_default_roots`,
  in src/core/nxsh_git.cpp).
- `src/util/unix/realpath.c` and `src/util/posix.c`: on the Switch, paths
  are given to libgit2 without the `sdmc:` device, the default one, which
  libgit2 would take for part of a relative path. `p_getcwd` drops it, and
  `p_realpath` resolves `.` and `..` itself (the SD card has no symbolic
  links). `p_rename` removes the target first when the SD card's FAT/exFAT
  refuses to rename over it, so lock files (`config.lock`, `HEAD.lock`...)
  replace the file they lock.
- `src/libgit2/stash.c` writes stash messages without the trailing newline
  git doesn't write, so a stash's commits (and the ids `git stash` prints)
  are the ones git makes.
- `src/libgit2/transports/local.c` pushes to repositories with a work tree
  too; `git push` (src/core/nxsh_git_remote.cpp) applies the remote's
  `receive.denyCurrentBranch` first, as git's receive-pack does.
- `src/libgit2/transports/smart.h`, `smart_pkt.c` and `smart_protocol.c`
  ask the server for the `no-progress` and `quiet` capabilities when
  `git_oc_no_progress` is set (no one watches the output), so the remote
  sends no progress text, as git's fetch and push off a terminal do.
- `src/libgit2/diff_tform.c` finds a moved submodule (a gitlink with the
  same commit) as a rename, as git's exact rename detection does, so
  `git status` after `git mv` of a submodule shows `R`.
- `src/libgit2/checkout.c` lets a checkout keep a new file already staged
  as the target has it (git's two-way merge keeps an index entry that
  matches the new tree), so `git checkout` refuses only the paths git does.
- `src/libgit2/reset.c` leaves the repository's state alone (a rebase, am
  or bisect in progress), as git's reset does; `git reset` removes the
  merge files itself.
- `include/git2/describe.h` and `src/libgit2/describe.c`: a describe can
  take a `ref_filter` that picks the references it may name a commit
  after, so `git describe` takes several `--match` and `--exclude`
  patterns and branches with `--all`, as git does, and with `--all` an
  annotated tag shows as `tags/<name>`, as git shows it.

- `src/util/zstream.c` and `src/libgit2/patch_generate.c` deflate binary
  patches at zlib's fastest level, as git does, so `git diff --binary` and
  `git format-patch` print the bytes git prints.
- `src/libgit2/apply.c` looks for a hunk near its line number when lines
  moved (that line, then one after, one before, two after, and so on), as
  git apply does, and a hunk at line 1 or without trailing context must
  match at the file's start or end. `git_apply_options` has a
  `hunk_result_cb` that says where each hunk went, for `git apply -v`.

Each change is marked "OpenCodeNX". On the Switch, the C library's missing
regcomp, pread, getuid and the like are in src/switch/posix_switch.cpp.

The Switch build compiles these files into objects with a prefix per folder
(`git2_`, `git2s_`, `xdiff_`, ...), because several share a name with one of
the app's files or another library's.
