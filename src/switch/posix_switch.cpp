// posix_switch.cpp — POSIX functions the Switch's C library (newlib on
// libnx) declares but doesn't have, for the libraries that use them
// (libgit2): regcomp and friends on nxsh's regex engine (glibc's syntax and
// messages, as on a computer), pread and pwrite, and the user and process
// ids of a system that has one user and one process.
#include <errno.h>
#include <pwd.h>
#include <regex.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#include <cstdio>
#include <mutex>
#include <new>
#include <string>
#include <vector>

#include "core/nxsh_regex.hpp"

using oc::nxsh::Regex;

namespace {

// glibc's messages, by this regex.h's codes.
const char* const kMessages[] = {
    "Success",                                   // 0
    "No match",                                  // REG_NOMATCH
    "Invalid regular expression",                // REG_BADPAT
    "Invalid collation character",               // REG_ECOLLATE
    "Invalid character class name",              // REG_ECTYPE
    "Trailing backslash",                        // REG_EESCAPE
    "Invalid back reference",                    // REG_ESUBREG
    "Unmatched [, [^, [:, [., or [=",            // REG_EBRACK
    "Unmatched ( or \\(",                        // REG_EPAREN
    "Unmatched \\{",                             // REG_EBRACE
    "Invalid content of \\{\\}",                 // REG_BADBR
    "Invalid range end",                         // REG_ERANGE
    "Memory exhausted",                          // REG_ESPACE
    "Invalid preceding regular expression",      // REG_BADRPT
    "Premature end of regular expression",       // REG_EMPTY
    "Regular expression too big",                // REG_ASSERT
};

int code_of(const std::string& msg) {
    for (int i = 2; i < (int)(sizeof kMessages / sizeof kMessages[0]); i++)
        if (msg == kMessages[i]) return i;
    if (msg == "Unmatched ) or \\)") return REG_EPAREN;
    return REG_BADPAT;
}

std::mutex g_pio;

}   // namespace

extern "C" {

int regcomp(regex_t* preg, const char* pattern, int cflags) {
    Regex* re = new (std::nothrow) Regex();
    if (!re) return REG_ESPACE;
    int f = 0;
    if (cflags & REG_EXTENDED) f |= Regex::kExtended;
    if (cflags & REG_ICASE) f |= Regex::kIcase;
    if (cflags & REG_NEWLINE) f |= Regex::kNewline;
    std::string err;
    if (!re->compile(pattern, f, err)) {
        delete re;
        return code_of(err);
    }
    preg->re_magic = 0x6f63;   // "oc"
    preg->re_nsub = re->groups();
    preg->re_endp = nullptr;
    preg->re_g = reinterpret_cast<struct re_guts*>(re);
    return 0;
}

int regexec(const regex_t* preg, const char* string, size_t nmatch, regmatch_t pmatch[], int eflags) {
    if (!preg || preg->re_magic != 0x6f63 || !preg->re_g) return REG_BADPAT;
    const Regex* re = reinterpret_cast<const Regex*>(preg->re_g);
    size_t from = 0, len;
    if ((eflags & REG_STARTEND) && pmatch) {
        from = (size_t)pmatch[0].rm_so;
        len = (size_t)pmatch[0].rm_eo;
    } else {
        len = strlen(string);
    }
    std::vector<long> m;
    if (!re->search(string, len, from, (nmatch && pmatch) ? &m : nullptr)) return REG_NOMATCH;
    for (size_t i = 0; i < nmatch && pmatch; i++) {
        bool have = 2 * i + 1 < m.size();
        pmatch[i].rm_so = have ? m[2 * i] : -1;
        pmatch[i].rm_eo = have ? m[2 * i + 1] : -1;
    }
    return 0;
}

size_t regerror(int errcode, const regex_t*, char* errbuf, size_t errbuf_size) {
    const char* msg = errcode >= 0 && errcode < (int)(sizeof kMessages / sizeof kMessages[0])
                          ? kMessages[errcode]
                          : "Unknown error";
    size_t need = strlen(msg) + 1;
    if (errbuf && errbuf_size) snprintf(errbuf, errbuf_size, "%s", msg);
    return need;
}

void regfree(regex_t* preg) {
    if (!preg || preg->re_magic != 0x6f63) return;
    delete reinterpret_cast<Regex*>(preg->re_g);
    preg->re_g = nullptr;
    preg->re_magic = 0;
}

// The file position is shared, so these keep each other out (libgit2 reads
// pack files with pread from several threads).
ssize_t pread(int fd, void* buf, size_t n, off_t offset) {
    std::lock_guard<std::mutex> l(g_pio);
    off_t was = lseek(fd, 0, SEEK_CUR);
    if (was < 0 || lseek(fd, offset, SEEK_SET) < 0) return -1;
    ssize_t r = read(fd, buf, n);
    int e = errno;
    lseek(fd, was, SEEK_SET);
    errno = e;
    return r;
}

ssize_t pwrite(int fd, const void* buf, size_t n, off_t offset) {
    std::lock_guard<std::mutex> l(g_pio);
    off_t was = lseek(fd, 0, SEEK_CUR);
    if (was < 0 || lseek(fd, offset, SEEK_SET) < 0) return -1;
    ssize_t r = write(fd, buf, n);
    int e = errno;
    lseek(fd, was, SEEK_SET);
    errno = e;
    return r;
}

uid_t getuid(void) { return 0; }
uid_t geteuid(void) { return 0; }
gid_t getgid(void) { return 0; }
gid_t getegid(void) { return 0; }
pid_t getppid(void) { return 0; }
pid_t getpgid(pid_t) { return getpid(); }
pid_t getsid(pid_t) { return getpid(); }

long sysconf(int name) {
    switch (name) {
    case _SC_PAGESIZE: return 4096;
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF: return 3;   // the cores an application gets
    default: errno = EINVAL; return -1;
    }
}

// No user database: no entry.
int getpwuid_r(uid_t, struct passwd*, char*, size_t, struct passwd** result) {
    *result = nullptr;
    return 0;
}

}   // extern "C"
