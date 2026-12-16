/* config.h: TinyCC's build configuration inside OpenCodeNX (no configure
   script runs). TinyCC compiles into memory only, for nxsh's `tcc` command
   (src/core/nxsh_tcc.cpp), which gives it the run memory, the headers and the
   C library. OpenCodeNX */
#define TCC_VERSION "0.9.28rc"
#define CONFIG_TCC_STATIC 1        /* no dlopen: every symbol comes from tcc_add_symbol */
#define CONFIG_TCC_BACKTRACE 0
#define CONFIG_TCC_BCHECK 0
#define CONFIG_TCC_SEMLOCK 0       /* nxsh_tcc.cpp compiles one program at a time */
#define CONFIG_TCC_PREDEFS 0       /* tccdefs.h is read from the include folder */
#define CONFIG_RUNMEM_RO 2         /* code, read-only data and data on pages of their own */
#define CONFIG_TCCDIR "/tcc"       /* unused: nxsh_tcc.cpp sets every path */
#define CONFIG_TCC_SYSINCLUDEPATHS ""
#define CONFIG_TCC_LIBPATHS ""
#define CONFIG_TCC_CRTPREFIX ""
#define TCC_LIBTCC1 ""
#define OCNX_TCC 1                 /* the hooks in ocnx_tcc.h */
#ifdef __SWITCH__
# define PAGESIZE 4096
#endif
