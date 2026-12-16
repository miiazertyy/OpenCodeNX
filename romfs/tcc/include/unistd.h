/* unistd.h: OpenCodeNX's C library for tcc (src/core/nxsh_tcc.cpp). File
   descriptors 0, 1 and 2 are the command's stdin, stdout and stderr. */
#ifndef _UNISTD_H
#define _UNISTD_H
#include <sys/types.h>
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#define F_OK 0
#define X_OK 1
#define W_OK 2
#define R_OK 4
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
int isatty(int fd);
int access(const char *name, int mode);
int unlink(const char *name);
int rmdir(const char *name);
char *getcwd(char *buf, size_t size);
unsigned sleep(unsigned seconds);
int usleep(useconds_t usec);
pid_t getpid(void);
#endif
