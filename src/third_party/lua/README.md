# Lua 5.4.9

The files here are Lua 5.4.9 from https://www.lua.org/ftp/lua-5.4.9.tar.gz
(SHA-256 2335b6c582a52654f94612bf10d2f4672805d05329aa6568b1d8cd9e5c6fb8e6),
under the MIT License (see `LICENSE`). `luac.c` is left out.

nxsh runs them as its `lua` command, inside the app (see
`src/core/nxsh_lua.cpp`). The changes:

* `luaconf.h` includes `nxlua.h` in its local configuration space. That
  header sends what Lua asks of the operating system (stdin and stdout,
  files, `system`, `popen`, `getenv`, `exit`, `abort`, the allocator) to
  the shell, and sets what the Switch's C library needs.
* `lua.c`: `main` is `nxlua_main`, it makes its state with
  `nxlua_newstate`, it sets no C signal handlers (the shell's hook stops a
  script with the same "interrupted!" error), and `progname` is per thread.
