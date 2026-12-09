/* OpenCodeNX's libssh2 configuration, in place of the one libssh2's CMake or
 * configure script writes: the headers and functions the host (glibc, macOS)
 * and the Switch (newlib with libnx's sockets) have, Mbed TLS for the crypto
 * (src/third_party/mbedtls) and zlib for compression. */
#ifndef OC_LIBSSH2_CONFIG_H
#define OC_LIBSSH2_CONFIG_H

#define HAVE_UNISTD_H
#define HAVE_INTTYPES_H
#define HAVE_SYS_SELECT_H
#define HAVE_SYS_SOCKET_H
#define HAVE_SYS_IOCTL_H
#define HAVE_SYS_TIME_H
#define HAVE_ARPA_INET_H
#define HAVE_NETINET_IN_H
#define HAVE_GETTIMEOFDAY
#define HAVE_STRTOLL
#define HAVE_SNPRINTF
#define HAVE_POLL
#define HAVE_SELECT
#define HAVE_O_NONBLOCK

/* The Switch has no sys/uio.h (its sys/socket.h brings struct iovec) and no
 * Unix sockets (so no ssh-agent). */
#ifndef __SWITCH__
#define HAVE_SYS_UIO_H
#define HAVE_SYS_UN_H
#endif

#define LIBSSH2_MBEDTLS
#define LIBSSH2_HAVE_ZLIB

#endif
