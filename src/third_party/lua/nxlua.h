/* nxlua.h — runs Lua inside OpenCodeNX.
 *
 * Homebrew on the Switch can't start other programs, so `lua` runs in the
 * app's own process, called by the nxsh shell (src/core/nxsh_lua.cpp).
 * This header is included at the end of luaconf.h and sends what Lua would
 * ask of the operating system to the shell instead:
 *
 *  - stdin, stdout and stderr are the shell command's input and output;
 *  - files are opened through the SD card's paths (and the write checks),
 *    and so are os.remove, os.rename, os.tmpname and io.tmpfile;
 *  - os.execute and io.popen run their commands in nxsh;
 *  - os.getenv sees the shell's exported variables;
 *  - os.exit returns to the shell instead of ending the app, and so does a
 *    panic (which would call abort());
 *  - every allocation is kept on a list, so all of it is freed when the run
 *    ends, whatever happened, and a run can't take more than its share.
 *
 * The state of a run is per thread: two sessions can run Lua at the same
 * time, and a Lua script can run `lua` again through the shell.
 */
#ifndef NXLUA_H
#define NXLUA_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <locale.h>


#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

extern __thread FILE *nxlua_stdin, *nxlua_stdout, *nxlua_stderr;

void *nxlua_malloc(size_t n);
void *nxlua_realloc(void *p, size_t n);
void nxlua_free(void *p);
void nxlua_abort(void) __attribute__((__noreturn__));

FILE *nxlua_fopen(const char *name, const char *mode);
FILE *nxlua_freopen(const char *name, const char *mode, FILE *f);
int nxlua_fclose(FILE *f);
FILE *nxlua_popen(const char *cmd, const char *mode);
int nxlua_pclose(FILE *f);
FILE *nxlua_tmpfile(void);
int nxlua_tmpnam(char *buf, size_t size);   /* 0 on success */
int nxlua_system(const char *cmd);
int nxlua_remove(const char *name);
int nxlua_rename(const char *from, const char *to);
char *nxlua_getenv(const char *name);
char *nxlua_setlocale(int category, const char *locale);
void nxlua_exit(int code) __attribute__((__noreturn__));
int nxlua_stdin_is_tty(void);

struct lua_State *nxlua_newstate(void);   /* luaL_newstate, plus the shell's hook */
int nxlua_main(int argc, char **argv);      /* lua.c's main */

#ifdef __cplusplus
}
#endif

#ifndef NXLUA_GLUE   /* the glue itself uses the real functions */
#undef stdin
#undef stdout
#undef stderr
#define stdin nxlua_stdin
#define stdout nxlua_stdout
#define stderr nxlua_stderr

#define malloc nxlua_malloc
#define realloc nxlua_realloc
#define free nxlua_free
#define abort nxlua_abort

#define fopen nxlua_fopen
#define freopen nxlua_freopen
#define fclose nxlua_fclose
#define tmpfile nxlua_tmpfile
#define system nxlua_system
#define remove nxlua_remove
#define rename nxlua_rename
#define getenv nxlua_getenv
#define setlocale nxlua_setlocale
#define exit nxlua_exit

/* liolib.c: io.popen, without fflush(NULL) (every stream of the app). */
#define l_popen(L,c,m)		((void)(L), fflush(nxlua_stdout), nxlua_popen(c,m))
#define l_pclose(L,file)	((void)(L), nxlua_pclose(file))
#define l_checkmodep(m)		((m[0] == 'r' || m[0] == 'w') && m[1] == '\0')

/* loslib.c: os.tmpname, in the shell's $TMPDIR. */
#define LUA_TMPNAMBUFSIZE	1024
#define lua_tmpnam(b,e)		{ e = nxlua_tmpnam(b, LUA_TMPNAMBUFSIZE); }

/* lua.c */
#define lua_stdin_is_tty()	nxlua_stdin_is_tty()

/* What LUA_USE_POSIX would give, without _setjmp/_longjmp (newlib has
** none): reentrant dates, and pclose-style statuses (status << 8). */
#define l_gmtime(t,r)		gmtime_r(t,r)
#define l_localtime(t,r)	localtime_r(t,r)
#define l_inspectstat(stat,what)  \
   if (((stat) & 0x7f) == 0) { stat = ((stat) >> 8) & 0xff; } \
   else { stat = (stat) & 0x7f; what = "signal"; }
#endif

#endif
