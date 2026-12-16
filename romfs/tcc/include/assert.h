/* assert.h: OpenCodeNX's C library for tcc (src/core/nxsh_tcc.cpp). A
   failed assertion prints as glibc's does and ends the program with 134. */
#undef assert
#ifdef NDEBUG
# define assert(e) ((void)0)
#else
void __ocnx_assert_fail(const char *expr, const char *file, int line, const char *func) __attribute__((noreturn));
# define assert(e) ((e) ? (void)0 : __ocnx_assert_fail(#e, __FILE__, __LINE__, __func__))
#endif
#if __STDC_VERSION__ >= 201112L && !defined static_assert
# define static_assert _Static_assert
#endif
