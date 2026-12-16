/* ocnx_driver.h: the `tcc` command line for OpenCodeNX (ocnx_driver.c).
   OpenCodeNX */
#ifndef OCNX_DRIVER_H
#define OCNX_DRIVER_H

#include <stdio.h>
#include "libtcc.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct OcnxTccHost {
    void *opaque;
    /* where tcc's messages go ("file.c:3: error: ...") */
    void (*error)(void *opaque, const char *msg);
    /* the C library, with tcc_add_symbol(), just before a program runs */
    void (*add_symbols)(void *opaque, TCCState *s);
    /* relocates and runs the program; its exit status */
    int (*run)(void *opaque, TCCState *s, int argc, char **argv);
    FILE *out;               /* -E, -v and -h print here */
    const char *lib_dir;     /* tcc's own folder (shown by -vv) */
    const char *include_dir; /* its headers */
    const char *const *defines; /* name, value, name, value, ..., NULL */
} OcnxTccHost;

int ocnx_tcc_main(int argc, char **argv, const OcnxTccHost *host);
int ocnx_tcc_error_count(TCCState *s);

#ifdef __cplusplus
}
#endif

#endif
