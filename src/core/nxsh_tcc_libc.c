/* nxsh_tcc_libc.c: the parts of the app's own C library that programs built
   by `tcc` call directly (strings, characters, numbers, maths, sorting), and
   the helpers TinyCC's code calls for some conversions. The rest (input,
   output, files, memory, exit, time) are nxsh_tcc.cpp's own, so that they go
   through the shell. In C: C++'s overloads of strchr and sin get in the way
   of taking these functions' addresses. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

typedef struct {
    const char *name;
    void *addr;
} OcnxTccSym;

/* Helpers in the compiler's support library (libgcc). */
#if defined __aarch64__
/* 128-bit long double arithmetic */
extern void __addtf3(void), __subtf3(void), __multf3(void), __divtf3(void), __negtf2(void);
extern void __eqtf2(void), __netf2(void), __lttf2(void), __letf2(void), __gttf2(void), __getf2(void);
extern void __extendsftf2(void), __extenddftf2(void), __trunctfsf2(void), __trunctfdf2(void);
extern void __fixtfsi(void), __fixtfdi(void), __fixunstfsi(void), __fixunstfdi(void);
extern void __floatsitf(void), __floatditf(void), __floatunsitf(void), __floatunditf(void);
#elif defined __x86_64__
/* va_arg (TinyCC's lib/va_list.c) */
extern void __va_arg(void);
/* unsigned 64-bit and long double conversions, which gcc does inline */
static float u64_to_float(unsigned long long a) { return (float)a; }
static double u64_to_double(unsigned long long a) { return (double)a; }
static long double u64_to_ldouble(unsigned long long a) { return (long double)a; }
static unsigned long long float_to_u64(float a) { return (unsigned long long)a; }
static unsigned long long double_to_u64(double a) { return (unsigned long long)a; }
static unsigned long long ldouble_to_u64(long double a) { return (unsigned long long)a; }
static long long ldouble_to_i64(long double a) { return (long long)a; }
#endif

#define S(f) {#f, (void *)&f},

const OcnxTccSym ocnx_tcc_libc[] = {
    /* string.h */
    S(memcpy) S(memmove) S(memset) S(memcmp) S(memchr) S(memmem) S(strlen) S(strnlen)
    S(strcpy) S(strncpy) S(strcat) S(strncat) S(strcmp) S(strncmp) S(strcoll) S(strxfrm)
    S(strchr) S(strrchr) S(strstr) S(strspn) S(strcspn) S(strpbrk) S(strtok) S(strtok_r)
    S(strsep) S(strerror) S(strcasecmp) S(strncasecmp)
    /* ctype.h */
    S(isalnum) S(isalpha) S(isblank) S(iscntrl) S(isdigit) S(isgraph) S(islower) S(isprint)
    S(ispunct) S(isspace) S(isupper) S(isxdigit) S(isascii) S(tolower) S(toupper)
    /* stdlib.h and inttypes.h: numbers and sorting */
    S(atoi) S(atol) S(atoll) S(atof) S(strtol) S(strtoul) S(strtoll) S(strtoull) S(strtod)
    S(strtof) S(strtoimax) S(strtoumax) S(abs) S(labs) S(llabs) S(div) S(ldiv) S(lldiv)
    S(rand) S(srand) S(qsort) S(bsearch)
    /* stdio.h: into strings */
    S(sprintf) S(snprintf) S(vsprintf) S(vsnprintf) S(sscanf) S(vsscanf)
    /* stdio.h: positions and states of a stream */
    S(fseek) S(ftell) S(rewind) S(feof) S(ferror) S(clearerr) S(setvbuf)
    /* math.h */
    S(acos) S(asin) S(atan) S(cos) S(sin) S(tan) S(cosh) S(sinh) S(tanh) S(acosh) S(asinh)
    S(atanh) S(exp) S(exp2) S(expm1) S(log) S(log10) S(log2) S(log1p) S(logb) S(sqrt) S(cbrt)
    S(ceil) S(floor) S(fabs) S(round) S(trunc) S(rint) S(nearbyint) S(erf) S(erfc) S(tgamma)
    S(lgamma) S(atan2) S(pow) S(fmod) S(hypot) S(fmin) S(fmax) S(fdim) S(remainder)
    S(copysign) S(nextafter) S(fma) S(frexp) S(ldexp) S(scalbn) S(modf) S(remquo) S(ilogb)
    S(lround) S(llround) S(lrint) S(llrint) S(nan)
    S(acosf) S(asinf) S(atanf) S(cosf) S(sinf) S(tanf) S(coshf) S(sinhf) S(tanhf) S(acoshf)
    S(asinhf) S(atanhf) S(expf) S(exp2f) S(expm1f) S(logf) S(log10f) S(log2f) S(log1pf)
    S(logbf) S(sqrtf) S(cbrtf) S(ceilf) S(floorf) S(fabsf) S(roundf) S(truncf) S(rintf)
    S(nearbyintf) S(erff) S(erfcf) S(tgammaf) S(lgammaf) S(atan2f) S(powf) S(fmodf) S(hypotf)
    S(fminf) S(fmaxf) S(fdimf) S(remainderf) S(copysignf) S(nextafterf) S(fmaf) S(frexpf)
    S(ldexpf) S(scalbnf) S(modff) S(remquof) S(ilogbf) S(lroundf) S(llroundf) S(lrintf)
    S(llrintf) S(nanf)
#if defined __aarch64__
    S(__addtf3) S(__subtf3) S(__multf3) S(__divtf3) S(__negtf2) S(__eqtf2) S(__netf2)
    S(__lttf2) S(__letf2) S(__gttf2) S(__getf2) S(__extendsftf2) S(__extenddftf2)
    S(__trunctfsf2) S(__trunctfdf2) S(__fixtfsi) S(__fixtfdi) S(__fixunstfsi) S(__fixunstfdi)
    S(__floatsitf) S(__floatditf) S(__floatunsitf) S(__floatunditf)
#elif defined __x86_64__
    {"__floatundisf", (void *)&u64_to_float}, {"__floatundidf", (void *)&u64_to_double},
    {"__floatundixf", (void *)&u64_to_ldouble}, {"__fixunssfdi", (void *)&float_to_u64},
    {"__fixunsdfdi", (void *)&double_to_u64}, {"__fixunsxfdi", (void *)&ldouble_to_u64},
    {"__fixxfdi", (void *)&ldouble_to_i64}, S(__va_arg)
#endif
    {NULL, NULL},
};
