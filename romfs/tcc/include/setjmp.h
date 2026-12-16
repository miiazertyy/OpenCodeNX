/* setjmp.h: OpenCodeNX's C library for tcc (src/core/nxsh_tcc.cpp). */
#ifndef _SETJMP_H
#define _SETJMP_H
typedef struct { long long __regs[40]; } __attribute__((aligned(16))) jmp_buf[1];
int setjmp(jmp_buf env);
void longjmp(jmp_buf env, int val) __attribute__((noreturn));
#endif
