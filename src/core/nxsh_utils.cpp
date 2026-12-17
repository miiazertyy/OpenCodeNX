// nxsh_utils.cpp — more of the usual commands (Phase 6.1b): awk and the
// text, file and system utilities scripts expect.
#include <algorithm>
#include <cstring>
#include <map>
#include <string>

#include "nxsh.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

int c_awk(Cmd& c);   // nxsh_awk.cpp
int c_lua(Cmd& c);   // nxsh_lua.cpp
int c_tcc(Cmd& c);   // nxsh_tcc.cpp
int c_js(Cmd& c);    // nxsh_js.cpp
void text_builtins(std::map<std::string, Builtin>& m);   // nxsh_text.cpp
void text_help(std::map<std::string, std::string>& h);
void sys_builtins(std::map<std::string, Builtin>& m);    // nxsh_sys.cpp
void sys_help(std::map<std::string, std::string>& h);
void file_builtins(std::map<std::string, Builtin>& m);   // nxsh_files.cpp
void file_help(std::map<std::string, std::string>& h);
void compress_builtins(std::map<std::string, Builtin>& m);   // nxsh_compress.cpp
void compress_help(std::map<std::string, std::string>& h);
void archive_builtins(std::map<std::string, Builtin>& m);    // nxsh_tar.cpp, nxsh_zip.cpp
void archive_help(std::map<std::string, std::string>& h);
void ssh_builtins(std::map<std::string, Builtin>& m);      // nxsh_ssh.cpp, nxsh_sftp.cpp, nxsh_sshkey.cpp
void ssh_help(std::map<std::string, std::string>& h);
void git_builtins(std::map<std::string, Builtin>& m);      // nxsh_git.cpp
void git_help(std::map<std::string, std::string>& h);
int c_patch(Cmd& c);                                          // nxsh_patch.cpp
int c_bc(Cmd& c);                                             // nxsh_bc.cpp
int c_dc(Cmd& c);                                             // nxsh_bc.cpp
int c_nc(Cmd& c);                                             // nxsh_net.cpp
int c_serve(Cmd& c);                                          // nxsh_serve.cpp
int c_ftpd(Cmd& c);                                           // nxsh_ftpd.cpp
int c_ping(Cmd& c);                                           // nxsh_ping.cpp
int c_tcping(Cmd& c);                                         // nxsh_ping.cpp
int c_watch(Cmd& c);                                          // nxsh_ping.cpp
int c_sed(Cmd& c);                                            // nxsh_sed.cpp
int c_grep(Cmd& c);                                           // nxsh_grep.cpp
int c_wasi(Cmd& c);                                           // nxsh_wasi.cpp
int c_python(Cmd& c);                                         // nxsh_python.cpp
int c_pip(Cmd& c);                                            // nxsh_pip.cpp
int c_runner(Cmd& c);                                         // nxsh_runner.cpp

#ifdef OCNX_AGENTD
// The headless agent (chat while the app is closed) has the shell's language
// and its file and text commands; these live in the app.
static int c_in_app(Cmd& c) {
    return c.fail("runs in the OpenCodeNX app: open it on the console (this chat runs in its sysmodule while the app is closed)", 127);
}

void util_builtins(std::map<std::string, Builtin>& m) {
    m["awk"] = c_awk;
    m["nawk"] = c_awk;
    m["gawk"] = c_awk;
    m["mawk"] = c_awk;
    text_builtins(m);
    sys_builtins(m);
    file_builtins(m);
    m["patch"] = c_patch;
    m["bc"] = c_bc;
    m["dc"] = c_dc;
    m["sed"] = c_sed;
    m["grep"] = c_grep;
    m["egrep"] = c_grep;
    m["fgrep"] = c_grep;
    for (const char* n : {"lua", "lua5.4", "tcc", "node", "qjs", "git", "ssh", "scp", "sftp", "ssh-keygen", "ssh-agent",
                          "ssh-add", "sshpass", "nc", "netcat", "serve", "ftpd", "ping", "ping4", "ping6", "tcping",
                          "watch", "wasi", "python3", "python", "pip", "pip3", "runner", "tar", "zip", "unzip",
                          "gzip", "gunzip", "zcat", "xz", "unxz", "xzcat", "bzip2", "bunzip2", "bzcat", "zstd",
                          "unzstd", "zstdcat", "brotli", "wget"})
        m[n] = c_in_app;
}

void util_help(std::map<std::string, std::string>& h) {
    h["awk"] = "awk [-F FS] [-v VAR=VAL] [-f FILE | 'PROG'] [FILE...]   the One True AWK";
    text_help(h);
    sys_help(h);
    file_help(h);
    h["bc"] = "bc [-l] [-q] [-s] [-w] [FILE...]   arbitrary precision calculator (scale, ibase, obase, functions, -l math library)";
    h["dc"] = "dc [-e EXPR] [-f FILE] [FILE...]   reverse-Polish calculator (registers, macros, arrays; GNU dc)";
    h["patch"] = "patch [-p N] [-R] [-N] [-i FILE] [--dry-run] [-b] [-o OUT] [-r REJ] [-F N] [-l] [FILE [PATCH]]   apply a diff (unified, context, normal, git)";
}
#else
void util_builtins(std::map<std::string, Builtin>& m) {
    m["awk"] = c_awk;
    m["nawk"] = c_awk;
    m["gawk"] = c_awk;
    m["mawk"] = c_awk;
    m["lua"] = c_lua;
    m["lua5.4"] = c_lua;
    m["tcc"] = c_tcc;
    m["node"] = c_js;
    m["qjs"] = c_js;
    text_builtins(m);
    sys_builtins(m);
    file_builtins(m);
    compress_builtins(m);
    archive_builtins(m);
    ssh_builtins(m);
    git_builtins(m);
    m["patch"] = c_patch;
    m["bc"] = c_bc;
    m["dc"] = c_dc;
    m["nc"] = c_nc;
    m["netcat"] = c_nc;
    m["serve"] = c_serve;
    m["ftpd"] = c_ftpd;
    m["ping"] = c_ping;
    m["ping4"] = c_ping;
    m["ping6"] = c_ping;
    m["tcping"] = c_tcping;
    m["watch"] = c_watch;
    m["sed"] = c_sed;
    m["grep"] = c_grep;
    m["egrep"] = c_grep;
    m["fgrep"] = c_grep;
    m["wasi"] = c_wasi;
    m["python3"] = c_python;
    m["python"] = c_python;
    m["pip"] = c_pip;
    m["runner"] = c_runner;
    m["pip3"] = c_pip;
}

void util_help(std::map<std::string, std::string>& h) {
    h["awk"] = "awk [-F FS] [-v VAR=VAL] [-f FILE | 'PROG'] [FILE...]   the One True AWK";
    h["lua"] = "lua [-e STAT] [-l MOD] [-i] [-v] [-E] [-W] [SCRIPT [ARGS...]]   Lua 5.4";
    h["node"] = "node [-e CODE] [-p CODE] [-r MOD] [--input-type=module] [-c] [-v] [SCRIPT [ARGS...]]   JavaScript (QuickJS, with Node's modules)";
    h["qjs"] = "qjs ...   the same as node";
    text_help(h);
    sys_help(h);
    file_help(h);
    compress_help(h);
    archive_help(h);
    ssh_help(h);
    git_help(h);
    h["bc"] = "bc [-l] [-q] [-s] [-w] [FILE...]   arbitrary precision calculator (scale, ibase, obase, functions, -l math library)";
    h["dc"] = "dc [-e EXPR] [-f FILE] [FILE...]   reverse-Polish calculator (registers, macros, arrays; GNU dc)";
    h["nc"] = "nc [-46CdklNnuvz] [-p port] [-q secs] [-s addr] [-w secs] [-x proxy] [host] port...   netcat: TCP/UDP connect and listen, port scans, proxies (OpenBSD netcat)";
    h["netcat"] = h["nc"];
    h["ftpd"] = "ftpd [-p PORT] [-u USER] [-P PASSWORD] [DIRECTORY]   FTP server on port 2121 for a folder (/ is the SD card), until stopped: passive and active mode, resume, MLSD";
    h["serve"] = "serve [-b ADDRESS] [-d DIRECTORY] [-p VERSION] [port]   static file server on port 8000, like python3 -m http.server (listings, index.html, HEAD, 304)";
    h["ping"] = "ping [-c count] [-i secs] [-W secs] [-w secs] [-s size] [-t ttl] [-nqDO46] host   ICMP echo, as iputils ping does it (a TCP fallback where ICMP isn't allowed)";
    h["ping4"] = h["ping"];
    h["ping6"] = h["ping"];
    h["tcping"] = "tcping [-c count] [-i secs] [-W secs] [-p port] [-nqD46] host [port]   time TCP connections to a port: open, closed or silent";
    h["watch"] = "watch [-n secs] [-g] [-e] [-q cycles] [-t] [-x] [-p] command   run a command every N seconds; prints each screen that changes (procps watch)";
    h["python3"] = "python3 [-c CODE | -m MODULE | SCRIPT] [ARGS...]   Python (CPython for WASI, unpacked from the app on first use; python3 --runtime install|remove|version)";
    h["python"] = "python ...   the same as python3";
    h["pip"] = "pip install|download|uninstall|list|freeze|show|check|hash ...   Python packages for python3: pure-Python wheels from PyPI (or -i URL, -f DIR); console scripts become commands";
    h["runner"] = "runner [-n] [-t] [--install FILE.nro] [--] COMMAND...   run COMMAND on the paired PC (opencodenx runner) in its copy of this folder, synced both ways; -t: at a terminal there (bash with no COMMAND); alone: the paired PCs";
    h["pip3"] = "pip3 ...   the same as pip";
    h["wasi"] = "wasi [--dir DIR[::GUEST]]... [--env NAME=VALUE]... FILE.wasm [ARGS...]   run a WebAssembly program built for WASI (preview 1)";
    h["patch"] = "patch [-p N] [-R] [-N] [-i FILE] [--dry-run] [-b] [-o OUT] [-r REJ] [-F N] [-l] [FILE [PATCH]]   apply a diff (unified, context, normal, git)";
}
#endif

}  // namespace oc::nxsh
