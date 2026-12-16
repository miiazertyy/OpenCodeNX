/* ocnx_driver.c: the `tcc` command line inside OpenCodeNX, after tcc.c's
   main(). It is included at the end of libtcc.c (one compile unit), and nxsh
   (src/core/nxsh_tcc.cpp) calls ocnx_tcc_main(). Programs run in memory
   (-run); -c writes object files that -run takes later, and -E
   preprocesses. Executables and libraries are left out: the console runs
   only .nro files. OpenCodeNX */

#include "ocnx_driver.h"

static const char ocnx_help[] =
    "Tiny C Compiler " TCC_VERSION " - Copyright (C) 2001-2006 Fabrice Bellard\n"
    "Usage: tcc [options...] -run infile (or --) [arguments...]\n"
    "       tcc [options...] -c infile(s)... [-o outfile.o]\n"
    "       tcc [options...] -E infile(s)... [-o outfile]\n"
    "General options:\n"
    "  -c           compile only - generate an object file\n"
    "  -o outfile   set output filename\n"
    "  -run         run compiled source\n"
    "  -std=c99     conform to the ISO 1999 C standard (default)\n"
    "  -std=c11     conform to the ISO 2011 C standard\n"
    "  -fflag       set or reset (with 'no-' prefix) 'flag' (see tcc -hh)\n"
    "  -Wwarning    set or reset (with 'no-' prefix) 'warning' (see tcc -hh)\n"
    "  -w           disable all warnings\n"
    "  -v --version show version\n"
    "  -vv          show search paths or loaded files\n"
    "  -h -hh       show this, show more help\n"
    "  -            use stdin pipe as infile\n"
    "  @listfile    read arguments from listfile\n"
    "Preprocessor options:\n"
    "  -Idir        add include path 'dir'\n"
    "  -Dsym[=val]  define 'sym' with value 'val'\n"
    "  -Usym        undefine 'sym'\n"
    "  -E           preprocess only\n"
    "  -P           no #line directives with -E\n"
    "Linker options:\n"
    "  -lm -lc      the C library and its maths are always there\n"
    "Debugger options:\n"
    "  -g           generate debug info (in object files)\n"
    "The C library (nxsh_tcc.cpp) prints to the shell, opens files on the\n"
    "SD card, and runs commands with system().\n";

static const char ocnx_help2[] =
    "Tiny C Compiler " TCC_VERSION " - More Options\n"
    "Special options:\n"
    "  -P -P1                        with -E: no/alternative #line output\n"
    "  -dD -dM                       with -E: output #define directives\n"
    "  -pthread                      same as -D_REENTRANT\n"
    "  -x[c|a|b|n]                   specify type of the next infile (C,ASM,BIN,NONE)\n"
    "  -fdollars-in-identifiers      allow '$' in C symbols\n"
    "  -funsigned-char               default char is unsigned\n"
    "  -fms-extensions               allow anonymous struct in struct\n"
    "  -fno-common                   do not use common symbols\n"
    "  -fno-asynchronous-unwind-tables  no unwind tables\n"
    "-W[no-]... warnings:\n"
    "  all                           turn on some (*) warnings\n"
    "  error[=warning]               stop after warning (any or specified)\n"
    "  write-strings                 strings are const\n"
    "  unsupported                   warn about ignored options, pragmas, etc.\n"
    "  implicit-function-declaration warn for missing prototype (*)\n"
    "  discarded-qualifiers          warn when const is dropped (*)\n";

static const char *ocnx_machine(void)
{
#if defined TCC_TARGET_ARM64
    return "AArch64";
#else
    return "x86_64";
#endif
}

/* "dir/name.c" -> "name.o", in the current folder, as tcc does */
static char *ocnx_default_outfile(const char *first_file)
{
    char buf[1024], *ext;
    const char *name = first_file ? tcc_basename(first_file) : "a";
    if (strcmp(first_file ? first_file : "", "-") == 0)
        name = "a";
    pstrcpy(buf, sizeof(buf) - 3, name);
    ext = tcc_fileextension(buf);
    strcpy(ext, ".o");
    return tcc_strdup(buf);
}

/* -lm, -lc and the like: their functions are always there */
static int ocnx_builtin_library(const char *name)
{
    static const char *const libs[] = { "c", "m", "pthread", "dl", "rt", "tcc1", NULL };
    const char *const *p;
    for (p = libs; *p; p++)
        if (!strcmp(name, *p))
            return 1;
    return 0;
}

LIBTCCAPI int ocnx_tcc_main(int argc, char **argv, const OcnxTccHost *h)
{
    TCCState *s, *s1;
    int ret, opt, n = 0, done, i;
    const char *first_file;
    int argc0 = argc;
    char **argv0 = argv;
    FILE *ppfp = NULL;

redo:
    argc = argc0, argv = argv0;
    s = s1 = tcc_new();
    if (!s)
        return 1;
    tcc_set_error_func(s, h->opaque, h->error);
    tcc_set_lib_path(s, h->lib_dir);
    opt = tcc_parse_args(s, &argc, &argv);

    if (n == 0) {
        ret = 0;
        if (opt == OPT_HELP) {
            fputs(ocnx_help, h->out);
            if (s->verbose)
                fputs(ocnx_help2, h->out);
        } else if (opt == OPT_HELP2) {
            fputs(ocnx_help2, h->out);
        } else if (opt == OPT_M32 || opt == OPT_M64 || opt == OPT_AR
#ifdef OPT_IMPDEF
                   || opt == OPT_IMPDEF
#endif
                   ) {
            tcc_error_noabort("only the console's own target is here (no -m32, -m64 or -ar)");
            opt = -1;
        } else if (s->verbose) {
            fprintf(h->out, "tcc version %s (%s, OpenCodeNX)\n", TCC_VERSION, ocnx_machine());
        }
        if (opt == OPT_PRINT_DIRS) {
            fprintf(h->out, "install: %s\n", h->lib_dir);
            fprintf(h->out, "include:\n  %s\n", h->include_dir);
            fprintf(h->out, "libraries:\n  (built in: the C library and its maths)\n");
        }
        if (opt) {
            if (opt < 0)
                ret = 1;
            tcc_delete(s);
            return ret;
        }
        if (s->nb_files == 0) {
            tcc_error_noabort("no input files");
        } else if (s->output_type == TCC_OUTPUT_PREPROCESS) {
            if (s->outfile && 0 != strcmp("-", s->outfile)) {
                ppfp = tcc_fopen(s->outfile, "wb");
                if (!ppfp)
                    tcc_error_noabort("could not write '%s'", s->outfile);
            }
        } else if (s->output_type == TCC_OUTPUT_OBJ && !s->option_r) {
            if (s->nb_libraries)
                tcc_error_noabort("cannot specify libraries with -c");
            else if (s->nb_files > 1 && s->outfile)
                tcc_error_noabort("cannot specify output file with -c many files");
        } else if (s->output_type != TCC_OUTPUT_MEMORY && s->output_type != TCC_OUTPUT_OBJ) {
            tcc_error_noabort("the console runs C programs in memory: use -run (or -c for an object file)");
        }
        if (s->nb_errors) {
            tcc_delete(s);
            if (ppfp)
                fclose(ppfp);
            return 1;
        }
    }

    tcc_add_sysinclude_path(s, h->include_dir);
    for (i = 0; h->defines && h->defines[i]; i += 2)
        tcc_define_symbol(s, h->defines[i], h->defines[i + 1]);
    tcc_undefine_symbol(s, "__linux__");
    tcc_undefine_symbol(s, "__linux");
    tcc_undefine_symbol(s, "__gnu_linux__");
    ret = tcc_set_output_type(s, s->output_type);
    s->ppfp = ppfp ? ppfp : h->out;

    /* compile or add each file or library */
    first_file = NULL;
    while (0 == ret) {
        struct filespec *f = s->files[n];
        s->filetype = f->type;
        if (f->type & AFF_TYPE_LIB) {
            if (!ocnx_builtin_library(f->name))
                ret = tcc_add_library(s, f->name);
        } else {
            if (1 == s->verbose)
                fprintf(h->out, "-> %s\n", f->name);
            if (!first_file)
                first_file = f->name;
            ret = tcc_add_file(s, f->name);
        }
        if (++n == s->nb_files)
            break;
        if (s->output_type == TCC_OUTPUT_OBJ && !s->option_r)
            break;
    }

    if (s->output_type == TCC_OUTPUT_PREPROCESS) {
        ;
    } else if (0 == ret) {
        if (s->output_type == TCC_OUTPUT_MEMORY) {
            s->nostdlib = 1; /* the C library is added by the host */
            h->add_symbols(h->opaque, s);
            ret = h->run(h->opaque, s, argc, argv);
        } else {
            if (!s->outfile)
                s->outfile = ocnx_default_outfile(first_file);
            ret = tcc_output_file(s, s->outfile);
        }
    }

    done = 1;
    if (ret) {
        if (s->nb_errors)
            ret = 1;
        /* else keep the program's exit status */
    } else if (n < s->nb_files) {
        done = 0; /* compile more files with -c */
    }
    tcc_delete(s);
    if (!done)
        goto redo;
    if (ppfp)
        fclose(ppfp);
    return ret;
}

LIBTCCAPI int ocnx_tcc_error_count(TCCState *s)
{
    return s->nb_errors;
}
