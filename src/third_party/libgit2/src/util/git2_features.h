/*
 * OpenCodeNX: libgit2's features, written by hand in place of the header its
 * CMake writes from git2_features.h.in. The same for the host (Linux, glibc)
 * and the Switch (newlib on libnx) except where marked.
 */
#ifndef INCLUDE_features_h__
#define INCLUDE_features_h__

#define GIT_THREADS 1

#if defined(__LP64__) || defined(_LP64) || defined(__aarch64__) || defined(__x86_64__)
# define GIT_ARCH_64 1
#else
# define GIT_ARCH_32 1
#endif

#define GIT_USE_NSEC 1
#define GIT_USE_STAT_MTIM 1

#define GIT_REGEX_REGCOMP

#ifdef __SWITCH__
/* newlib on libnx: no mmap (packs are read into memory), no futimens, no
 * getentropy, and qsort_r is left to libgit2's own sort. */
# define NO_MMAP 1
#else
# define GIT_USE_FUTIMENS 1
# define GIT_QSORT_GNU
# define GIT_RAND_GETENTROPY 1
#endif

/* SSH on libssh2 (src/third_party/libssh2). */
#define GIT_SSH 1
#define GIT_SSH_LIBSSH2 1
#define GIT_SSH_LIBSSH2_MEMORY_CREDENTIALS 1

/* HTTPS on Mbed TLS (src/third_party/mbedtls), HTTP parsed by llhttp
 * (deps/llhttp). */
#define GIT_HTTPS 1
#define GIT_MBEDTLS 1
#define GIT_HTTPPARSER_BUILTIN 1

/* SHA-1 with collision detection, as git does; SHA-256 on Mbed TLS. */
#define GIT_SHA1_COLLISIONDETECT 1
#define GIT_SHA256_MBEDTLS 1

#define GIT_COMPRESSION_ZLIB 1

#define GIT_IO_POLL 1

#endif
