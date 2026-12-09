// nxsh_git.cpp — git (Phase 6.3), on libgit2 (src/third_party/libgit2), with
// its TLS on our Mbed TLS and its SSH on our libssh2. The commands print what
// git 2.x prints, so the model and scripts can read them as git's.
//
// Paths: libgit2 is given real paths. On the Switch those are the virtual
// paths themselves ("/x" is sdmc:/x, the default device; libgit2 would take
// "sdmc:/x" for a relative path); on a computer they are inside the sandbox
// folder, and messages turn them back into virtual paths.
#include <curl/curl.h>
#include <git2.h>
#include <mbedtls/x509_crt.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "http.hpp"
#include "nxsh.hpp"
#include "../platform/platform.hpp"
#include "util.hpp"
#include "vfs.hpp"

// libgit2's *_OPTIONS_INIT leave the fields they don't name zero, on purpose.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

// The roots libgit2's TLS trusts when nothing else is configured
// (src/third_party/libgit2/src/libgit2/streams/mbedtls.c): the app's CA
// bundle, else curl's, else the console's own. How many were added.
extern "C" int git_oc_default_roots(mbedtls_x509_crt* chain) {
    std::string path = oc::http::ca_file();
#if LIBCURL_VERSION_NUM >= 0x074600
    if (path.empty()) {
        curl_version_info_data* v = curl_version_info(CURLVERSION_NOW);
        if (v && v->cainfo) path = v->cainfo;
    }
#endif
    int n = 0;
    if (FILE* f = path.empty() ? nullptr : fopen(path.c_str(), "rb")) {
        std::string text;
        char buf[65536];
        size_t got;
        while ((got = fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, got);
        fclose(f);
        text.push_back('\0');
        if (mbedtls_x509_crt_parse(chain, (const unsigned char*)text.data(), text.size()) >= 0)
            for (const mbedtls_x509_crt* c = chain; c && c->raw.p; c = c->next) n++;
        if (n > 0) return n;
    }
    for (const std::string& der : oc::platform::system_ca_certs())
        if (mbedtls_x509_crt_parse_der(chain, (const unsigned char*)der.data(), der.size()) == 0) n++;
    return n;
}

namespace oc::nxsh {

namespace git {

namespace {

const char* kLibgit2Version = LIBGIT2_VERSION;

std::once_flag g_init_once;

// libgit2 once, with the global config in the app's home folder (git's
// ~/.gitconfig) and no system or XDG config from the computer it runs on.
void init() {
    std::call_once(g_init_once, [] {
        git_libgit2_init();
        std::string home = vfs::real(vfs::home());
#ifdef __SWITCH__
        if (home.compare(0, 5, "sdmc:") == 0) home.erase(0, 5);
#endif
        git_libgit2_opts(GIT_OPT_SET_HOMEDIR, home.c_str());
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_GLOBAL, home.c_str());
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_XDG, (home + "/.config/git").c_str());
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_SYSTEM, "");
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_PROGRAMDATA, "");
        // The SD card's FAT has no owners: every repository is the user's.
        git_libgit2_opts(GIT_OPT_SET_OWNER_VALIDATION, 0);
    });
}

// A virtual path, as libgit2 is given it.
std::string gpath(const std::string& v) {
    std::string r = vfs::real(v);
#ifdef __SWITCH__
    if (r.compare(0, 5, "sdmc:") == 0) r.erase(0, 5);
#endif
    return r;
}

// A path libgit2 gave back, as a virtual path.
std::string vpath(const std::string& g) {
#ifdef __SWITCH__
    return g;
#else
    const std::string& root = vfs::root();
    if (!root.empty() && g.compare(0, root.size(), root) == 0 &&
        (g.size() == root.size() || g[root.size()] == '/'))
        return g.size() == root.size() ? "/" : g.substr(root.size());
    return g;
#endif
}

// Every real path in a message, as a virtual path.
std::string vtext(std::string s) {
#ifndef __SWITCH__
    const std::string& root = vfs::root();
    if (root.empty()) return s;
    for (size_t at = 0; (at = s.find(root, at)) != std::string::npos;) {
        size_t end = at + root.size();
        if (end < s.size() && s[end] != '/') {
            at = end;
            continue;
        }
        s.replace(at, root.size(), end < s.size() ? "" : "/");
    }
#endif
    return s;
}

// libgit2's last error, as text.
std::string last_error() {
    const git_error* e = git_error_last();
    return vtext(e && e->message ? e->message : "unknown error");
}

struct Git {
    Cmd& c;
    explicit Git(Cmd& cmd) : c(cmd) {}

    int fatal(const std::string& msg, int code = 128) {
        c.err += "fatal: " + msg + "\n";
        return code;
    }
    int error(const std::string& msg, int code = 1) {
        c.err += "error: " + msg + "\n";
        return code;
    }

    // ── init ──
    int init(const std::vector<std::string>& a) {
        bool quiet = false, bare = false;
        std::string dir, branch, tmpl;
        for (size_t i = 0; i < a.size(); i++) {
            const std::string& s = a[i];
            if (s == "-q" || s == "--quiet")
                quiet = true;
            else if (s == "--bare")
                bare = true;
            else if ((s == "-b" || s == "--initial-branch") && i + 1 < a.size())
                branch = a[++i];
            else if (s.compare(0, 17, "--initial-branch=") == 0)
                branch = s.substr(17);
            else if (s.compare(0, 11, "--template=") == 0)
                tmpl = s.substr(11);
            else if (s == "--template" && i + 1 < a.size())
                tmpl = a[++i];
            else if (!s.empty() && s[0] == '-' && s != "-")
                return usage_init(s);
            else if (dir.empty())
                dir = s;
            else
                return usage_init("");
        }
        std::string v = c.path(dir.empty() ? "." : dir);
        c.before_write(v);
        std::string g = gpath(v);
        git_repository* probe = nullptr;
        std::string gitdir = bare ? v : vfs::join(v, ".git");
        bool existed = git_repository_open_ext(&probe, gpath(gitdir).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) == 0;
        if (probe) git_repository_free(probe);

        git_repository_init_options o = GIT_REPOSITORY_INIT_OPTIONS_INIT;
        o.flags = GIT_REPOSITORY_INIT_MKPATH | GIT_REPOSITORY_INIT_EXTERNAL_TEMPLATE;
        if (bare) o.flags |= GIT_REPOSITORY_INIT_BARE;
        if (!branch.empty()) o.initial_head = branch.c_str();
        std::string tg;
        if (!tmpl.empty()) {
            tg = gpath(c.path(tmpl));
            o.template_path = tg.c_str();
        }
        git_repository* repo = nullptr;
        if (git_repository_init_ext(&repo, g.c_str(), &o) < 0) return fatal(last_error());
        std::string where = vpath(git_repository_path(repo));
        git_repository_free(repo);
        if (!quiet)
            c.out += std::string(existed ? "Reinitialized existing" : "Initialized empty") +
                     " Git repository in " + where + "\n";
        return 0;
    }
    int usage_init(const std::string& bad) {
        if (!bad.empty()) c.err += "error: unknown option `" + bad.substr(bad.find_first_not_of('-')) + "'\n";
        c.err += "usage: git init [-q | --quiet] [--bare] [--template=<template-directory>]\n"
                 "                [--separate-git-dir <git-dir>] [--object-format=<format>]\n"
                 "                [--ref-format=<format>]\n"
                 "                [-b <branch-name> | --initial-branch=<branch-name>]\n"
                 "                [--shared[=<permissions>]] [<directory>]\n\n";
        return 129;
    }

    int run() {
        std::vector<std::string> a(c.args.begin() + 1, c.args.end());
        if (a.empty()) {
            c.out += help_text();
            return 1;
        }
        if (a[0] == "--version" || a[0] == "version") {
            c.out += std::string("OpenCodeNX git, libgit2 ") + kLibgit2Version + "\n";
            return 0;
        }
        if (a[0] == "--help" || a[0] == "help") {
            c.out += help_text();
            return 0;
        }
        std::string sub = a[0];
        a.erase(a.begin());
        if (sub == "init") return init(a);
        c.err += "git: '" + sub + "' is not a git command. See 'git --help'.\n";
        return 1;
    }

    static std::string help_text() {
        return "usage: git [-v | --version] [-h | --help] [-C <path>] [-c <name>=<value>]\n"
               "           <command> [<args>]\n\n"
               "These are common Git commands used in various situations:\n\n"
               "start a working area\n"
               "   init       Create an empty Git repository or reinitialize an existing one\n";
    }
};

}   // namespace

int c_git(Cmd& c) {
    init();
    Git g(c);
    return g.run();
}

}   // namespace git

void git_builtins(std::map<std::string, Builtin>& m) { m["git"] = git::c_git; }

void git_help(std::map<std::string, std::string>& h) {
    h["git"] = "git <command> — Git on libgit2: init, status, add, commit, log, diff, branch, clone, fetch, pull, push...";
}

}   // namespace oc::nxsh
