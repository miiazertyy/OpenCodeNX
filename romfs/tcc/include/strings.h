/* strings.h: OpenCodeNX's C library for tcc (src/core/nxsh_tcc.cpp). */
#ifndef _STRINGS_H
#define _STRINGS_H
#include <stddef.h>
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);
#endif
