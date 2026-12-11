// nxsh_git.cpp — git (Phase 6.3), on libgit2 (src/third_party/libgit2), with
// its TLS on our Mbed TLS and its SSH on our libssh2. The commands print what
// git 2.43 prints, so the model and scripts can read them as git's. This file
// has the repository, paths, identities and the plumbing commands;
// nxsh_git_log.cpp has log, show, diff and their formats; nxsh_git_work.cpp
// the commands that change the work tree, index and branches.
//
// Paths: libgit2 is given real paths. On the Switch those are the virtual
// paths themselves ("/x" is sdmc:/x, the default device; libgit2 would take
// "sdmc:/x" for a relative path); on a computer they are inside the sandbox
// folder, and messages turn them back into virtual paths.
#include "nxsh_git.hpp"

#include <curl/curl.h>
#include <git2/sys/config.h>
#include <mbedtls/x509_crt.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "../platform/platform.hpp"
#include "http.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_regex.hpp"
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

std::once_flag g_init_once;

// The app's home folder as libgit2 is given it.
std::string home_gpath() {
    std::string home = vfs::real(vfs::home());
#ifdef __SWITCH__
    if (home.compare(0, 5, "sdmc:") == 0) home.erase(0, 5);
#endif
    return home;
}

// libgit2 once, with the global config in the app's home folder (git's
// ~/.gitconfig) and no system or XDG config from the computer it runs on.
void lib_init() {
    std::call_once(g_init_once, [] {
        git_libgit2_init();
        std::string home = home_gpath();
        git_libgit2_opts(GIT_OPT_SET_HOMEDIR, home.c_str());
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_GLOBAL, home.c_str());
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_XDG, (home + "/.config/git").c_str());
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_SYSTEM, "");
        git_libgit2_opts(GIT_OPT_SET_SEARCH_PATH, GIT_CONFIG_LEVEL_PROGRAMDATA, "");
        // The SD card's FAT has no owners: every repository is the user's.
        git_libgit2_opts(GIT_OPT_SET_OWNER_VALIDATION, 0);
    });
}

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

std::vector<std::string> split_ws(const std::string& s) {
    std::vector<std::string> out;
    for (const std::string& w : split(s, ' ', false))
        for (const std::string& x : split(w, '\t', false)) out.push_back(x);
    return out;
}

}   // namespace

bool take_value(const std::vector<std::string>& a, size_t& i, const std::string& shortopt, const std::string& longopt,
                std::string& out) {
    const std::string& s = a[i];
    if (!shortopt.empty() && s == shortopt) {
        if (i + 1 >= a.size()) return false;
        out = a[++i];
        return true;
    }
    if (!shortopt.empty() && shortopt.size() == 2 && s.size() > 2 && s.compare(0, 2, shortopt) == 0 && s[1] != '-') {
        out = s.substr(2);
        return true;
    }
    if (!longopt.empty()) {
        if (s == longopt) {
            if (i + 1 >= a.size()) return false;
            out = a[++i];
            return true;
        }
        if (s.size() > longopt.size() && s.compare(0, longopt.size(), longopt) == 0 && s[longopt.size()] == '=') {
            out = s.substr(longopt.size() + 1);
            return true;
        }
    }
    return false;
}

// ── Git ──

Git::Git(Cmd& cmd) : c(cmd), cwd(cmd.sh->cwd) {}

Git::~Git() {
    if (repo) git_repository_free(repo);
}

int Git::fatal(const std::string& msg, int code) {
    c.err += "fatal: " + msg + "\n";
    return code;
}
int Git::error(const std::string& msg, int code) {
    c.err += "error: " + msg + "\n";
    return code;
}
void Git::warning(const std::string& msg) { c.err += "warning: " + msg + "\n"; }
void Git::hint(const std::string& msg) {
    std::vector<std::string> lines = split(msg, '\n');
    for (auto& l : lines) c.err += "hint: " + l + "\n";   // git 2.43: "hint: " even on blank lines
}

std::string Git::lasterr() const {
    const git_error* e = git_error_last();
    return vtext(e && e->message ? e->message : "unknown error");
}

int Git::gfail(const std::string& what, int code) {
    rethrow();
    return fatal(what.empty() ? lasterr() : what + ": " + lasterr(), code);
}

void Git::rethrow() {
    if (pending) {
        std::exception_ptr p = pending;
        pending = nullptr;
        std::rethrow_exception(p);
    }
}

// ── paths ──

std::string Git::gp(const std::string& v) const {
    std::string r = vfs::real(v);
#ifdef __SWITCH__
    if (r.compare(0, 5, "sdmc:") == 0) r.erase(0, 5);
#endif
    return r;
}

std::string Git::vp(const std::string& g) const {
#ifdef __SWITCH__
    return g;
#else
    const std::string& root = vfs::root();
    if (!root.empty() && g.compare(0, root.size(), root) == 0 && (g.size() == root.size() || g[root.size()] == '/'))
        return g.size() == root.size() ? "/" : g.substr(root.size());
    return g;
#endif
}

std::string Git::vtext(const std::string& in) const {
    std::string s = in;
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

static std::string strip_slash(std::string s) {
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

bool Git::repo_path(const std::string& arg, std::string& out, bool quiet) {
    std::string v = vfs::normalize(cwd, arg);
    if (workdir.empty()) {
        out = arg;
        return true;
    }
    if (v == workdir) {
        out = "";
        return true;
    }
    std::string w = workdir == "/" ? "/" : workdir + "/";
    if (v.compare(0, w.size(), w) == 0) {
        out = v.substr(w.size());
        return true;
    }
    if (!quiet) fatal(arg + ": '" + arg + "' is outside repository at '" + workdir + "'");
    return false;
}

std::string Git::rel(const std::string& rpath) const {
    if (prefix.empty()) return rpath;
    // Common folders of prefix ("a/b/") and the path.
    size_t common = 0;
    for (size_t i = 0; i < prefix.size() && i < rpath.size() && prefix[i] == rpath[i]; i++)
        if (prefix[i] == '/') common = i + 1;
    std::string up;
    for (size_t i = common; i < prefix.size(); i++)
        if (prefix[i] == '/') up += "../";
    std::string rest = rpath.substr(common);
    if (up.empty() && rest.empty()) return "./";
    return up + rest;
}

bool Git::pathspecs(const std::vector<std::string>& args, Specs& out) {
    out.v.clear();
    bool all = false;
    for (const std::string& a : args) {
        std::string r;
        if (!repo_path(a, r)) return false;
        if (r.empty())
            all = true;
        else
            out.v.push_back(r);
    }
    if (all) out.v.clear();
    return true;
}

std::string Git::quote(const std::string& p) const {
    bool need = false;
    for (unsigned char ch : p)
        if (ch < 0x20 || ch == '"' || ch == '\\' || ch == 0x7f || ch >= 0x80) need = true;
    if (!need) return p;
    std::string o = "\"";
    for (unsigned char ch : p) {
        switch (ch) {
        case '\a': o += "\\a"; break;
        case '\b': o += "\\b"; break;
        case '\t': o += "\\t"; break;
        case '\n': o += "\\n"; break;
        case '\v': o += "\\v"; break;
        case '\f': o += "\\f"; break;
        case '\r': o += "\\r"; break;
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        default:
            if (ch < 0x20 || ch >= 0x7f) {
                char b[8];
                snprintf(b, sizeof b, "\\%03o", ch);
                o += b;
            } else {
                o += (char)ch;
            }
        }
    }
    return o + "\"";
}

// ── the repository ──

bool Git::open(bool need_worktree) {
    if (repo) return true;
    std::string gd = git_dir_opt.empty() ? c.sh->get("GIT_DIR") : git_dir_opt;
    std::string wt = work_tree_opt.empty() ? c.sh->get("GIT_WORK_TREE") : work_tree_opt;
    int rc;
    if (!gd.empty()) {
        std::string v = vfs::normalize(cwd, gd);
        rc = git_repository_open_ext(&repo, gp(v).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH | GIT_REPOSITORY_OPEN_NO_DOTGIT,
                                     nullptr);
        if (rc < 0) {
            fatal("not a git repository: '" + gd + "'");
            return false;
        }
    } else {
        rc = git_repository_open_ext(&repo, gp(cwd).c_str(), 0, nullptr);
        if (rc < 0) {
            if (rc == GIT_ENOTFOUND)
                fatal("not a git repository (or any of the parent directories): .git");
            else
                gfail();
            if (repo) git_repository_free(repo);
            repo = nullptr;
            return false;
        }
    }
    if (!wt.empty()) git_repository_set_workdir(repo, gp(vfs::normalize(cwd, wt)).c_str(), 0);
    gitdir = strip_slash(vp(git_repository_path(repo)));
    const char* cdir = git_repository_commondir(repo);
    commondir = cdir ? strip_slash(vp(cdir)) : gitdir;
    const char* w = git_repository_workdir(repo);
    workdir = w ? strip_slash(vp(w)) : "";
    prefix.clear();
    if (!workdir.empty()) {
        std::string wslash = workdir == "/" ? "/" : workdir + "/";
        if (cwd.compare(0, wslash.size(), wslash) == 0) prefix = cwd.substr(wslash.size()) + "/";
    }
    if (!overrides.empty()) {
        G<git_config> cfg;
        if (git_repository_config(cfg.out(), repo) == 0) {
            std::vector<const char*> vals;
            for (auto& o : overrides) vals.push_back(o.c_str());
            git_config_backend* be = nullptr;
            if (git_config_backend_from_values(&be, vals.data(), vals.size(), nullptr) == 0 &&
                git_config_add_backend(cfg.get(), be, GIT_CONFIG_LEVEL_APP, repo, 1) < 0)
                be->free(be);
        }
    }
    if (need_worktree && workdir.empty()) {
        fatal("this operation must be run in a work tree");
        return false;
    }
    return true;
}

git_config* Git::config() {
    git_config* cfg = nullptr;
    if (repo) {
        git_repository_config(&cfg, repo);
        return cfg;
    }
    if (git_config_open_default(&cfg) < 0) return nullptr;
    if (!overrides.empty()) {
        std::vector<const char*> vals;
        for (auto& o : overrides) vals.push_back(o.c_str());
        git_config_backend* be = nullptr;
        if (git_config_backend_from_values(&be, vals.data(), vals.size(), nullptr) == 0 &&
            git_config_add_backend(cfg, be, GIT_CONFIG_LEVEL_APP, nullptr, 1) < 0)
            be->free(be);
    }
    return cfg;
}

G<git_config> Git::cfg_snapshot() {
    G<git_config> cfg(config()), snap;
    if (cfg) git_config_snapshot(snap.out(), cfg.get());
    return snap;
}

std::string Git::cfg_str(const std::string& key, const std::string& def) {
    G<git_config> s = cfg_snapshot();
    const char* v = nullptr;
    if (!s || git_config_get_string(&v, s.get(), key.c_str()) < 0 || !v) return def;
    return v;
}

bool Git::cfg_bool(const std::string& key, bool def) {
    G<git_config> s = cfg_snapshot();
    int v = 0;
    if (!s || git_config_get_bool(&v, s.get(), key.c_str()) < 0) return def;
    return v != 0;
}

int64_t Git::cfg_int(const std::string& key, int64_t def) {
    G<git_config> s = cfg_snapshot();
    int64_t v = 0;
    if (!s || git_config_get_int64(&v, s.get(), key.c_str()) < 0) return def;
    return v;
}

std::vector<std::string> Git::cfg_multi(const std::string& key) {
    std::vector<std::string> out;
    G<git_config> s = cfg_snapshot();
    if (!s) return out;
    git_config_get_multivar_foreach(
        s.get(), key.c_str(), nullptr,
        [](const git_config_entry* e, void* p) {
            ((std::vector<std::string>*)p)->push_back(e->value ? e->value : "");
            return 0;
        },
        &out);
    return out;
}

std::string Git::read_git_file(const std::string& name) const {
    std::string d;
    if (!vfs::read_file(gitdir + "/" + name, d)) return "";
    return d;
}

bool Git::write_git_file(const std::string& name, const std::string& data) {
    return vfs::write_file(gitdir + "/" + name, data);
}

void Git::remove_git_file(const std::string& name) {
    if (vfs::exists(gitdir + "/" + name)) vfs::remove_file(gitdir + "/" + name);
}

// ── revisions ──

git_object* Git::rev(const std::string& spec_in, git_object_t want) {
    std::string spec = spec_in;
    if (spec == "@") spec = "HEAD";
    if (spec == "-") spec = "@{-1}";
    git_object* o = nullptr;
    if (git_revparse_single(&o, repo, spec.c_str()) < 0) return nullptr;
    if (want != GIT_OBJECT_ANY && git_object_type(o) != want) {
        git_object* p = nullptr;
        int rc = git_object_peel(&p, o, want);
        git_object_free(o);
        if (rc < 0) return nullptr;
        o = p;
    }
    return o;
}

bool Git::commit_of(const std::string& spec, G<git_commit>& out, bool print) {
    git_object* o = rev(spec, GIT_OBJECT_COMMIT);
    if (!o) {
        if (print)
            fatal("ambiguous argument '" + spec +
                  "': unknown revision or path not in the working tree.\n"
                  "Use '--' to separate paths from revisions, like this:\n"
                  "'git <command> [<revision>...] -- [<file>...]'");
        return false;
    }
    out = G<git_commit>((git_commit*)o);
    return true;
}

std::string Git::hex(const git_oid* id) const {
    char b[GIT_OID_MAX_HEXSIZE + 1];
    git_oid_tostr(b, sizeof b, id);
    return b;
}

std::string Git::abbrev(const git_oid* id, int min_len) const {
    std::string h = hex(id);
    if (min_len >= (int)h.size()) return h;
    G<git_odb> odb;
    if (!repo || git_repository_odb(odb.out(), repo) < 0) return h.substr(0, min_len);
    for (int n = std::max(min_len, 4); n < (int)h.size(); n++) {
        git_oid full;
        int rc = git_odb_exists_prefix(&full, odb.get(), id, n);
        if (rc != GIT_EAMBIGUOUS) return h.substr(0, n);
    }
    return h;
}

bool Git::head_commit(G<git_commit>& out) {
    G<git_object> o;
    if (git_revparse_single(o.out(), repo, "HEAD^{commit}") < 0) return false;
    out = G<git_commit>((git_commit*)o.release());
    return true;
}

std::string Git::head_name() const {
    G<git_reference> h;
    if (git_reference_lookup(h.out(), repo, "HEAD") < 0) return "";
    if (git_reference_type(h.get()) != GIT_REFERENCE_SYMBOLIC) return "";
    std::string t = git_reference_symbolic_target(h.get());
    return starts(t, "refs/heads/") ? t.substr(11) : t;
}

bool Git::unborn() const { return git_repository_head_unborn(repo) == 1; }

// ── who ──

// A date as git reads GIT_AUTHOR_DATE and --date: "@1700000000 +0100",
// "1700000000 +0100", ISO 8601 and RFC 2822, else GNU date's forms.
static bool parse_git_date(const std::string& in, int64_t& t, int& offset) {
    std::string s = trim(in);
    if (s.empty()) return false;
    auto tz = [](const std::string& z, int& off) {
        if (z == "Z" || z == "UTC" || z == "GMT") {
            off = 0;
            return true;
        }
        if (z.size() < 3 || (z[0] != '+' && z[0] != '-')) return false;
        std::string d;
        for (char ch : z.substr(1))
            if (isdigit((unsigned char)ch)) d += ch;
            else if (ch != ':') return false;
        if (d.size() == 2) d += "00";
        if (d.size() != 4) return false;
        int m = std::stoi(d.substr(0, 2)) * 60 + std::stoi(d.substr(2));
        off = z[0] == '-' ? -m : m;
        return true;
    };
    // @sec [tz] / sec tz
    {
        std::string b = s[0] == '@' ? s.substr(1) : s;
        size_t sp = b.find(' ');
        std::string num = b.substr(0, sp);
        bool digits = !num.empty() && std::all_of(num.begin(), num.end(), [](char ch) { return isdigit((unsigned char)ch); });
        if (digits && (s[0] == '@' || sp != std::string::npos) && num.size() >= 6) {
            t = std::stoll(num);
            offset = 0;
            if (sp != std::string::npos && !tz(trim(b.substr(sp + 1)), offset)) return false;
            return true;
        }
    }
    // ISO 8601: YYYY-MM-DD[T ]HH:MM[:SS][ ]tz
    int y, mo, d, h = 0, mi = 0, se = 0, n = 0;
    if (sscanf(s.c_str(), "%4d-%2d-%2d%n", &y, &mo, &d, &n) == 3) {
        std::string rest = s.substr(n);
        size_t p = 0;
        if (p < rest.size() && (rest[p] == 'T' || rest[p] == ' ')) {
            int m2 = 0;
            if (sscanf(rest.c_str() + p + 1, "%2d:%2d%n", &h, &mi, &m2) == 2) {
                p += 1 + m2;
                if (p < rest.size() && rest[p] == ':') {
                    int m3 = 0;
                    if (sscanf(rest.c_str() + p + 1, "%2d%n", &se, &m3) == 1) p += 1 + m3;
                }
                while (p < rest.size() && rest[p] == '.') {   // fractions
                    p++;
                    while (p < rest.size() && isdigit((unsigned char)rest[p])) p++;
                }
            }
        }
        std::string z = trim(rest.substr(p));
        int off = 0;
        bool have_tz = !z.empty() && tz(z, off);
        if (z.empty() || have_tz) {
            int64_t u = utc_seconds(y, mo, d, h, mi, se);
            if (!have_tz) {
                struct tm tmv;
                int lo = 0;
                broken_down(u, false, tmv, lo);
                off = lo / 60;
                broken_down(u - off * 60, false, tmv, lo);
                off = lo / 60;
            }
            t = u - (int64_t)off * 60;
            offset = off;
            return true;
        }
    }
    // RFC 2822: [Day, ]D Mon YYYY HH:MM:SS tz
    {
        static const char* mons[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        std::string b = s;
        size_t comma = b.find(',');
        if (comma != std::string::npos && comma <= 4) b = trim(b.substr(comma + 1));
        char mon[8] = {0}, zone[16] = {0};
        if (sscanf(b.c_str(), "%d %3s %d %d:%d:%d %15s", &d, mon, &y, &h, &mi, &se, zone) == 7) {
            for (int i = 0; i < 12; i++)
                if (strcasecmp(mon, mons[i]) == 0) {
                    int off = 0;
                    if (!tz(zone, off)) return false;
                    t = utc_seconds(y, i + 1, d, h, mi, se) - (int64_t)off * 60;
                    offset = off;
                    return true;
                }
        }
    }
    int64_t out;
    if (parse_date(s, (int64_t)time(nullptr), false, out)) {
        struct tm tmv;
        int lo = 0;
        broken_down(out, false, tmv, lo);
        t = out;
        offset = lo / 60;
        return true;
    }
    return false;
}

bool Git::signature(bool committer, G<git_signature>& out, const std::string& override_author,
                    const std::string& override_date) {
    std::string kind = committer ? "COMMITTER" : "AUTHOR";
    std::string name = c.sh->get("GIT_" + kind + "_NAME"), email = c.sh->get("GIT_" + kind + "_EMAIL");
    std::string dt = override_date.empty() ? c.sh->get("GIT_" + kind + "_DATE") : override_date;
    if (!override_author.empty()) {
        size_t lt = override_author.find('<'), gt = override_author.rfind('>');
        if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
            name = trim(override_author.substr(0, lt));
            email = override_author.substr(lt + 1, gt - lt - 1);
        }
    }
    std::string role = committer ? "committer" : "author";
    if (name.empty()) name = cfg_str(role + ".name", cfg_str("user.name"));
    if (email.empty()) email = cfg_str(role + ".email", cfg_str("user.email", c.sh->get("EMAIL")));
    if (name.empty() || email.empty()) {
        c.err += std::string(committer ? "Committer" : "Author") +
                 " identity unknown\n\n"
                 "*** Please tell me who you are.\n\n"
                 "Run\n\n"
                 "  git config --global user.email \"you@example.com\"\n"
                 "  git config --global user.name \"Your Name\"\n\n"
                 "to set your account's default identity.\n"
                 "Omit --global to set the identity only in this repository.\n\n";
        fatal(email.empty() ? "unable to auto-detect email address" : "empty ident name (for <" + email + ">) not allowed");
        return false;
    }
    int rc;
    if (!dt.empty()) {
        int64_t t;
        int off;
        if (!parse_git_date(dt, t, off)) {
            fatal("invalid date format: " + dt);
            return false;
        }
        rc = git_signature_new(out.out(), name.c_str(), email.c_str(), (git_time_t)t, off);
    } else {
        int64_t now = (int64_t)time(nullptr);
        struct tm tmv;
        int lo = 0;
        broken_down(now, false, tmv, lo);
        rc = git_signature_new(out.out(), name.c_str(), email.c_str(), (git_time_t)now, lo / 60);
    }
    if (rc < 0) {
        gfail();
        return false;
    }
    return true;
}

// ── work-tree writes ──

static int guard_notify(git_checkout_notify_t, const char* path, const git_diff_file*, const git_diff_file*,
                        const git_diff_file*, void* payload) {
    Git* g = (Git*)payload;
    try {
        std::string v = g->workdir == "/" ? "/" + std::string(path) : g->workdir + "/" + path;
        g->c.before_write(v);
    } catch (...) {
        g->pending = std::current_exception();
        return -1;
    }
    return 0;
}

void Git::checkout_guard(git_checkout_options& o) {
    o.notify_flags |= GIT_CHECKOUT_NOTIFY_UPDATED;
    o.notify_cb = guard_notify;
    o.notify_payload = this;
}

// ── plumbing ──

int Git::cmd_init(std::vector<std::string> a) {
    bool quiet = false, bare = false;
    std::string dir, branch, tmpl;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s == "-q" || s == "--quiet")
            quiet = true;
        else if (s == "--bare")
            bare = true;
        else if (take_value(a, i, "-b", "--initial-branch", v))
            branch = v;
        else if (take_value(a, i, "", "--template", v))
            tmpl = v;
        else if (starts(s, "--shared") || starts(s, "--object-format") || starts(s, "--ref-format")) {
            if (s.find('=') == std::string::npos && s != "--shared") i++;
        } else if (!s.empty() && s[0] == '-' && s != "-") {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            c.err += "usage: git init [-q | --quiet] [--bare] [--template=<template-directory>]\n"
                     "                [--separate-git-dir <git-dir>] [--object-format=<format>]\n"
                     "                [--ref-format=<format>]\n"
                     "                [-b <branch-name> | --initial-branch=<branch-name>]\n"
                     "                [--shared[=<permissions>]] [<directory>]\n\n";
            return 129;
        } else if (dir.empty())
            dir = s;
    }
    std::string v = vfs::normalize(cwd, dir.empty() ? "." : dir);
    c.before_write(v);
    std::string gitdirv = bare ? v : vfs::join(v, ".git");
    G<git_repository> probe;
    bool existed = git_repository_open_ext(probe.out(), gp(gitdirv).c_str(),
                                           GIT_REPOSITORY_OPEN_NO_SEARCH | GIT_REPOSITORY_OPEN_NO_DOTGIT, nullptr) == 0;
    probe.reset();
    if (branch.empty()) {
        G<git_config> cfg(config());
        if (cfg) {
            G<git_config> snap;
            const char* b = nullptr;
            if (git_config_snapshot(snap.out(), cfg.get()) == 0 &&
                git_config_get_string(&b, snap.get(), "init.defaultbranch") == 0 && b)
                branch = b;
        }
        if (branch.empty() && !existed) {
            hint("Using 'master' as the name for the initial branch. This default branch name\n"
                 "is subject to change. To configure the initial branch name to use in all\n"
                 "of your new repositories, which will suppress this warning, call:\n"
                 "\n"
                 "\tgit config --global init.defaultBranch <name>\n"
                 "\n"
                 "Names commonly chosen instead of 'master' are 'main', 'trunk' and\n"
                 "'development'. The just-created branch can be renamed via this command:\n"
                 "\n"
                 "\tgit branch -m <name>");
        }
    }
    git_repository_init_options o = GIT_REPOSITORY_INIT_OPTIONS_INIT;
    o.flags = GIT_REPOSITORY_INIT_MKPATH | GIT_REPOSITORY_INIT_EXTERNAL_TEMPLATE;
    if (bare) o.flags |= GIT_REPOSITORY_INIT_BARE;
    if (!branch.empty() && !existed) o.initial_head = branch.c_str();
    std::string tg;
    if (!tmpl.empty()) {
        tg = gp(vfs::normalize(cwd, tmpl));
        o.template_path = tg.c_str();
    }
    G<git_repository> r;
    if (git_repository_init_ext(r.out(), gp(v).c_str(), &o) < 0) return gfail();
    std::string where = vp(git_repository_path(r.get()));
    if (!quiet)
        c.out += std::string(existed ? "Reinitialized existing" : "Initialized empty") + " Git repository in " + where + "\n";
    return 0;
}

int Git::cmd_rev_parse(std::vector<std::string> a) {
    bool verify = false, quiet = false, abbrev_ref = false, symbolic_full = false, revs_only = false;
    int short_len = 0;
    if (a.size() == 1 && a[0] == "--local-env-vars") {
        c.out += "GIT_ALTERNATE_OBJECT_DIRECTORIES\nGIT_CONFIG\nGIT_CONFIG_PARAMETERS\nGIT_CONFIG_COUNT\n"
                 "GIT_OBJECT_DIRECTORY\nGIT_DIR\nGIT_WORK_TREE\nGIT_IMPLICIT_WORK_TREE\nGIT_GRAFT_FILE\n"
                 "GIT_INDEX_FILE\nGIT_NO_REPLACE_OBJECTS\nGIT_REPLACE_REF_BASE\nGIT_PREFIX\nGIT_SHALLOW_FILE\n"
                 "GIT_COMMON_DIR\n";
        return 0;
    }
    if (!open(false)) return 128;
    std::vector<std::string> revs;
    bool dashdash = false;
    std::string out;
    // A symbolic name, abbreviated (--abbrev-ref) or in full.
    auto sym_name = [&](const std::string& name, std::string& res) -> bool {
        std::string n = name == "@" ? "HEAD" : name;
        if (n.find("@{") != std::string::npos) {
            std::string br = n.substr(0, n.find("@{")), what = n.substr(n.find("@{"));
            if (br.empty() || br == "HEAD") br = head_name();
            if (what == "@{u}" || what == "@{upstream}" || what == "@{push}") {
                Buf up;
                if (git_branch_upstream_name(&up.b, repo, ("refs/heads/" + br).c_str()) < 0) return false;
                std::string u = up.str();
                res = abbrev_ref ? (starts(u, "refs/remotes/") ? u.substr(13) : u) : u;
                return true;
            }
            return false;
        }
        G<git_reference> ref;
        if (n == "HEAD" ? git_reference_lookup(ref.out(), repo, "HEAD") < 0
                        : git_reference_dwim(ref.out(), repo, n.c_str()) < 0)
            return false;
        std::string full = git_reference_type(ref.get()) == GIT_REFERENCE_SYMBOLIC
                               ? git_reference_symbolic_target(ref.get())
                               : git_reference_name(ref.get());
        if (!abbrev_ref) {
            res = full;
            return true;
        }
        res = starts(full, "refs/heads/") ? full.substr(11)
              : starts(full, "refs/tags/") ? full.substr(10)
              : starts(full, "refs/remotes/") ? full.substr(13)
                                              : full;
        return true;
    };
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (dashdash) {
            if (!revs_only) out += s + "\n";
            continue;
        }
        if (s == "--") {
            dashdash = true;
            if (!verify && !revs_only) out += "--\n";
            continue;
        }
        if (s == "--verify") verify = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "--short") short_len = 7;
        else if (starts(s, "--short=")) short_len = std::max(4, atoi(s.c_str() + 8));
        else if (s == "--abbrev-ref" || s == "--abbrev-ref=loose" || s == "--abbrev-ref=strict") abbrev_ref = true;
        else if (s == "--symbolic-full-name") symbolic_full = true;
        else if (s == "--symbolic" || s == "--no-flags" || s == "--flags" || s == "--sq") {}
        else if (s == "--revs-only") revs_only = true;
        else if (s == "--show-toplevel") {
            if (workdir.empty()) return fatal("this operation must be run in a work tree");
            out += workdir + "\n";
        } else if (s == "--git-dir") {
            out += (!workdir.empty() && cwd == workdir && gitdir == workdir + "/.git") ? ".git\n" : gitdir + "\n";
        } else if (s == "--absolute-git-dir") {
            out += gitdir + "\n";
        } else if (s == "--git-common-dir") {
            // git: relative to cwd in the main work tree, absolute from a linked one.
            if (commondir == gitdir && !workdir.empty() && gitdir == workdir + "/.git") {
                std::string up;
                for (char ch : prefix)
                    if (ch == '/') up += "../";
                out += up + ".git\n";
            } else {
                out += commondir + "\n";
            }
        } else if (s == "--is-inside-work-tree") {
            bool in = !workdir.empty() && (cwd == workdir || starts(cwd, (workdir + "/").c_str())) &&
                      !(cwd == gitdir || starts(cwd, (gitdir + "/").c_str()));
            out += in ? "true\n" : "false\n";
        } else if (s == "--is-inside-git-dir") {
            out += (cwd == gitdir || starts(cwd, (gitdir + "/").c_str())) ? "true\n" : "false\n";
        } else if (s == "--is-bare-repository") {
            out += git_repository_is_bare(repo) ? "true\n" : "false\n";
        } else if (s == "--is-shallow-repository") {
            out += git_repository_is_shallow(repo) ? "true\n" : "false\n";
        } else if (s == "--show-prefix") {
            out += prefix + "\n";
        } else if (s == "--show-cdup") {
            std::string up;
            for (char ch : prefix)
                if (ch == '/') up += "../";
            out += up + "\n";
        } else if (s == "--show-object-format") {
            out += "sha1\n";
        } else if (s == "--all" || s == "--branches" || s == "--tags" || s == "--remotes") {
            G<git_reference_iterator> it;
            git_reference_iterator_new(it.out(), repo);
            git_reference* r;
            std::vector<std::pair<std::string, std::string>> refs;
            while (it && git_reference_next(&r, it.get()) == 0) {
                std::string n = git_reference_name(r);
                bool ok = s == "--all"        ? starts(n, "refs/")
                          : s == "--branches" ? starts(n, "refs/heads/")
                          : s == "--tags"     ? starts(n, "refs/tags/")
                                              : starts(n, "refs/remotes/");
                G<git_reference> res;
                if (ok && git_reference_resolve(res.out(), r) == 0 && git_reference_target(res.get()))
                    refs.push_back({n, hex(git_reference_target(res.get()))});
                git_reference_free(r);
            }
            std::sort(refs.begin(), refs.end());
            for (auto& p : refs) out += p.second + "\n";
        } else if (!s.empty() && s[0] == '-' && s != "-") {
            if (!revs_only) out += s + "\n";
        } else {
            revs.push_back(s);
            if (verify) continue;
            std::string spec = s;
            bool neg = false;
            if (!spec.empty() && spec[0] == '^') {
                neg = true;
                spec = spec.substr(1);
            }
            size_t dots = spec.find("..");
            if (dots != std::string::npos && !neg) {
                bool three = spec.compare(dots, 3, "...") == 0;
                std::string l = spec.substr(0, dots), r = spec.substr(dots + (three ? 3 : 2));
                G<git_object> lo(rev(l.empty() ? "HEAD" : l)), ro(rev(r.empty() ? "HEAD" : r));
                if (lo && ro) {
                    out += hex(git_object_id(ro.get())) + "\n";
                    if (three) {
                        git_oid base;
                        out += hex(git_object_id(lo.get())) + "\n";
                        if (git_merge_base(&base, repo, git_object_id(lo.get()), git_object_id(ro.get())) == 0)
                            out += "^" + hex(&base) + "\n";
                    } else {
                        out += "^" + hex(git_object_id(lo.get())) + "\n";
                    }
                    continue;
                }
            }
            if (abbrev_ref || symbolic_full) {
                std::string res;
                if (sym_name(spec, res)) {
                    out += res + "\n";
                    continue;
                }
                if (spec.find("@{u") != std::string::npos || spec.find("@{push") != std::string::npos) {
                    std::string br = spec.substr(0, spec.find("@{"));
                    if (br.empty() || br == "HEAD") br = head_name();
                    c.out += out;
                    return fatal("no upstream configured for branch '" + br + "'");
                }
            }
            G<git_object> o(rev(spec));
            if (!o) {
                if (!revs_only) c.out += out + s + "\n";
                else c.out += out;
                return fatal("ambiguous argument '" + s +
                             "': unknown revision or path not in the working tree.\n"
                             "Use '--' to separate paths from revisions, like this:\n"
                             "'git <command> [<revision>...] -- [<file>...]'");
            }
            std::string h = short_len ? abbrev(git_object_id(o.get()), short_len) : hex(git_object_id(o.get()));
            out += (neg ? "^" : "") + h + "\n";
        }
    }
    if (verify) {
        G<git_object> o(revs.size() == 1 ? rev(revs[0]) : nullptr);
        if (!o) {
            c.out += out;
            if (!quiet) return fatal("Needed a single revision");
            return 1;
        }
        std::string res;
        if ((abbrev_ref || symbolic_full) && sym_name(revs[0], res)) {
            c.out += out + res + "\n";
            return 0;
        }
        out += (short_len ? abbrev(git_object_id(o.get()), short_len) : hex(git_object_id(o.get()))) + "\n";
    }
    c.out += out;
    return 0;
}

// git config: get, set, list, unset, sections, with --global, --local, -f
// and -c. Exit codes as git's: 1 not found, 2 bad key, 5 can't unset.
int Git::cmd_config(std::vector<std::string> a) {
    std::string scope, file, type, action, def;
    bool show_origin = false, show_scope = false, name_only = false, nul = false, has_default = false;
    std::vector<std::string> args;
    // git 2.46's subcommands: get, set, unset, list, rename-section, remove-section.
    if (!a.empty() && (a[0] == "get" || a[0] == "set" || a[0] == "unset" || a[0] == "list" ||
                       a[0] == "rename-section" || a[0] == "remove-section")) {
        std::string sub = a[0];
        a.erase(a.begin());
        bool all = false;
        std::vector<std::string> rest;
        for (size_t i = 0; i < a.size(); i++) {
            if (a[i] == "--all") all = true;
            else if (a[i] == "--regexp" || starts(a[i], "--regexp=")) action = "get-regexp";
            else rest.push_back(a[i]);
        }
        a = rest;
        if (sub == "get") action = action.empty() ? (all ? "get-all" : "get") : action;
        else if (sub == "set") action = all ? "replace-all" : "set";
        else if (sub == "unset") action = all ? "unset-all" : "unset";
        else if (sub == "list") action = "list";
        else action = sub;
    }
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s == "--global") scope = "global";
        else if (s == "--local" || s == "--worktree") scope = "local";
        else if (s == "--system") scope = "system";
        else if (take_value(a, i, "-f", "--file", v)) { scope = "file"; file = v; }
        else if (s == "-l" || s == "--list") action = "list";
        else if (s == "--get") action = "get";
        else if (s == "--get-all") action = "get-all";
        else if (s == "--get-regexp") action = "get-regexp";
        else if (s == "--add") action = "add";
        else if (s == "--unset") action = "unset";
        else if (s == "--unset-all") action = "unset-all";
        else if (s == "--replace-all") action = "replace-all";
        else if (s == "--remove-section") action = "remove-section";
        else if (s == "--rename-section") action = "rename-section";
        else if (s == "--show-origin") show_origin = true;
        else if (s == "--show-scope") show_scope = true;
        else if (s == "--name-only") name_only = true;
        else if (s == "-z" || s == "--null") nul = true;
        else if (s == "--bool" || s == "--int" || s == "--bool-or-int" || s == "--path") type = s.substr(2);
        else if (take_value(a, i, "-t", "--type", v)) type = v;
        else if (take_value(a, i, "", "--default", v)) { def = v; has_default = true; }
        else if (s == "-e" || s == "--edit") return fatal("there is no editor here: set values with git config <name> <value>");
        else if (s == "--includes" || s == "--no-includes" || s == "--fixed-value") {}
        else if (!s.empty() && s[0] == '-' && s.size() > 1) {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        } else args.push_back(s);
    }
    if (action.empty()) {
        if (args.size() == 1) action = "get";
        else if (args.size() >= 2) action = "set";
        else {
            c.err += "usage: git config [<options>]\n";
            return 129;
        }
    }
    bool writing = action == "set" || action == "add" || action == "unset" || action == "unset-all" ||
                   action == "replace-all" || action == "remove-section" || action == "rename-section";
    if (scope != "global" && scope != "file" && scope != "system") {
        git_repository* r = nullptr;
        if (git_repository_open_ext(&r, gp(cwd).c_str(), 0, nullptr) == 0) {
            git_repository_free(r);
            if (!open(false)) return 128;
        } else if (scope == "local" || (writing && scope.empty())) {
            return fatal("not in a git directory");
        }
    }
    if (scope == "system") return fatal("unable to read config file '/etc/gitconfig': No such file or directory");
    G<git_config> cfg;
    std::string target_file;
    if (scope == "file") {
        target_file = vfs::normalize(cwd, file);
        if (writing) c.before_write(target_file);
        if (git_config_open_ondisk(cfg.out(), gp(target_file).c_str()) < 0) return gfail();
    } else if (scope == "global") {
        target_file = vfs::home() + "/.gitconfig";
        if (writing) {
            c.before_write(target_file);
            if (!vfs::exists(target_file)) vfs::write_file(target_file, "");
        }
        if (git_config_open_ondisk(cfg.out(), gp(target_file).c_str()) < 0) return gfail();
    } else if (scope == "local" || (writing && repo)) {
        G<git_config> all(config());
        target_file = commondir + "/config";
        if (writing) c.before_write(target_file);
        if (!all || git_config_open_level(cfg.out(), all.get(), GIT_CONFIG_LEVEL_LOCAL) < 0) return gfail();
    } else {
        cfg = G<git_config>(config());
        if (!cfg) return gfail();
    }

    auto check_key = [&](const std::string& k) -> int {
        size_t dot = k.find('.'), last = k.rfind('.');
        if (dot == std::string::npos) {
            error("key does not contain a section: " + k);
            return 2;
        }
        if (last == k.size() - 1 || dot == 0) {
            error("key does not contain variable name: " + k);
            return 1;
        }
        std::string var = k.substr(last + 1);
        bool ok = isalpha((unsigned char)var[0]);
        for (char ch : var)
            if (!isalnum((unsigned char)ch) && ch != '-') ok = false;
        if (!ok) {
            error("invalid key: " + k);
            return 1;
        }
        return 0;
    };
    auto typed = [&](const std::string& v) -> std::string {
        if (type == "bool") {
            int b;
            if (git_config_parse_bool(&b, v.c_str()) == 0) return b ? "true" : "false";
        } else if (type == "int") {
            int64_t n;
            if (git_config_parse_int64(&n, v.c_str()) == 0) return std::to_string(n);
        } else if (type == "path") {
            if (starts(v, "~/")) return vfs::home() + v.substr(1);
        }
        return v;
    };
    auto level_name = [](git_config_level_t l) -> std::string {
        switch (l) {
        case GIT_CONFIG_LEVEL_SYSTEM: return "system";
        case GIT_CONFIG_LEVEL_XDG:
        case GIT_CONFIG_LEVEL_GLOBAL: return "global";
        case GIT_CONFIG_LEVEL_LOCAL: return "local";
        case GIT_CONFIG_LEVEL_WORKTREE: return "worktree";
        case GIT_CONFIG_LEVEL_APP: return "command";
        default: return "unknown";
        }
    };
    auto origin = [&](const git_config_entry* e) -> std::string {
        if (e->level == GIT_CONFIG_LEVEL_APP) return "command line:";
        std::string p = e->origin_path ? vp(e->origin_path) : "";
        if (e->level == GIT_CONFIG_LEVEL_LOCAL && repo) p = ".git/config";
        return "file:" + p;
    };
    char term = nul ? '\0' : '\n';
    // Section and variable names are case-insensitive, subsections not.
    auto norm = [](const std::string& k) {
        size_t f = k.find('.'), l = k.rfind('.');
        if (f == std::string::npos) return to_lower(k);
        return to_lower(k.substr(0, f)) + k.substr(f, l - f) + to_lower(k.substr(l));
    };

    if (action == "list") {
        G<git_config_iterator> it;
        if (git_config_iterator_new(it.out(), cfg.get()) < 0) return gfail();
        git_config_entry* e;
        std::string out;
        while (git_config_next(&e, it.get()) == 0) {
            if (show_scope) out += level_name(e->level) + "\t";
            if (show_origin) out += origin(e) + "\t";
            out += e->name;
            if (!name_only) out += (nul ? "\n" : "=") + std::string(e->value ? e->value : "");
            out += term;
        }
        c.out += out;
        return 0;
    }
    if (action == "get" || action == "get-all" || action == "get-regexp") {
        if (args.empty()) {
            error("wrong number of arguments, should be from 1 to 2");
            return 2;
        }
        std::string key = args[0];
        if (action != "get-regexp") {
            int k = check_key(key);
            if (k) return k;
        }
        G<git_config_iterator> it;
        if (git_config_iterator_new(it.out(), cfg.get()) < 0) return gfail();
        git_config_entry* e;
        Regex re, vre;
        std::string err;
        if (action == "get-regexp" && !re.compile(key, Regex::kExtended, err)) {
            error("invalid key pattern: " + key);
            return 6;
        }
        bool have_vre = args.size() > 1;
        if (have_vre && !vre.compile(args[1], Regex::kExtended, err)) {
            error("invalid pattern: " + args[1]);
            return 6;
        }
        std::string nkey = norm(key);
        std::vector<std::string> names, values, origins, scopes;
        while (git_config_next(&e, it.get()) == 0) {
            std::string n = e->name;
            bool match = action == "get-regexp" ? re.search(n.data(), n.size(), 0) : n == nkey;
            if (!match) continue;
            std::string v = e->value ? e->value : "";
            if (have_vre && !vre.search(v.data(), v.size(), 0)) continue;
            names.push_back(n);
            values.push_back(v);
            origins.push_back(origin(e));
            scopes.push_back(level_name(e->level));
        }
        if (names.empty()) {
            if (has_default) {
                c.out += typed(def) + term;
                return 0;
            }
            return 1;
        }
        size_t from = action == "get" ? names.size() - 1 : 0;
        std::string out;
        for (size_t i = from; i < names.size(); i++) {
            if (show_scope) out += scopes[i] + "\t";
            if (show_origin) out += origins[i] + "\t";
            if (action == "get-regexp") {
                out += names[i];
                if (!name_only) out += (nul ? "\n" : " ") + typed(values[i]);
            } else {
                out += typed(values[i]);
            }
            out += term;
        }
        c.out += out;
        return 0;
    }
    if (action == "set" || action == "add" || action == "replace-all") {
        if (args.size() < 2) {
            error("wrong number of arguments, should be 2");
            return 2;
        }
        int k = check_key(args[0]);
        if (k) return k;
        std::string val = args[1];
        if (type == "bool") {
            int b;
            if (git_config_parse_bool(&b, val.c_str()) < 0)
                return fatal("bad boolean config value '" + val + "' for '" + args[0] + "'");
            val = b ? "true" : "false";
        }
        int rc;
        if (action == "add")
            rc = git_config_set_multivar(cfg.get(), args[0].c_str(), "^$a", val.c_str());
        else if (action == "replace-all")
            rc = git_config_set_multivar(cfg.get(), args[0].c_str(), args.size() > 2 ? args[2].c_str() : ".*", val.c_str());
        else if (args.size() > 2)
            rc = git_config_set_multivar(cfg.get(), args[0].c_str(), args[2].c_str(), val.c_str());
        else
            rc = git_config_set_string(cfg.get(), args[0].c_str(), val.c_str());
        if (rc < 0 && lasterr().find("multivar") != std::string::npos) {
            warning(args[0] + " has multiple values");
            error("cannot overwrite multiple values with a single value\n"
                  "       Use a regexp, --add or --replace-all to change " + args[0] + ".");
            return 5;
        }
        if (rc < 0) return gfail();
        return 0;
    }
    if (action == "unset" || action == "unset-all") {
        if (args.empty()) {
            error("wrong number of arguments, should be from 1 to 2");
            return 2;
        }
        int k = check_key(args[0]);
        if (k) return k;
        int rc = action == "unset-all" || args.size() > 1
                     ? git_config_delete_multivar(cfg.get(), args[0].c_str(), args.size() > 1 ? args[1].c_str() : ".*")
                     : git_config_delete_entry(cfg.get(), args[0].c_str());
        if (rc == GIT_ENOTFOUND) return 5;
        if (rc < 0) {
            if (lasterr().find("multivar") != std::string::npos) {
                warning(args[0] + " has multiple values");
                return 5;
            }
            return gfail();
        }
        return 0;
    }
    if (action == "remove-section" || action == "rename-section") {
        if (args.empty()) return 2;
        // Rewrites the file's text: [section] or [section "sub"] blocks.
        std::string path = target_file.empty() ? (repo ? commondir + "/config" : vfs::home() + "/.gitconfig") : target_file;
        std::string text;
        vfs::read_file(path, text);
        std::string name = args[0];
        size_t dot = name.find('.');
        std::string sec = to_lower(dot == std::string::npos ? name : name.substr(0, dot));
        std::string sub = dot == std::string::npos ? "" : name.substr(dot + 1);
        auto header_is = [&](const std::string& line) {
            std::string l = trim(line);
            size_t end = l.find(']');
            if (l.size() < 2 || l[0] != '[' || end == std::string::npos) return false;
            std::string in = l.substr(1, end - 1);
            size_t q = in.find('"');
            std::string s = to_lower(trim(q == std::string::npos ? in : in.substr(0, q)));
            std::string su;
            if (q != std::string::npos) {
                size_t q2 = in.rfind('"');
                su = in.substr(q + 1, q2 > q ? q2 - q - 1 : 0);
            } else if (s.find('.') != std::string::npos) {
                su = s.substr(s.find('.') + 1);
                s = s.substr(0, s.find('.'));
            }
            return s == sec && su == sub;
        };
        std::vector<std::string> lines = split(text, '\n');
        std::string out;
        bool in = false, found = false;
        for (size_t i = 0; i < lines.size(); i++) {
            const std::string& l = lines[i];
            if (i == lines.size() - 1 && l.empty()) break;
            std::string t = trim(l);
            bool header = !t.empty() && t[0] == '[';
            if (header) in = header_is(l);
            if (in && header) {
                found = true;
                if (action == "rename-section") {
                    if (args.size() < 2) return 2;
                    std::string nn = args[1];
                    size_t d2 = nn.find('.');
                    out += d2 == std::string::npos ? "[" + nn + "]\n"
                                                   : "[" + nn.substr(0, d2) + " \"" + nn.substr(d2 + 1) + "\"]\n";
                    in = false;
                }
                continue;
            }
            if (in && action == "remove-section") continue;
            out += l + "\n";
        }
        if (!found) return fatal("no such section: " + name);
        c.before_write(path);
        vfs::write_file(path, out);
        return 0;
    }
    return 0;
}

int Git::cmd_cat_file(std::vector<std::string> a) {
    if (!open(false)) return 128;
    std::string mode, type, obj;
    bool batch = false, batch_check = false;
    for (auto& s : a) {
        if (s == "-t" || s == "-s" || s == "-p" || s == "-e") mode = s;
        else if (s == "--batch-check") batch_check = true;
        else if (starts(s, "--batch")) batch = true;
        else if (type.empty() && mode.empty() && obj.empty() && (s == "blob" || s == "tree" || s == "commit" || s == "tag"))
            type = s;
        else obj = s;
    }
    auto pretty_tree = [&](git_tree* t) {
        std::string out;
        size_t n = git_tree_entrycount(t);
        for (size_t i = 0; i < n; i++) {
            const git_tree_entry* e = git_tree_entry_byindex(t, i);
            char m[16];
            snprintf(m, sizeof m, "%06o", (unsigned)git_tree_entry_filemode(e));
            out += std::string(m) + " " + git_object_type2string(git_tree_entry_type(e)) + " " +
                   hex(git_tree_entry_id(e)) + "\t" + quote(git_tree_entry_name(e)) + "\n";
        }
        return out;
    };
    auto raw = [&](const git_oid* id, std::string& t, std::string& data) {
        G<git_odb> odb;
        G<git_odb_object> o;
        if (git_repository_odb(odb.out(), repo) < 0 || git_odb_read(o.out(), odb.get(), id) < 0) return false;
        t = git_object_type2string(git_odb_object_type(o.get()));
        data.assign((const char*)git_odb_object_data(o.get()), git_odb_object_size(o.get()));
        return true;
    };
    if (batch || batch_check) {
        std::string out;
        for (const std::string& line : split(*c.in, '\n')) {
            if (line.empty()) continue;
            G<git_object> o(rev(line));
            if (!o) {
                out += line + " missing\n";
                continue;
            }
            std::string t, data;
            raw(git_object_id(o.get()), t, data);
            out += hex(git_object_id(o.get())) + " " + t + " " + std::to_string(data.size()) + "\n";
            if (batch) out += data + "\n";
        }
        c.out += out;
        return 0;
    }
    if (obj.empty()) {
        c.err += "usage: git cat-file <type> <object>\n   or: git cat-file (-e | -p) <object>\n"
                 "   or: git cat-file (-t | -s) [--allow-unknown-type] <object>\n";
        return 129;
    }
    G<git_object> o(rev(obj));
    if (!o) {
        if (mode == "-e") return 1;
        return fatal("Not a valid object name " + obj);
    }
    std::string t, data;
    if (!raw(git_object_id(o.get()), t, data)) return gfail();
    if (mode == "-e") return 0;
    if (mode == "-t") c.out += t + "\n";
    else if (mode == "-s") c.out += std::to_string(data.size()) + "\n";
    else if (mode == "-p") {
        if (git_object_type(o.get()) == GIT_OBJECT_TREE) c.out += pretty_tree((git_tree*)o.get());
        else c.out += data;
    } else {
        if (t != type) {
            G<git_object> p;
            if (git_object_peel(p.out(), o.get(), git_object_string2type(type.c_str())) < 0)
                return fatal("git cat-file " + obj + ": bad file");
            raw(git_object_id(p.get()), t, data);
        }
        c.out += data;
    }
    return 0;
}

int Git::cmd_ls_files(std::vector<std::string> a) {
    if (!open()) return 128;
    bool stage = false, others = false, modified = false, deleted = false, cached = false, unmerged = false,
         ignored = false, exclude_std = false, nul = false, full_name = false, directory = false, error_unmatch = false;
    std::vector<std::string> paths;
    bool dashdash = false;
    for (auto& s : a) {
        if (dashdash) {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-s" || s == "--stage") stage = true;
        else if (s == "-o" || s == "--others") others = true;
        else if (s == "-m" || s == "--modified") modified = true;
        else if (s == "-d" || s == "--deleted") deleted = true;
        else if (s == "-c" || s == "--cached") cached = true;
        else if (s == "-u" || s == "--unmerged") { unmerged = true; stage = true; }
        else if (s == "-i" || s == "--ignored") ignored = true;
        else if (s == "--exclude-standard") exclude_std = true;
        else if (s == "-z") nul = true;
        else if (s == "--full-name") full_name = true;
        else if (s == "--directory") directory = true;
        else if (s == "--error-unmatch") error_unmatch = true;
        else if (s == "-t" || s == "-v" || s == "--no-empty-directory" || s == "--recurse-submodules") {}
        else if (!s.empty() && s[0] == '-') {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        } else paths.push_back(s);
    }
    if (!others && !modified && !deleted && !unmerged) cached = true;
    std::vector<std::string> specs;
    for (auto& p : paths) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        specs.push_back(r);
    }
    auto under = [&](const std::string& path) {
        if (specs.empty()) return prefix.empty() || starts(path, prefix.c_str());
        for (auto& s : specs) {
            if (s.empty() || path == s || starts(path, (s + "/").c_str())) return true;
            if (s.find_first_of("*?[") != std::string::npos && fnmatch_case(s, path, false, 0)) return true;
        }
        return false;
    };
    auto show = [&](const std::string& path) { return full_name ? path : rel(path); };
    std::vector<std::string> lines;
    std::set<std::string> matched, listed;
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) < 0) return gfail();
    if (cached || unmerged) {
        size_t n = git_index_entrycount(idx.get());
        for (size_t i = 0; i < n; i++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), i);
            int st = GIT_INDEX_ENTRY_STAGE(e);
            if (unmerged && st == 0) continue;
            if (!under(e->path)) continue;
            matched.insert(e->path);
            if (stage) {
                char b[128];
                snprintf(b, sizeof b, "%06o %s %d\t", (unsigned)e->mode, hex(&e->id).c_str(), st);
                lines.push_back(b + quote(show(e->path)));
            } else {
                if (listed.count(e->path)) continue;
                listed.insert(e->path);
                lines.push_back(quote(show(e->path)));
            }
        }
    }
    if (modified || deleted) {
        git_status_options so = GIT_STATUS_OPTIONS_INIT;
        so.show = GIT_STATUS_SHOW_WORKDIR_ONLY;
        G<git_status_list> sl;
        if (git_status_list_new(sl.out(), repo, &so) < 0) return gfail();
        size_t n = git_status_list_entrycount(sl.get());
        for (size_t i = 0; i < n; i++) {
            const git_status_entry* e = git_status_byindex(sl.get(), i);
            if (!e->index_to_workdir) continue;
            std::string p = e->index_to_workdir->old_file.path;
            if (!under(p)) continue;
            bool del = e->status & GIT_STATUS_WT_DELETED;
            bool mod = e->status & (GIT_STATUS_WT_MODIFIED | GIT_STATUS_WT_TYPECHANGE | GIT_STATUS_WT_DELETED);
            if ((modified && mod) || (deleted && del)) lines.push_back(quote(show(p)));
        }
    }
    if (others) {
        git_status_options so = GIT_STATUS_OPTIONS_INIT;
        so.show = GIT_STATUS_SHOW_WORKDIR_ONLY;
        so.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | (directory ? 0 : GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS);
        if (ignored || !exclude_std)
            so.flags |= GIT_STATUS_OPT_INCLUDE_IGNORED | (directory ? 0 : GIT_STATUS_OPT_RECURSE_IGNORED_DIRS);
        G<git_status_list> sl;
        if (git_status_list_new(sl.out(), repo, &so) < 0) return gfail();
        size_t n = git_status_list_entrycount(sl.get());
        for (size_t i = 0; i < n; i++) {
            const git_status_entry* e = git_status_byindex(sl.get(), i);
            bool ign = e->status & GIT_STATUS_IGNORED, unt = e->status & GIT_STATUS_WT_NEW;
            if (!ign && !unt) continue;
            if (ignored && exclude_std && !ign) continue;
            if (!ignored && exclude_std && ign) continue;
            std::string p = e->index_to_workdir->new_file.path;
            if (!under(p)) continue;
            lines.push_back(quote(show(p)));
        }
    }
    if (error_unmatch)
        for (size_t i = 0; i < specs.size(); i++) {
            bool any = false;
            for (auto& m : matched)
                if (specs[i].empty() || m == specs[i] || starts(m, (specs[i] + "/").c_str())) any = true;
            if (!any) {
                c.err += "error: pathspec '" + paths[i] +
                         "' did not match any file(s) known to git\nDid you forget to 'git add'?\n";
                return 1;
            }
        }
    std::string out;
    for (auto& l : lines) {
        out += l;
        out += nul ? '\0' : '\n';
    }
    c.out += out;
    return 0;
}

int Git::cmd_ls_tree(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool recurse = false, only_trees = false, show_trees = false, name_only = false, longf = false, full_name = false,
         nul = false, abbrev_ids = false;
    int ab = 40;
    std::string treeish;
    std::vector<std::string> paths;
    for (auto& s : a) {
        if (s == "-r") recurse = true;
        else if (s == "-d") only_trees = true;
        else if (s == "-t") show_trees = true;
        else if (s == "--name-only" || s == "--name-status") name_only = true;
        else if (s == "-l" || s == "--long") longf = true;
        else if (s == "--full-name" || s == "--full-tree") full_name = true;
        else if (s == "-z") nul = true;
        else if (s == "--abbrev") { abbrev_ids = true; ab = 7; }
        else if (starts(s, "--abbrev=")) { abbrev_ids = true; ab = atoi(s.c_str() + 9); }
        else if (treeish.empty()) treeish = s;
        else paths.push_back(s);
    }
    if (treeish.empty()) {
        c.err += "usage: git ls-tree [<options>] <tree-ish> [<path>...]\n";
        return 129;
    }
    G<git_object> o(rev(treeish, GIT_OBJECT_TREE));
    if (!o) return fatal("Not a valid object name " + treeish);
    std::string base = full_name ? "" : prefix;
    std::vector<std::string> specs;
    for (auto& p : paths) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        specs.push_back(r);
    }
    std::string out;
    auto line = [&](const git_tree_entry* e, const std::string& path) {
        std::string shown = full_name || base.empty() ? path : rel(path);
        if (name_only) {
            out += quote(shown);
        } else {
            char m[16];
            snprintf(m, sizeof m, "%06o", (unsigned)git_tree_entry_filemode(e));
            out += std::string(m) + " " + git_object_type2string(git_tree_entry_type(e)) + " " +
                   (abbrev_ids ? abbrev(git_tree_entry_id(e), ab) : hex(git_tree_entry_id(e)));
            if (longf) {
                char sz[32];
                snprintf(sz, sizeof sz, "%7s", "-");
                if (git_tree_entry_type(e) == GIT_OBJECT_BLOB) {
                    G<git_blob> b;
                    if (git_blob_lookup(b.out(), repo, git_tree_entry_id(e)) == 0)
                        snprintf(sz, sizeof sz, "%7llu", (unsigned long long)git_blob_rawsize(b.get()));
                }
                out += std::string(" ") + sz;
            }
            out += "\t" + quote(shown);
        }
        out += nul ? '\0' : '\n';
    };
    std::function<void(git_tree*, const std::string&)> walk = [&](git_tree* t, const std::string& dir) {
        size_t n = git_tree_entrycount(t);
        for (size_t i = 0; i < n; i++) {
            const git_tree_entry* e = git_tree_entry_byindex(t, i);
            std::string path = dir + git_tree_entry_name(e);
            bool is_tree = git_tree_entry_type(e) == GIT_OBJECT_TREE;
            bool want = false, descend = false;
            if (specs.empty()) {
                if (base.empty() || starts(path, base.c_str())) want = true;
                else if (starts(base, (path + "/").c_str())) descend = true;
            } else {
                for (auto& s : specs) {
                    if (s.empty() || path == s || starts(path, (s + "/").c_str())) want = true;
                    else if (starts(s, (path + "/").c_str())) descend = true;
                }
            }
            if (!want && !descend) continue;
            bool recurse_here = is_tree && (descend || (want && recurse && !only_trees));
            if (recurse_here) {
                if (want && show_trees) line(e, path);
                G<git_tree> sub;
                if (git_tree_lookup(sub.out(), repo, git_tree_entry_id(e)) == 0) walk(sub.get(), path + "/");
                continue;
            }
            if (!want || (only_trees && !is_tree)) continue;
            line(e, path);
        }
    };
    walk((git_tree*)o.get(), "");
    c.out += out;
    return 0;
}

int Git::cmd_show_ref(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool heads = false, tags = false, hash_only = false, verify = false, deref = false, quiet = false, head = false;
    int ab = 0;
    std::vector<std::string> pats;
    for (auto& s : a) {
        if (s == "--heads" || s == "--branches") heads = true;
        else if (s == "--tags") tags = true;
        else if (s == "-s" || s == "--hash") hash_only = true;
        else if (starts(s, "--hash=")) { hash_only = true; ab = atoi(s.c_str() + 7); }
        else if (s == "--verify") verify = true;
        else if (s == "-d" || s == "--dereference") deref = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "--head") head = true;
        else if (s == "--abbrev") ab = 7;
        else if (starts(s, "--abbrev=")) ab = atoi(s.c_str() + 9);
        else pats.push_back(s);
    }
    auto id_text = [&](const git_oid* id) { return ab ? abbrev(id, ab) : hex(id); };
    std::string out;
    if (verify) {
        for (auto& p : pats) {
            G<git_reference> r, res;
            if ((!starts(p, "refs/") && p != "HEAD") || git_reference_lookup(r.out(), repo, p.c_str()) < 0 ||
                git_reference_resolve(res.out(), r.get()) < 0) {
                c.out += out;
                if (!quiet) fatal("'" + p + "' - not a valid ref");
                return quiet ? 1 : 128;
            }
            if (!quiet) out += id_text(git_reference_target(res.get())) + (hash_only ? "" : " " + p) + "\n";
        }
        c.out += out;
        return 0;
    }
    std::vector<std::pair<std::string, git_oid>> refs;
    G<git_reference_iterator> it;
    git_reference_iterator_new(it.out(), repo);
    git_reference* r;
    while (it && git_reference_next(&r, it.get()) == 0) {
        std::string n = git_reference_name(r);
        G<git_reference> res;
        if (git_reference_resolve(res.out(), r) == 0 && git_reference_target(res.get()))
            refs.push_back({n, *git_reference_target(res.get())});
        git_reference_free(r);
    }
    std::sort(refs.begin(), refs.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    if (head) {
        G<git_object> h(rev("HEAD"));
        if (h) refs.insert(refs.begin(), {"HEAD", *git_object_id(h.get())});
    }
    bool any = false;
    for (auto& p : refs) {
        const std::string& n = p.first;
        if ((heads || tags) && !((heads && starts(n, "refs/heads/")) || (tags && starts(n, "refs/tags/")))) continue;
        if (!pats.empty()) {
            bool m = false;
            for (auto& pat : pats)
                if (n == pat || (n.size() > pat.size() && n.compare(n.size() - pat.size(), pat.size(), pat) == 0 &&
                                 n[n.size() - pat.size() - 1] == '/'))
                    m = true;
            if (!m) continue;
        }
        any = true;
        if (!quiet) out += id_text(&p.second) + (hash_only ? "" : " " + n) + "\n";
        if (deref && starts(n, "refs/tags/")) {
            G<git_object> o, peeled;
            if (git_object_lookup(o.out(), repo, &p.second, GIT_OBJECT_ANY) == 0 &&
                git_object_type(o.get()) == GIT_OBJECT_TAG && git_object_peel(peeled.out(), o.get(), GIT_OBJECT_ANY) == 0 &&
                !quiet)
                out += id_text(git_object_id(peeled.get())) + (hash_only ? "" : " " + n + "^{}") + "\n";
        }
    }
    c.out += out;
    return any ? 0 : 1;
}

int Git::cmd_symbolic_ref(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool shortn = false, quiet = false, del = false;
    std::string msg;
    std::vector<std::string> args;
    for (size_t i = 0; i < a.size(); i++) {
        std::string v;
        if (a[i] == "--short") shortn = true;
        else if (a[i] == "-q" || a[i] == "--quiet") quiet = true;
        else if (a[i] == "-d" || a[i] == "--delete") del = true;
        else if (take_value(a, i, "-m", "", v)) msg = v;
        else if (a[i] == "--no-recurse" || a[i] == "--recurse") {}
        else args.push_back(a[i]);
    }
    if (args.empty()) {
        c.err += "usage: git symbolic-ref [-m <reason>] <name> <ref>\n"
                 "   or: git symbolic-ref [-q] [--short] [--no-recurse] <name>\n"
                 "   or: git symbolic-ref --delete [-q] <name>\n";
        return 129;
    }
    if (del) {
        G<git_reference> r;
        if (git_reference_lookup(r.out(), repo, args[0].c_str()) < 0 || git_reference_type(r.get()) != GIT_REFERENCE_SYMBOLIC) {
            if (!quiet) fatal("Cannot delete " + args[0] + ", not a symbolic ref");
            return 1;
        }
        c.before_write(gitdir + "/" + args[0]);
        return git_reference_delete(r.get()) < 0 ? gfail() : 0;
    }
    if (args.size() == 1) {
        G<git_reference> r;
        if (git_reference_lookup(r.out(), repo, args[0].c_str()) < 0 || git_reference_type(r.get()) != GIT_REFERENCE_SYMBOLIC) {
            if (!quiet) fatal("ref " + args[0] + " is not a symbolic ref");
            return quiet ? 1 : 128;
        }
        std::string t = git_reference_symbolic_target(r.get());
        if (shortn)
            t = starts(t, "refs/heads/") ? t.substr(11)
                : starts(t, "refs/tags/") ? t.substr(10)
                : starts(t, "refs/remotes/") ? t.substr(13)
                                             : t;
        c.out += t + "\n";
        return 0;
    }
    if (!starts(args[1], "refs/")) return fatal("Refusing to point " + args[0] + " outside of refs/");
    c.before_write(gitdir + "/" + args[0]);
    G<git_reference> r;
    if (git_reference_symbolic_create(r.out(), repo, args[0].c_str(), args[1].c_str(), 1,
                                      msg.empty() ? nullptr : msg.c_str()) < 0)
        return gfail();
    return 0;
}

int Git::cmd_update_ref(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool del = false;
    std::string msg;
    std::vector<std::string> args;
    for (size_t i = 0; i < a.size(); i++) {
        std::string v;
        if (a[i] == "-d") del = true;
        else if (take_value(a, i, "-m", "", v)) msg = v;
        else if (a[i] == "--no-deref" || a[i] == "--create-reflog" || a[i] == "-z" || a[i] == "--stdin") {}
        else args.push_back(a[i]);
    }
    if (args.empty()) {
        c.err += "usage: git update-ref [<options>] -d <refname> [<old-val>]\n"
                 "   or: git update-ref [<options>]    <refname> <new-val> [<old-val>]\n";
        return 129;
    }
    c.before_write(gitdir + "/" + args[0]);
    if (del) {
        G<git_reference> r;
        if (git_reference_lookup(r.out(), repo, args[0].c_str()) < 0) return 0;
        return git_reference_delete(r.get()) < 0 ? gfail() : 0;
    }
    if (args.size() < 2) return 129;
    G<git_object> o(rev(args[1]));
    if (!o) return fatal(args[1] + ": not a valid SHA1");
    if (args.size() > 2) {
        G<git_object> old(rev(args[2]));
        G<git_reference> cur, res;
        bool zero = args[2].find_first_not_of('0') == std::string::npos;
        bool exists =
            git_reference_lookup(cur.out(), repo, args[0].c_str()) == 0 && git_reference_resolve(res.out(), cur.get()) == 0;
        if (zero ? exists : (!exists || !old || !git_oid_equal(git_reference_target(res.get()), git_object_id(old.get()))))
            return fatal("cannot lock ref '" + args[0] + "': is at " +
                         (exists ? hex(git_reference_target(res.get())) : std::string("nothing")) + " but expected " + args[2]);
    }
    if (args[0] == "HEAD") {
        G<git_reference> h;
        if (git_reference_lookup(h.out(), repo, "HEAD") == 0 && git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC) {
            G<git_reference> r;
            if (git_reference_create(r.out(), repo, git_reference_symbolic_target(h.get()), git_object_id(o.get()), 1,
                                     msg.empty() ? nullptr : msg.c_str()) < 0)
                return gfail();
            return 0;
        }
        return git_repository_set_head_detached(repo, git_object_id(o.get())) < 0 ? gfail() : 0;
    }
    G<git_reference> r;
    if (git_reference_create(r.out(), repo, args[0].c_str(), git_object_id(o.get()), 1, msg.empty() ? nullptr : msg.c_str()) < 0)
        return gfail();
    return 0;
}

int Git::cmd_hash_object(std::vector<std::string> a) {
    bool write = false, std_in = false, paths_stdin = false;
    std::string type = "blob";
    std::vector<std::string> files;
    for (size_t i = 0; i < a.size(); i++) {
        std::string v;
        if (a[i] == "-w") write = true;
        else if (a[i] == "--stdin") std_in = true;
        else if (a[i] == "--stdin-paths") paths_stdin = true;
        else if (take_value(a, i, "-t", "", v)) type = v;
        else if (a[i] == "--no-filters" || a[i] == "--literally" || starts(a[i], "--path=")) {}
        else files.push_back(a[i]);
    }
    if (write && !open(false)) return 128;
    if (paths_stdin)
        for (auto& l : split(*c.in, '\n'))
            if (!l.empty()) files.push_back(l);
    git_object_t t = git_object_string2type(type.c_str());
    if (t == GIT_OBJECT_INVALID) return fatal("invalid object type \"" + type + "\"");
    auto one = [&](const std::string& data) -> int {
        git_oid id;
        if (write) {
            G<git_odb> odb;
            if (git_repository_odb(odb.out(), repo) < 0 || git_odb_write(&id, odb.get(), data.data(), data.size(), t) < 0)
                return gfail();
        } else if (git_odb_hash(&id, data.data(), data.size(), t) < 0) {
            return gfail();
        }
        c.out += hex(&id) + "\n";
        return 0;
    };
    if (std_in && one(*c.in)) return 128;
    for (auto& f : files) {
        std::string data;
        if (!vfs::read_file(vfs::normalize(cwd, f), data))
            return fatal("could not open '" + f + "' for reading: No such file or directory");
        if (one(data)) return 128;
    }
    return 0;
}

int Git::cmd_write_tree(std::vector<std::string>) {
    if (!open(false)) return 128;
    G<git_index> idx;
    git_oid id;
    if (git_repository_index(idx.out(), repo) < 0 || git_index_write_tree(&id, idx.get()) < 0) return gfail();
    c.out += hex(&id) + "\n";
    return 0;
}

// git commit-tree <tree> [-p <parent>]... [-m <message>]... [-F <file>]...:
// a commit object from a tree; the message from stdin when none is given.
int Git::cmd_commit_tree(std::vector<std::string> a) {
    if (!open(false)) return 128;
    std::string tree_arg, msg;
    bool have_msg = false;
    std::vector<git_oid> parents;
    for (size_t i = 0; i < a.size(); i++) {
        std::string v;
        auto add_msg = [&](const std::string& m) {
            if (!msg.empty()) msg += "\n";
            msg += m;
            if (msg.empty() || msg.back() != '\n') msg += "\n";
            have_msg = true;
        };
        if (take_value(a, i, "-p", "", v)) {
            G<git_object> o(rev(v, GIT_OBJECT_COMMIT));
            if (!o) return fatal("not a valid object name " + v);
            bool dup = false;
            for (auto& p : parents) dup = dup || git_oid_equal(&p, git_object_id(o.get()));
            if (dup) error("duplicate parent " + hex(git_object_id(o.get())) + " ignored");
            else parents.push_back(*git_object_id(o.get()));
        } else if (take_value(a, i, "-m", "", v)) {
            add_msg(v);
        } else if (take_value(a, i, "-F", "", v)) {
            std::string text;
            if (v == "-") text = *c.in;
            else if (!vfs::read_file(vfs::normalize(cwd, v), text)) return fatal("could not read log file '" + v + "'");
            add_msg(text);
        } else if (a[i] == "-S" || starts(a[i], "--gpg-sign") || a[i] == "--no-gpg-sign") {
        } else if (!a[i].empty() && a[i][0] == '-') {
            c.err += "usage: git commit-tree <tree> [(-p <parent>)...]\n";
            return 129;
        } else if (tree_arg.empty()) {
            tree_arg = a[i];
        } else {
            return fatal("must give exactly one tree");
        }
    }
    if (tree_arg.empty()) {
        c.err += "usage: git commit-tree <tree> [(-p <parent>)...]\n";
        return 129;
    }
    G<git_object> t(rev(tree_arg, GIT_OBJECT_TREE));
    if (!t) return fatal("not a valid object name " + tree_arg);
    if (!have_msg) msg = *c.in;
    G<git_signature> author, committer;
    if (!signature(false, author) || !signature(true, committer)) return 128;
    std::vector<G<git_commit>> pc(parents.size());
    std::vector<const git_commit*> pp;
    for (size_t k = 0; k < parents.size(); k++) {
        if (git_commit_lookup(pc[k].out(), repo, &parents[k]) < 0) return gfail();
        pp.push_back(pc[k].get());
    }
    git_oid id;
    if (git_commit_create(&id, repo, nullptr, author.get(), committer.get(), nullptr, msg.c_str(), (git_tree*)t.get(),
                          pp.size(), pp.data()) < 0)
        return gfail();
    c.out += hex(&id) + "\n";
    return 0;
}

int Git::cmd_merge_base(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool is_anc = false, all = false;
    std::vector<std::string> revs;
    for (auto& s : a) {
        if (s == "--is-ancestor") is_anc = true;
        else if (s == "-a" || s == "--all") all = true;
        else if (s == "--octopus" || s == "--independent" || s == "--fork-point") {}
        else revs.push_back(s);
    }
    if (revs.size() < 2) {
        c.err += "usage: git merge-base [-a | --all] <commit> <commit>...\n";
        return 129;
    }
    std::vector<git_oid> ids;
    for (auto& r : revs) {
        G<git_object> o(rev(r, GIT_OBJECT_COMMIT));
        if (!o) return fatal("Not a valid object name " + r);
        ids.push_back(*git_object_id(o.get()));
    }
    if (is_anc) {
        if (git_oid_equal(&ids[0], &ids[1])) return 0;
        return git_graph_descendant_of(repo, &ids[1], &ids[0]) == 1 ? 0 : 1;
    }
    if (all) {
        git_oidarray arr;
        if (git_merge_bases_many(&arr, repo, ids.size(), ids.data()) < 0) return 1;
        for (size_t i = 0; i < arr.count; i++) c.out += hex(&arr.ids[i]) + "\n";
        git_oidarray_dispose(&arr);
        return 0;
    }
    git_oid base;
    if (git_merge_base_many(&base, repo, ids.size(), ids.data()) < 0) return 1;
    c.out += hex(&base) + "\n";
    return 0;
}

int Git::cmd_check_ignore(std::vector<std::string> a) {
    if (!open()) return 128;
    bool quiet = false, verbose = false, non_matching = false, std_in = false;
    std::vector<std::string> paths;
    for (auto& s : a) {
        if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "-v" || s == "--verbose") verbose = true;
        else if (s == "-n" || s == "--non-matching") non_matching = true;
        else if (s == "--stdin") std_in = true;
        else if (s == "--no-index") {}
        else paths.push_back(s);
    }
    if (std_in)
        for (auto& l : split(*c.in, '\n'))
            if (!l.empty()) paths.push_back(l);
    if (paths.empty()) return fatal("no path specified");
    bool any = false;
    std::string out;
    for (auto& p : paths) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        int ign = 0;
        git_ignore_path_is_ignored(&ign, repo, r.c_str());
        if (ign) any = true;
        if (quiet) continue;
        if (ign) out += (verbose ? std::string(".gitignore::\t") : "") + p + "\n";
        else if (non_matching && verbose) out += "::\t" + p + "\n";
    }
    c.out += out;
    return any ? 0 : 1;
}

// ── dispatch ──

static const char* kHelp =
    "usage: git [-v | --version] [-h | --help] [-C <path>] [-c <name>=<value>]\n"
    "           [--exec-path[=<path>]] [--html-path] [--man-path] [--info-path]\n"
    "           [-p | --paginate | -P | --no-pager] [--no-replace-objects] [--bare]\n"
    "           [--git-dir=<path>] [--work-tree=<path>] [--namespace=<name>]\n"
    "           [--config-env=<name>=<envvar>] <command> [<args>]\n"
    "\n"
    "These are common Git commands used in various situations:\n"
    "\n"
    "start a working area (see also: git help tutorial)\n"
    "   clone     Clone a repository into a new directory\n"
    "   init      Create an empty Git repository or reinitialize an existing one\n"
    "\n"
    "work on the current change (see also: git help everyday)\n"
    "   add       Add file contents to the index\n"
    "   mv        Move or rename a file, a directory, or a symlink\n"
    "   restore   Restore working tree files\n"
    "   rm        Remove files from the working tree and from the index\n"
    "\n"
    "examine the history and state (see also: git help revisions)\n"
    "   diff      Show changes between commits, commit and working tree, etc\n"
    "   grep      Print lines matching a pattern\n"
    "   log       Show commit logs\n"
    "   show      Show various types of objects\n"
    "   status    Show the working tree status\n"
    "\n"
    "grow, mark and tweak your common history\n"
    "   branch    List, create, or delete branches\n"
    "   commit    Record changes to the repository\n"
    "   merge     Join two or more development histories together\n"
    "   rebase    Reapply commits on top of another base tip\n"
    "   reset     Reset current HEAD to the specified state\n"
    "   switch    Switch branches\n"
    "   tag       Create, list, delete or verify a tag object signed with GPG\n"
    "\n"
    "collaborate (see also: git help workflows)\n"
    "   fetch     Download objects and refs from another repository\n"
    "   pull      Fetch from and integrate with another repository or a local branch\n"
    "   push      Update remote refs along with associated objects\n"
    "\n"
    "Also: blame, cat-file, checkout, cherry-pick, clean, config, describe, apply,\n"
    "format-patch, hash-object, ls-files, ls-tree, merge-base, reflog, revert,\n"
    "rev-list, rev-parse, shortlog, show-ref, stash, symbolic-ref, update-ref.\n"
    "OpenCodeNX's git runs on libgit2: no hooks, no editor (give messages with -m),\n"
    "no pager.\n";

// git's parse-options takes short options bundled: "-qb x" is "-q -b x",
// "-mfoo" is "-m foo". Each command's short options, without and with a
// value; a bundle with any other letter is left as it is.
static void expand_bundles(const std::string& sub, std::vector<std::string>& a) {
    static const struct {
        const char* cmd;
        const char* flags;
        const char* vals;
    } table[] = {
        {"checkout", "qfmlpt", "bB"}, {"switch", "qfmdt", "cC"}, {"branch", "adDfmMcCrlqvt", "u"},
        {"tag", "adflsv", "mFu"}, {"add", "AfnuvN", ""}, {"rm", "rfnq", ""}, {"mv", "fnkv", ""},
        {"clean", "dfnxXqi", "e"}, {"stash", "kpuaq", "m"}, {"merge", "qvn", "msFX"},
        {"cherry-pick", "nexs", "m"}, {"revert", "nes", "m"}, {"push", "fuqvnd", "o"},
        {"pull", "qvr", "sX"}, {"fetch", "qvfpPta", "j"}, {"clone", "qvnls", "bocuj"},
        {"shortlog", "nsec", ""}, {"status", "sbvz", ""}, {"ls-files", "cdmoiskutvz", "xX"},
        {"rebase", "iqvfkn", "xsX"}, {"restore", "qpWS", "s"}, {"reset", "qp", ""},
        {"describe", "", ""}, {"remote", "v", ""}, {"count-objects", "vH", ""}, {"prune", "nv", ""},
        {"repack", "aAdqnlfFbk", ""}, {"prune-packed", "nq", ""},
    };
    const char *flags = nullptr, *vals = nullptr;
    for (auto& t : table)
        if (sub == t.cmd) flags = t.flags, vals = t.vals;
    if (!flags) return;
    std::vector<std::string> out;
    bool value_next = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (s == "--") {
            out.insert(out.end(), a.begin() + (long)i, a.end());
            break;
        }
        if (value_next || s.size() < 3 || s[0] != '-' || s[1] == '-') {
            value_next = false;
            out.push_back(s);
            // A lone value option takes the next word, whatever it is.
            value_next = s.size() == 2 && s[0] == '-' && strchr(vals, s[1]);
            continue;
        }
        std::vector<std::string> parts;
        bool ok = true, takes = false;
        for (size_t k = 1; k < s.size(); k++) {
            char ch = s[k];
            if (strchr(vals, ch)) {
                parts.push_back(std::string("-") + ch);
                if (k + 1 < s.size()) parts.push_back(s.substr(k + 1));
                else takes = true;
                break;
            }
            if (!strchr(flags, ch)) {
                ok = false;
                break;
            }
            parts.push_back(std::string("-") + ch);
        }
        if (!ok) {
            out.push_back(s);
            continue;
        }
        out.insert(out.end(), parts.begin(), parts.end());
        value_next = takes;
    }
    a = out;
}

int Git::run() {
    std::vector<std::string> a(c.args.begin() + 1, c.args.end());
    size_t i = 0;
    for (; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s == "-C") {
            if (i + 1 >= a.size()) {
                c.err += "error: no directory given for -C\n\n";
                return 129;
            }
            std::string d = a[++i];
            if (!d.empty()) {
                cwd = vfs::normalize(cwd, d);
                if (!vfs::is_dir(cwd)) return fatal("cannot change to '" + d + "': No such file or directory");
            }
        } else if (s == "-c") {
            if (i + 1 >= a.size()) {
                c.err += "error: -c expects a configuration string\n";
                return 129;
            }
            std::string kv = a[++i];
            if (kv.find('=') == std::string::npos) kv += "=true";
            // git's names: the section and the key in lower case, a
            // subsection as typed ("push.autoSetupRemote" is push.autosetupremote).
            size_t eq = kv.find('='), d1 = kv.find('.'), d2 = kv.rfind('.', eq);
            if (d1 != std::string::npos && d1 < eq) {
                for (size_t k = 0; k < d1; k++) kv[k] = (char)tolower((unsigned char)kv[k]);
                for (size_t k = d2 + 1; k < eq; k++) kv[k] = (char)tolower((unsigned char)kv[k]);
            }
            overrides.push_back(kv);
        } else if (take_value(a, i, "", "--git-dir", v)) {
            git_dir_opt = v;
        } else if (take_value(a, i, "", "--work-tree", v)) {
            work_tree_opt = v;
        } else if (s == "--no-pager" || s == "-P" || s == "-p" || s == "--paginate" || s == "--no-replace-objects" ||
                   s == "--literal-pathspecs" || s == "--no-optional-locks" || s == "--no-advice") {
        } else if (starts(s, "--namespace") || starts(s, "--config-env") || starts(s, "--exec-path")) {
        } else if (s == "--bare") {
            git_dir_opt = ".";
        } else if (s == "--version" || s == "-v") {
            c.out += std::string("OpenCodeNX git, libgit2 ") + LIBGIT2_VERSION + "\n";
            return 0;
        } else if (s == "--help" || s == "-h") {
            c.out += kHelp;
            return 0;
        } else if (s == "--html-path" || s == "--man-path" || s == "--info-path") {
            return 0;
        } else if (!s.empty() && s[0] == '-') {
            std::string h = kHelp;
            c.err += "unknown option: " + s + "\n" + h.substr(0, h.find("\n\n") + 1);
            return 129;
        } else {
            break;
        }
    }
    if (i >= a.size()) {
        c.out += kHelp;
        return 1;
    }
    std::string sub = a[i];
    std::vector<std::string> args(a.begin() + i + 1, a.end());
    static const std::set<std::string> known = {
        "init", "status", "add", "stage", "rm", "mv", "commit", "log", "show", "diff", "branch", "checkout",
        "switch", "restore", "reset", "tag", "config", "rev-parse", "ls-files", "ls-tree", "cat-file", "stash",
        "merge", "clean", "blame", "annotate", "cherry-pick", "revert", "describe", "rev-list", "reflog",
        "show-ref", "symbolic-ref", "update-ref", "hash-object", "shortlog", "apply", "grep", "count-objects",
        "write-tree", "commit-tree", "merge-base", "check-ignore", "version", "help", "whatchanged", "format-patch",
        "clone", "fetch", "pull", "push", "remote", "ls-remote", "rebase", "submodule", "archive", "gc", "for-each-ref",
        "prune", "fsck", "maintenance", "worktree", "bisect", "notes", "am", "send-email", "lfs", "credential",
        "repack", "prune-packed", "pack-refs", "commit-graph"};
    // Aliases (alias.<name>) that run another git command.
    for (int depth = 0; depth < 8 && !known.count(sub); depth++) {
        git_repository* r = nullptr;
        if (git_repository_open_ext(&r, gp(cwd).c_str(), 0, nullptr) == 0) {
            git_repository_free(r);
            if (!repo) open(false);
        }
        std::string al = cfg_str("alias." + sub);
        if (al.empty()) break;
        if (al[0] == '!')
            return fatal("alias '" + sub + "' runs a shell command, which OpenCodeNX's git can't: run it yourself");
        std::vector<std::string> words = split_ws(al);
        if (words.empty()) break;
        sub = words[0];
        args.insert(args.begin(), words.begin() + 1, words.end());
    }
    if (sub == "version") {
        c.out += std::string("OpenCodeNX git, libgit2 ") + LIBGIT2_VERSION + "\n";
        return 0;
    }
    if (sub == "help") {
        c.out += kHelp;
        return 0;
    }
    if (!args.empty() && (args[0] == "-h" || args[0] == "--help") && sub != "rebase" && sub != "archive" && sub != "submodule" &&
        sub != "for-each-ref" && sub != "worktree" && sub != "bisect" && sub != "notes") {
        c.out += "usage: git " + sub + " [<options>]\n(see `git help`; options follow git 2.43's)\n";
        return 129;
    }
    expand_bundles(sub, args);
    if (sub == "init") return cmd_init(args);
    if (sub == "status") return cmd_status(args);
    if (sub == "add" || sub == "stage") return cmd_add(args);
    if (sub == "rm") return cmd_rm(args);
    if (sub == "mv") return cmd_mv(args);
    if (sub == "commit") return cmd_commit(args);
    if (sub == "whatchanged") {
        // git log with the raw diff (unless another kind is asked for).
        bool fmt = false;
        for (auto& x : args)
            if (x == "-p" || x == "--patch" || x == "--stat" || x == "--numstat" || x == "--shortstat" ||
                x == "--name-only" || x == "--name-status" || x == "-s" || x == "--no-patch")
                fmt = true;
        if (!fmt) args.insert(args.begin(), "--raw");
        return cmd_log(args, false);
    }
    if (sub == "log") return cmd_log(args, false);
    if (sub == "show") return cmd_log(args, true);
    if (sub == "diff") return cmd_diff(args);
    if (sub == "branch") return cmd_branch(args);
    if (sub == "checkout") return cmd_checkout(args, false);
    if (sub == "switch") return cmd_checkout(args, true);
    if (sub == "restore") return cmd_restore(args);
    if (sub == "reset") return cmd_reset(args);
    if (sub == "tag") return cmd_tag(args);
    if (sub == "config") return cmd_config(args);
    if (sub == "rev-parse") return cmd_rev_parse(args);
    if (sub == "ls-files") return cmd_ls_files(args);
    if (sub == "ls-tree") return cmd_ls_tree(args);
    if (sub == "cat-file") return cmd_cat_file(args);
    if (sub == "stash") return cmd_stash(args);
    if (sub == "merge") return cmd_merge(args);
    if (sub == "clean") return cmd_clean(args);
    if (sub == "blame" || sub == "annotate") return cmd_blame(args);
    if (sub == "cherry-pick") return cmd_pick(args, false);
    if (sub == "rebase") return cmd_rebase(args);
    if (sub == "archive") return cmd_archive(args);
    if (sub == "submodule") return cmd_submodule(args);
    if (sub == "revert") return cmd_pick(args, true);
    if (sub == "describe") return cmd_describe(args);
    if (sub == "rev-list") return cmd_rev_list(args);
    if (sub == "reflog") return cmd_reflog(args);
    if (sub == "show-ref") return cmd_show_ref(args);
    if (sub == "symbolic-ref") return cmd_symbolic_ref(args);
    if (sub == "update-ref") return cmd_update_ref(args);
    if (sub == "hash-object") return cmd_hash_object(args);
    if (sub == "shortlog") return cmd_shortlog(args);
    if (sub == "apply") return cmd_apply(args);
    if (sub == "grep") return cmd_grep(args);
    if (sub == "count-objects") return cmd_count_objects(args);
    if (sub == "write-tree") return cmd_write_tree(args);
    if (sub == "commit-tree") return cmd_commit_tree(args);
    if (sub == "merge-base") return cmd_merge_base(args);
    if (sub == "check-ignore") return cmd_check_ignore(args);
    if (sub == "format-patch") return cmd_format_patch(args);
    if (sub == "for-each-ref") return cmd_for_each_ref(args);
    if (sub == "worktree") return cmd_worktree(args);
    if (sub == "bisect") return cmd_bisect(args);
    if (sub == "notes") return cmd_notes(args);
    if (sub == "am") return cmd_am(args);
    if (sub == "clone") return cmd_clone(args);
    if (sub == "fetch") return cmd_fetch(args);
    if (sub == "pull") return cmd_pull(args);
    if (sub == "push") return cmd_push(args);
    if (sub == "remote") return cmd_remote(args);
    if (sub == "ls-remote") return cmd_ls_remote(args);
    if (sub == "gc") return cmd_gc(args);
    if (sub == "prune") return cmd_prune(args);
    if (sub == "prune-packed") return cmd_prune_packed(args);
    if (sub == "repack") return cmd_repack(args);
    if (sub == "pack-refs") return cmd_pack_refs(args);
    if (sub == "fsck") return cmd_fsck(args);
    if (sub == "maintenance") return cmd_maintenance(args);
    if (sub == "commit-graph") return cmd_commit_graph(args);
    if (known.count(sub)) return fatal("'git " + sub + "' is not available in OpenCodeNX's git yet");
    c.err += "git: '" + sub + "' is not a git command. See 'git --help'.\n";
    return 1;
}

// ── For the explorer and the WebUI's Files tab ──

namespace {

std::string to_gpath(const std::string& v) {
    std::string r = vfs::real(v);
#ifdef __SWITCH__
    if (r.compare(0, 5, "sdmc:") == 0) r.erase(0, 5);
#endif
    return r;
}

std::string to_vpath(std::string g) {
    while (g.size() > 1 && g.back() == '/') g.pop_back();
#ifndef __SWITCH__
    const std::string& root = vfs::root();
    if (!root.empty() && g.compare(0, root.size(), root) == 0 && (g.size() == root.size() || g[root.size()] == '/'))
        return g.size() == root.size() ? "/" : g.substr(root.size());
#endif
    return g;
}

// The repository whose work tree holds vdir, and that work tree (virtual).
bool open_work(const std::string& vdir, G<git_repository>& repo, std::string& work) {
    lib_init();
    if (git_repository_open_ext(repo.out(), to_gpath(vdir).c_str(), 0, nullptr) != 0) return false;
    const char* wd = git_repository_workdir(repo.get());
    if (!wd) return false;
    work = to_vpath(wd);
    return true;
}

}   // namespace

bool work_status(const std::string& vdir, std::vector<WorkFile>& out, std::string* workdir, bool lines) {
    G<git_repository> repo;
    std::string work;
    if (!open_work(vdir, repo, work)) return false;
    if (workdir) *workdir = work;
    // As `git diff HEAD` with the untracked files: what differs from the
    // last commit, staged or not.
    G<git_object> head;
    G<git_tree> tree;
    if (git_revparse_single(head.out(), repo.get(), "HEAD^{tree}") == 0) tree = G<git_tree>((git_tree*)head.release());
    git_diff_options o = GIT_DIFF_OPTIONS_INIT;
    o.flags = GIT_DIFF_INCLUDE_UNTRACKED | GIT_DIFF_RECURSE_UNTRACKED_DIRS | (lines ? GIT_DIFF_SHOW_UNTRACKED_CONTENT : 0);
    G<git_diff> d;
    if (git_diff_tree_to_workdir_with_index(d.out(), repo.get(), tree.get(), &o) != 0) return false;
    size_t n = git_diff_num_deltas(d.get());
    std::string base = work == "/" ? "" : work;
    for (size_t i = 0; i < n; i++) {
        const git_diff_delta* dl = git_diff_get_delta(d.get(), i);
        WorkFile f;
        f.status = dl->status == GIT_DELTA_ADDED || dl->status == GIT_DELTA_UNTRACKED ? 'A'
                   : dl->status == GIT_DELTA_DELETED                                   ? 'D'
                                                                                        : 'M';
        f.path = base + "/" + (dl->status == GIT_DELTA_DELETED ? dl->old_file.path : dl->new_file.path);
        // Lines added and removed, for a few thousand files at most.
        if (lines && i < 2000) {
            G<git_patch> p;
            size_t ctx = 0;
            if (git_patch_from_diff(p.out(), d.get(), i) == 0 && p)
                git_patch_line_stats(&ctx, &f.added, &f.removed, p.get());
        }
        out.push_back(std::move(f));
    }
    return true;
}

std::vector<bool> ignored_paths(const std::vector<std::string>& vpaths) {
    std::vector<bool> out(vpaths.size(), false);
    if (vpaths.empty()) return out;
    G<git_repository> repo;
    std::string work;
    std::string dir = vpaths[0].substr(0, vpaths[0].rfind('/'));
    if (!open_work(dir.empty() ? "/" : dir, repo, work)) return out;
    std::string base = work == "/" ? "/" : work + "/";
    for (size_t i = 0; i < vpaths.size(); i++) {
        const std::string& p = vpaths[i];
        if (p.compare(0, base.size(), base) != 0) continue;
        std::string rel = p.substr(base.size());
        if (rel.empty() || rel == ".git" || rel.compare(0, 5, ".git/") == 0) continue;
        int ign = 0;
        if (git_ignore_path_is_ignored(&ign, repo.get(), rel.c_str()) == 0) out[i] = ign != 0;
    }
    return out;
}

}   // namespace git

int c_git(Cmd& c) {
    git::lib_init();
    git::Git g(c);
    return g.run();
}

void git_builtins(std::map<std::string, Builtin>& m) { m["git"] = c_git; }

void git_help(std::map<std::string, std::string>& h) {
    h["git"] = "git <command> — Git on libgit2: init, clone, status, add, commit, log, diff, show, branch, switch, "
               "merge, fetch, pull, push, remote, stash, tag, reset, restore, blame, grep, cherry-pick, revert...";
}

}   // namespace oc::nxsh
