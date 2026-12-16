/* ocnx_tcc.h: what TinyCC calls back into OpenCodeNX for, defined in
   src/core/nxsh_tcc.cpp. TinyCC runs inside the app, so what would end the
   process or print to its own stdout goes to the `tcc` command that called
   it, and the memory programs run in comes from the app (the Switch maps it
   with its JIT system calls). OpenCodeNX */
#ifndef OCNX_TCC_H
#define OCNX_TCC_H

void ocnx_tcc_exit(int code) __attribute__((noreturn));
int ocnx_tcc_printf(const char *fmt, ...);

int ocnx_tcc_open(const char *name, int flags, ...);
FILE *ocnx_tcc_fopen(const char *name, const char *mode);
int ocnx_tcc_unlink(const char *name);
char *ocnx_tcc_realpath(const char *name); /* malloc()ed, the shell's full name */

#undef exit
#define exit(n) ocnx_tcc_exit(n)
#define printf ocnx_tcc_printf
/* File names are nxsh's (relative to its folder, on the SD card): these find
   the files and ask before writing, as the shell does. "-" opens stdin. */
#define open(...) ocnx_tcc_open(__VA_ARGS__)
#define fopen(n, m) ocnx_tcc_fopen(n, m)
#define unlink(n) ocnx_tcc_unlink(n)

#ifdef __SWITCH__
/* Without relying on 128-bit strtold() and ldexpl() in the console's C
   library, long double constants are read at double precision there, as
   TinyCC does on Windows. */
# undef strtold
# undef ldexpl
# define strtold(s, e) ((long double)strtod(s, e))
# define ldexpl(x, n) ((long double)ldexp((double)(x), n))
#endif

/* Run memory. ocnx_runmem_alloc gets `size` bytes for a program and says
   how TinyCC lays it out: code at *mem, data at *mem + the return value
   (0, or `size` when the code's pages are mapped twice: executable at *mem
   and writable at *mem + size, where the data also lives), and every write
   while loading goes `*write_diff` bytes past where the byte ends up.
   ocnx_runmem_protect hears the permissions each part wants (0 rx, 1 ro,
   2 rw), ocnx_runmem_ready makes it runnable once loaded, ocnx_runmem_free
   gives it back. -1 (and a message from ocnx_runmem_error) on failure. */
int ocnx_runmem_alloc(unsigned size, void **mem, long *write_diff, void **handle);
int ocnx_runmem_protect(void *handle, void *addr, unsigned long length, int mode);
int ocnx_runmem_ready(void *handle);
void ocnx_runmem_free(void *handle);
const char *ocnx_runmem_error(void);

#endif
