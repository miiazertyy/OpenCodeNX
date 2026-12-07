/* nxawk.h — runs the One True AWK inside OpenCodeNX.
 *
 * Homebrew on the Switch can't start other programs, so awk runs in the
 * app's own process, called by the nxsh shell (src/core/nxsh_awk.cpp).
 * This header is included at the end of awk.h and sends what awk would ask
 * of the operating system to the shell instead:
 *
 *  - stdin, stdout and stderr are the shell command's input and output;
 *  - files are opened through the SD card's paths (and the write checks);
 *  - "cmd" | getline, print | "cmd" and system() run in nxsh;
 *  - exit() returns to the shell instead of ending the app;
 *  - every allocation is kept on a list, so all of it is freed when the
 *    run ends, even after an error.
 *
 * nxawk_reset() puts every global variable back as it was at start-up, so
 * the next run begins clean.
 */
#ifndef NXAWK_H
#define NXAWK_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

extern FILE *nxawk_stdin, *nxawk_stdout, *nxawk_stderr;
extern char **nxawk_environ;
extern unsigned nxawk_generation;   /* changes with every run */

void *nxawk_malloc(size_t n);
void *nxawk_calloc(size_t n, size_t size);
void *nxawk_realloc(void *p, size_t n);
void nxawk_free(void *p);
char *nxawk_strdup(const char *s);

FILE *nxawk_fopen(const char *name, const char *mode);
int nxawk_fclose(FILE *f);
FILE *nxawk_popen(const char *cmd, const char *mode);
int nxawk_pclose(FILE *f);
int nxawk_system(const char *cmd);
void nxawk_exit(int code) __attribute__((__noreturn__));
int nxawk_stack_low(void);   /* true when the C stack is nearly used up */

int nxawk_main(int argc, char *argv[]);
void nxawk_reset(void);

#ifdef __cplusplus
}
#endif

#ifndef NXAWK_GLUE   /* the glue itself uses the real functions */
#undef stdin
#undef stdout
#undef stderr
#define stdin nxawk_stdin
#define stdout nxawk_stdout
#define stderr nxawk_stderr

#define malloc nxawk_malloc
#define calloc nxawk_calloc
#define realloc nxawk_realloc
#define free nxawk_free
#define strdup nxawk_strdup

#define fopen nxawk_fopen
#define fclose nxawk_fclose
#define popen nxawk_popen
#define pclose nxawk_pclose
#define system nxawk_system
#define exit nxawk_exit
#define printf(...) fprintf(stdout, __VA_ARGS__)
#endif

/* A function-level static buffer that must start again with every run:
 *   static char *buf = NULL; static int bufsz = 500;
 *   NXAWK_FRESH(buf = NULL; bufsz = 500;)
 */
#define NXAWK_FRESH(reset) \
	do { static unsigned nx_gen_; if (nx_gen_ != nxawk_generation) { nx_gen_ = nxawk_generation; reset } } while (0)

#endif
