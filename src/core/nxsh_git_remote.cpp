// nxsh_git_remote.cpp — git's commands that talk to other repositories:
// clone, fetch, pull, push, remote and ls-remote, as git 2.43 prints them.
//
// libgit2 moves the objects: local paths and file:// through its local
// transport, http(s):// on Mbed TLS, git://, and ssh:// (and host:path)
// through the SSH client that ssh and scp use, so ~/.ssh/config,
// known_hosts and the keys work the same. The refs are worked out here, the
// way git does it: what a fetch updates and prints, FETCH_HEAD, the tags it
// follows and the refs it prunes, push's fast-forward checks and what it
// reports, and a local repository's receive.denyCurrentBranch.
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"

#include <fnmatch.h>
#include <git2/sys/errors.h>
#include <git2/sys/transport.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cctype>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "nxsh_cmd.hpp"
#include "nxsh_ssh.hpp"
#include "util.hpp"
#include "vfs.hpp"

// libgit2's *_OPTIONS_INIT leave the fields they don't name zero, on purpose.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

// In libgit2's smart transport (OpenCodeNX's change): ask the server for no
// progress when nobody watches.
extern "C" int git_oc_no_progress;

namespace oc::nxsh::git {

namespace {

const char* kNoRepo =
    "Could not read from remote repository.\n\n"
    "Please make sure you have the correct access rights\n"
    "and the repository exists.";

bool starts(const std::string& s, const std::string& p) { return s.compare(0, p.size(), p) == 0; }
bool ends(const std::string& s, const std::string& p) {
    return s.size() >= p.size() && s.compare(s.size() - p.size(), p.size(), p) == 0;
}

std::vector<std::string> words(const std::string& s) {
    std::vector<std::string> out;
    for (const std::string& w : split(s, ' ', false))
        for (const std::string& x : split(w, '\t', false)) out.push_back(x);
    return out;
}

std::string pad(const std::string& s, size_t w) { return s.size() >= w ? s : s + std::string(w - s.size(), ' '); }

// refs/heads/x, refs/tags/x and refs/remotes/x as git shows them: x.
std::string pretty(const std::string& name) {
    for (const char* p : {"refs/heads/", "refs/tags/", "refs/remotes/"})
        if (starts(name, p)) return name.substr(strlen(p));
    return name;
}

// ── URLs ──

bool is_url(const std::string& s) {
    size_t p = s.find("://");
    if (p == std::string::npos || p == 0) return false;
    for (size_t i = 0; i < p; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '+' && s[i] != '-' && s[i] != '.') return false;
    return true;
}

bool is_file_url(const std::string& s) { return to_lower(s.substr(0, 7)) == "file://"; }

// git's url_is_local_not_ssh: a path (or file://), not host:path.
bool is_local(const std::string& s) {
    if (is_url(s)) return is_file_url(s);
    size_t colon = s.find(':'), slash = s.find('/');
    return colon == std::string::npos || (slash != std::string::npos && slash < colon);
}

// transport_anonymize_url: the URL without "user:password@".
std::string anonymize(const std::string& url) {
    size_t at = url.find('@');
    if (is_local(url) || at == std::string::npos) return url;
    std::string anon = url.substr(at + 1);
    size_t sp = url.find("://"), prefix = 0;
    if (sp == std::string::npos) {
        if (anon.find(':') == std::string::npos) return url;
    } else {
        if (!is_url(url)) return url;
        size_t slash = url.find('/', sp + 3);
        if (slash != std::string::npos && slash < at) return url;
        prefix = sp + 3;
    }
    return url.substr(0, prefix) + anon;
}

// The URL in fetch's "From" line and FETCH_HEAD: no trailing "/" or ".git".
std::string fetch_url_text(const std::string& raw) {
    std::string u = anonymize(raw);
    int i = (int)u.size() - 1;
    while (i >= 0 && u[i] == '/') i--;
    size_t len = (size_t)(i + 1);
    if (4 < i && u.compare((size_t)i - 3, 4, ".git") == 0) len = (size_t)i - 3;
    return u.substr(0, len);
}

std::string percent_decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)strtol(s.substr(i + 1, 2).c_str(), nullptr, 16);
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

// A local path or file:// URL as a virtual path.
std::string local_vpath(const std::string& url, const std::string& base) {
    std::string p = url;
    if (is_file_url(p)) {
        p = percent_decode(p.substr(7));
        if (!p.empty() && p[0] != '/') {   // file://host/path
            size_t s = p.find('/');
            p = s == std::string::npos ? "/" : p.substr(s);
        }
    }
    return vfs::normalize(base, p);
}

// A repository's git folder from a path, with git's suffixes; "" if none.
std::string find_repo_dir(const std::string& v) {
    static const char* suffix[] = {"/.git", "", ".git/.git", ".git"};
    for (const char* s : suffix) {
        std::string p = v == "/" && *s == '/' ? std::string(s) : v + s;
        if (vfs::is_dir(p) && vfs::is_file(p + "/HEAD") && vfs::is_dir(p + "/objects") && vfs::is_dir(p + "/refs"))
            return p;
    }
    return "";
}

// "https://host" (git's credential prompts name the server so).
std::string scheme_host(const std::string& url) {
    size_t sp = url.find("://");
    if (sp == std::string::npos) return url;
    size_t end = url.find('/', sp + 3);
    std::string hp = url.substr(sp + 3, end == std::string::npos ? std::string::npos : end - sp - 3);
    size_t at = hp.rfind('@');
    if (at != std::string::npos) hp = hp.substr(at + 1);
    return url.substr(0, sp + 3) + hp;
}

// ── config ──

std::vector<std::string> cfg_all(Git& g, const std::string& key) {
    std::vector<std::string> out;
    G<git_config> s = g.cfg_snapshot();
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

// The repository's own config file (.git/config), to write to.
G<git_config> local_cfg(Git& g, git_repository* repo) {
    G<git_config> all, lvl;
    if (git_repository_config(all.out(), repo) == 0) git_config_open_level(lvl.out(), all.get(), GIT_CONFIG_LEVEL_LOCAL);
    return lvl;
}

// The folder relative URLs are taken from: the top of the work tree (git
// runs there), or the git folder of a bare repository.
std::string base_dir(Git& g) { return !g.workdir.empty() ? g.workdir : !g.gitdir.empty() ? g.gitdir : g.cwd; }

bool remote_exists(Git& g, const std::string& name) {
    if (!g.repo || name.empty()) return false;
    G<git_remote> r;
    return git_remote_lookup(r.out(), g.repo, name.c_str()) == 0;
}

// The current branch's remote, else "origin".
std::string default_remote(Git& g) {
    std::string cur = g.repo ? g.head_name() : "";
    std::string r = cur.empty() ? "" : g.cfg_str("branch." + cur + ".remote");
    return r.empty() ? "origin" : r;
}

// A repository outside which some commands still work (ls-remote, clone):
// open it if there is one, quietly.
bool try_open(Git& g) {
    if (g.repo) return true;
    git_repository* r = nullptr;
    std::string gd = g.c.sh->get("GIT_DIR");
    if (gd.empty() && git_repository_open_ext(&r, g.gp(g.cwd).c_str(), 0, nullptr) < 0) return false;
    if (r) git_repository_free(r);
    std::string keep = g.c.err;
    bool ok = g.open(false);
    if (!ok) g.c.err = keep;
    return ok;
}

// ── refs ──

bool set_ref(Git& g, const std::string& name, const git_oid& id, const std::string& msg) {
    g.c.before_write(g.gitdir + "/" + name);
    g.c.before_write(g.gitdir + "/logs/" + name);
    G<git_reference> r;
    return git_reference_create(r.out(), g.repo, name.c_str(), &id, 1, msg.c_str()) == 0;
}

bool del_ref(Git& g, const std::string& name) {
    g.c.before_write(g.gitdir + "/" + name);
    g.c.before_write(g.gitdir + "/logs/" + name);
    if (vfs::exists(g.commondir + "/packed-refs")) g.c.before_write(g.commondir + "/packed-refs");
    G<git_reference> r;
    if (git_reference_lookup(r.out(), g.repo, name.c_str()) < 0) return true;
    return git_reference_delete(r.get()) == 0;
}

bool ref_id(Git& g, const std::string& name, git_oid& out) {
    return git_reference_name_to_id(&out, g.repo, name.c_str()) == 0;
}

bool has_object(Git& g, const git_oid& id) {
    G<git_odb> odb;
    return git_repository_odb(odb.out(), g.repo) == 0 && git_odb_exists(odb.get(), &id);
}

bool peel_commit(Git& g, const git_oid& id, git_oid& out) {
    G<git_object> o, c;
    if (git_object_lookup(o.out(), g.repo, &id, GIT_OBJECT_ANY) < 0) return false;
    if (git_object_peel(c.out(), o.get(), GIT_OBJECT_COMMIT) < 0) return false;
    out = *git_object_id(c.get());
    return true;
}

// a is b, or an ancestor of it.
bool ancestor_of(Git& g, const git_oid& a, const git_oid& b) {
    return git_oid_equal(&a, &b) || git_graph_descendant_of(g.repo, &b, &a) == 1;
}

// Every ref's name, with symbolic ones marked.
std::vector<std::pair<std::string, bool>> all_refs(git_repository* repo) {
    std::vector<std::pair<std::string, bool>> out;
    G<git_reference_iterator> it;
    if (git_reference_iterator_new(it.out(), repo) < 0) return out;
    git_reference* r = nullptr;
    while (git_reference_next(&r, it.get()) == 0) {
        out.push_back({git_reference_name(r), git_reference_type(r) == GIT_REFERENCE_SYMBOLIC});
        git_reference_free(r);
    }
    std::sort(out.begin(), out.end());
    return out;
}

// ── refspecs ──

struct Spec {
    std::string src, dst;
    bool force = false, neg = false;
};

Spec parse_spec(std::string s) {
    Spec sp;
    if (!s.empty() && s[0] == '+') {
        sp.force = true;
        s.erase(0, 1);
    }
    if (!s.empty() && s[0] == '^') {
        sp.neg = true;
        s.erase(0, 1);
    }
    size_t c = s.find(':');
    if (c == std::string::npos) {
        sp.src = s;
    } else {
        sp.src = s.substr(0, c);
        sp.dst = s.substr(c + 1);
    }
    return sp;
}

bool is_pattern(const std::string& s) { return s.find('*') != std::string::npos; }

bool pat_match(const std::string& pat, const std::string& name, std::string& star) {
    size_t st = pat.find('*');
    if (st == std::string::npos) return false;
    std::string pre = pat.substr(0, st), suf = pat.substr(st + 1);
    if (name.size() < pre.size() + suf.size() || !starts(name, pre) || !ends(name, suf)) return false;
    star = name.substr(pre.size(), name.size() - pre.size() - suf.size());
    return true;
}

std::string pat_apply(const std::string& pat, const std::string& star) {
    size_t st = pat.find('*');
    return st == std::string::npos ? pat : pat.substr(0, st) + star + pat.substr(st + 1);
}

// git's ref_rev_parse_rules: how well a short name matches a full one (0: not).
int name_score(const std::string& abbrev, const std::string& full) {
    static const char* rules[] = {"", "refs/", "refs/tags/", "refs/heads/", "refs/remotes/"};
    for (int i = 0; i < 5; i++)
        if (full == rules[i] + abbrev) return 6 - i;
    if (full == "refs/remotes/" + abbrev + "/HEAD") return 1;
    return 0;
}

// A fetch's destination as git takes it: "tmp" is refs/heads/tmp.
std::string local_ref_name(const std::string& dst) {
    if (dst.empty() || starts(dst, "refs/")) return dst;
    if (starts(dst, "heads/") || starts(dst, "tags/") || starts(dst, "remotes/")) return "refs/" + dst;
    return "refs/heads/" + dst;
}

// ── the remote's refs ──

struct RHead {
    std::string name, symref;
    git_oid id{};
};

// ── a connection ──

struct Link {
    Git& g;
    G<git_remote> r;
    std::string name;        // the configured remote, "" for a URL
    std::string url;         // as written: messages, FETCH_HEAD, reflogs
    std::string lib;         // what libgit2 is given
    bool local = false, ssh = false;
    std::string local_git;   // a local repository's git folder
    std::vector<RHead> heads;
    bool progress = false;   // a person watches: progress lines
    // What the callbacks saw.
    int cred_tries = 0;
    bool auth_failed = false, need_user = false, cert_failed = false;
    std::string cred_user;
    std::string side;        // remote text not yet ended by \n or \r
    int pct[3] = {-1, -1, -1};
    std::map<std::string, std::string> pushed;   // ref → the remote's error ("" ok)
    std::string proxy;
    std::chrono::steady_clock::time_point t0;   // when the connection was tried
    explicit Link(Git& x) : g(x) {}
    const RHead* head(const std::string& n) const {
        for (auto& h : heads)
            if (h.name == n) return &h;
        return nullptr;
    }
};

thread_local Git* t_git = nullptr;   // the git command on this thread (the SSH transport)

// Text for stderr now, after what is waiting there.
void say(Git& g, const std::string& s) {
    if (!g.c.err.empty()) {
        live_err(g.c, g.c.err);
        g.c.err.clear();
    }
    live_err(g.c, s);
}

// ── ssh:// on the SSH client ssh and scp use ──

struct SshSub;

struct SshStream {
    git_smart_subtransport_stream parent;
    SshSub* sub;
    LIBSSH2_CHANNEL* ch;
};

struct SshSub {
    git_smart_subtransport parent;
    git_transport* owner;
    ssh::Client* cl;
    SshStream* stream;
};

std::string sq(const std::string& s) {
    std::string o = "'";
    for (char ch : s) o += ch == '\'' ? std::string("'\\''") : std::string(1, ch);
    return o + "'";
}

void ssh_drain(SshStream* st) {
    char buf[4096];
    for (;;) {
        ssize_t e = libssh2_channel_read_stderr(st->ch, buf, sizeof buf);
        if (e <= 0) break;
        if (t_git) say(*t_git, std::string(buf, (size_t)e));
    }
}

int ssh_fail(const std::string& msg) {
    git_error_set_str(GIT_ERROR_NET, msg.c_str());
    return -1;
}

int ssh_stop() {
    if (t_git) t_git->pending = std::current_exception();
    return ssh_fail("interrupted");
}

int ssh_read(git_smart_subtransport_stream* s, char* buf, size_t size, size_t* got) {
    SshStream* st = (SshStream*)s;
    *got = 0;
    try {
        for (;;) {
            ssize_t n = libssh2_channel_read(st->ch, buf, size);
            ssh_drain(st);
            if (n > 0) {
                *got = (size_t)n;
                return 0;
            }
            if (n < 0 && n != LIBSSH2_ERROR_EAGAIN) return ssh_fail(st->sub->cl->last_error());
            if (n == 0 && libssh2_channel_eof(st->ch)) return 0;
            st->sub->cl->wait_socket(1000);
        }
    } catch (...) {
        return ssh_stop();
    }
}

int ssh_write(git_smart_subtransport_stream* s, const char* buf, size_t len) {
    SshStream* st = (SshStream*)s;
    try {
        size_t sent = 0;
        while (sent < len) {
            ssize_t w = st->sub->cl->call([&] { return libssh2_channel_write(st->ch, buf + sent, len - sent); });
            if (w < 0) return ssh_fail(st->sub->cl->last_error());
            sent += (size_t)w;
            ssh_drain(st);
        }
        return 0;
    } catch (...) {
        return ssh_stop();
    }
}

void ssh_stream_free(git_smart_subtransport_stream* s) {
    SshStream* st = (SshStream*)s;
    if (!st) return;
    try {
        if (st->ch) {
            ssh_drain(st);
            st->sub->cl->call([&] { return libssh2_channel_close(st->ch); });
            libssh2_channel_free(st->ch);
        }
    } catch (...) {
    }
    if (st->sub && st->sub->stream == st) st->sub->stream = nullptr;
    delete st;
}

// core.sshCommand / GIT_SSH_COMMAND: the options of "ssh ..." we can follow.
ssh::Settings ssh_settings(Git& g) {
    ssh::Settings st;
    std::string cmd = g.c.sh->get("GIT_SSH_COMMAND");
    if (cmd.empty()) cmd = g.cfg_str("core.sshcommand");
    std::vector<std::string> w = words(cmd);
    for (size_t i = 1; i < w.size(); i++) {
        std::string v, err;
        auto val = [&]() {
            if (w[i].size() > 2) {
                v = w[i].substr(2);
                return true;
            }
            if (i + 1 < w.size()) {
                v = w[++i];
                return true;
            }
            return false;
        };
        if (starts(w[i], "-i") && val()) ssh::parse_option(st.cfg, "IdentityFile=" + v, err);
        else if (starts(w[i], "-o") && val()) ssh::parse_option(st.cfg, v, err);
        else if (starts(w[i], "-p") && val()) ssh::parse_option(st.cfg, "Port=" + v, err);
        else if (starts(w[i], "-l") && val()) ssh::parse_option(st.cfg, "User=" + v, err);
        else if (starts(w[i], "-F") && val()) st.config_file = v;
        else if (w[i] == "-v") st.verbose++;
        else if (w[i] == "-q") st.quiet = true;
    }
    return st;
}

int ssh_action(git_smart_subtransport_stream** out, git_smart_subtransport* s, const char* url_c,
               git_smart_service_t action) {
    SshSub* sub = (SshSub*)s;
    if (action == GIT_SERVICE_UPLOADPACK || action == GIT_SERVICE_RECEIVEPACK) {
        if (sub->stream) {
            *out = &sub->stream->parent;
            return 0;
        }
        return ssh_fail("the remote's refs were not listed first");
    }
    Git* g = t_git;
    if (!g) return ssh_fail("ssh is only for git's commands");
    // ssh://[user@]host[:port]/path, git+ssh://..., or [user@]host:path.
    std::string url = url_c;
    for (const char* p : {"git+ssh://", "ssh+git://"})
        if (to_lower(url.substr(0, strlen(p))) == p) url = "ssh://" + url.substr(strlen(p));
    ssh::Dest d;
    std::string path;
    if (to_lower(url.substr(0, 6)) == "ssh://") {
        if (!ssh::parse_uri(url, "ssh", d)) return ssh_fail("bad ssh URL: " + url);
        // git's path: all after the host, from its "/" ("/~user/x" is "~user/x").
        size_t ps = url.find('/', 6);
        path = ps == std::string::npos ? "/" : url.substr(ps);
        if (starts(path, "/~")) path = path.substr(1);
    } else {
        if (!ssh::parse_remote(url, d)) return ssh_fail("bad ssh URL: " + url);
        path = d.path;
    }
    std::string cmd = std::string(action == GIT_SERVICE_UPLOADPACK_LS ? "git-upload-pack " : "git-receive-pack ") +
                      sq(percent_decode(path));
    try {
        if (!sub->cl) {
            sub->cl = new ssh::Client(g->c, ssh_settings(*g));
            if (!sub->cl->configure(d.host, d.user, d.port) || !sub->cl->open()) return ssh_fail("ssh failed");
        }
        LIBSSH2_CHANNEL* ch = sub->cl->channel();
        if (!ch) return ssh_fail("ssh failed");
        int rc = sub->cl->call(
            [&] { return libssh2_channel_process_startup(ch, "exec", 4, cmd.c_str(), (unsigned)cmd.size()); });
        if (rc) {
            libssh2_channel_free(ch);
            sub->cl->error("exec request failed on channel 0");
            return ssh_fail("ssh failed");
        }
        SshStream* st = new SshStream{};
        st->parent.subtransport = &sub->parent;
        st->parent.read = ssh_read;
        st->parent.write = ssh_write;
        st->parent.free = ssh_stream_free;
        st->sub = sub;
        st->ch = ch;
        if (sub->stream) ssh_stream_free(&sub->stream->parent);
        sub->stream = st;
        *out = &st->parent;
        return 0;
    } catch (...) {
        return ssh_stop();
    }
}

int ssh_close(git_smart_subtransport* s) {
    SshSub* sub = (SshSub*)s;
    if (sub->stream) ssh_stream_free(&sub->stream->parent);
    sub->stream = nullptr;
    return 0;
}

void ssh_free(git_smart_subtransport* s) {
    SshSub* sub = (SshSub*)s;
    ssh_close(s);
    try {
        delete sub->cl;
    } catch (...) {
    }
    delete sub;
}

int ssh_subtransport(git_smart_subtransport** out, git_transport* owner, void*) {
    SshSub* sub = new SshSub{};
    sub->parent.action = ssh_action;
    sub->parent.close = ssh_close;
    sub->parent.free = ssh_free;
    sub->owner = owner;
    *out = &sub->parent;
    return 0;
}

int ssh_transport(git_transport** out, git_remote* owner, void*) {
    static git_smart_subtransport_definition def = {ssh_subtransport, 0, nullptr};
    return git_transport_smart(out, owner, &def);
}

void register_ssh() {
    static std::once_flag once;
    std::call_once(once, [] {
        // libgit2 adds the "://" itself.
        for (const char* p : {"ssh", "ssh+git", "git+ssh"}) git_transport_register(p, ssh_transport, nullptr);
    });
}

// ── credentials ──

// git-credential-store's files: "https://user:password@host[/path]" lines.
bool stored_credential(Git& g, const std::string& url, const std::string& want_user, std::string& user,
                       std::string& pass) {
    std::vector<std::string> files;
    bool store = false;
    for (const std::string& h : cfg_all(g, "credential.helper")) {
        std::vector<std::string> w = words(h);
        if (w.empty()) {
            store = false;   // an empty helper resets the list
            files.clear();
            continue;
        }
        if (w[0] != "store") continue;
        store = true;
        for (size_t i = 1; i < w.size(); i++) {
            if (starts(w[i], "--file=")) files.push_back(w[i].substr(7));
            else if (w[i] == "--file" && i + 1 < w.size()) files.push_back(w[++i]);
        }
    }
    if (!store) return false;
    std::string home = vfs::home();
    if (files.empty()) files = {home + "/.git-credentials", home + "/.config/git/credentials"};
    bool use_path = g.cfg_bool("credential.usehttppath", false);
    auto parts = [](const std::string& u, std::string& scheme, std::string& usr, std::string& pw, std::string& host,
                    std::string& path) {
        size_t sp = u.find("://");
        if (sp == std::string::npos) return false;
        scheme = to_lower(u.substr(0, sp));
        std::string rest = u.substr(sp + 3);
        size_t sl = rest.find('/');
        std::string auth = sl == std::string::npos ? rest : rest.substr(0, sl);
        path = sl == std::string::npos ? "" : rest.substr(sl + 1);
        size_t at = auth.rfind('@');
        if (at != std::string::npos) {
            std::string up = auth.substr(0, at);
            size_t c = up.find(':');
            usr = percent_decode(up.substr(0, c));
            pw = c == std::string::npos ? "" : percent_decode(up.substr(c + 1));
            auth = auth.substr(at + 1);
        }
        host = to_lower(percent_decode(auth));   // the store writes "host%3a8080"
        return true;
    };
    std::string s, u0, p0, h, path;
    if (!parts(url, s, u0, p0, h, path)) return false;
    while (!path.empty() && path.back() == '/') path.pop_back();
    for (std::string f : files) {
        if (starts(f, "~/")) f = home + f.substr(1);
        std::string text;
        if (!vfs::read_file(vfs::normalize(g.cwd, f), text)) continue;
        for (const std::string& line : split_lines(text)) {
            std::string ls, lu, lp, lh, lpath;
            if (!parts(trim(line), ls, lu, lp, lh, lpath) || lu.empty()) continue;
            while (!lpath.empty() && lpath.back() == '/') lpath.pop_back();
            if (ls != s || lh != h) continue;
            if (!want_user.empty() && lu != want_user) continue;
            if (use_path && lpath != path) continue;
            user = lu;
            pass = lp;
            return true;
        }
    }
    return false;
}

int cb_credentials(git_credential** out, const char* url, const char* url_user, unsigned int allowed, void* payload) {
    Link* L = (Link*)payload;
    Git& g = L->g;
    std::string want = url_user ? url_user : "";
    if (want.empty()) want = g.cfg_str("credential.username");
    if (allowed & GIT_CREDENTIAL_USERPASS_PLAINTEXT) {
        // A password in the URL: libgit2 tried it first, and it was refused.
        size_t sp = L->url.find("://");
        if (sp != std::string::npos) {
            std::string auth = L->url.substr(sp + 3);
            auth = auth.substr(0, auth.find('/'));
            size_t at = auth.rfind('@');
            if (at != std::string::npos && auth.substr(0, at).find(':') != std::string::npos) {
                L->auth_failed = true;
                return GIT_EUSER;
            }
        }
        if (++L->cred_tries > 1) {
            L->auth_failed = true;
            return GIT_EUSER;
        }
        std::string user, pass;
        if (stored_credential(g, url ? url : L->url, want, user, pass))
            return git_credential_userpass_plaintext_new(out, user.c_str(), pass.c_str());
        // sshpass answers git's password prompt as it does ssh's.
        ssh::PassGiver& pg = ssh::pass_giver();
        if (pg.active && !want.empty()) return git_credential_userpass_plaintext_new(out, want.c_str(), pg.password.c_str());
        L->need_user = true;
        L->cred_user = want;
        return GIT_EUSER;
    }
    if (allowed & GIT_CREDENTIAL_USERNAME) return git_credential_username_new(out, want.empty() ? "git" : want.c_str());
    return GIT_PASSTHROUGH;
}

int cb_certificate(git_cert* cert, int valid, const char*, void* payload) {
    Link* L = (Link*)payload;
    if (cert->cert_type != GIT_CERT_X509) return GIT_PASSTHROUGH;
    if (valid) return 0;
    if (!L->g.cfg_bool("http.sslverify", true) || !L->g.c.sh->get("GIT_SSL_NO_VERIFY").empty()) return 0;
    L->cert_failed = true;
    return GIT_ECERTIFICATE;
}

// What the remote says on its side band: "remote: " lines, as git shows
// them (with what clears the rest of the line, or 8 spaces off a terminal).
int cb_sideband(const char* str, int len, void* payload) {
    Link* L = (Link*)payload;
    if (!L->g.c.alive()) return -1;
    L->side.append(str, (size_t)len);
    const char* suffix = L->progress ? "\033[K" : "        ";
    std::string out;
    size_t at;
    while ((at = L->side.find_first_of("\r\n")) != std::string::npos) {
        std::string line = L->side.substr(0, at);
        out += "remote: " + line + (line.empty() ? "" : suffix) + L->side[at];
        L->side.erase(0, at + 1);
    }
    if (!out.empty()) say(L->g, out);
    return 0;
}

void flush_sideband(Link& L) {
    if (L.side.empty()) return;
    say(L.g, "remote: " + L.side + "\n");
    L.side.clear();
}

// git's progress lines, on a terminal only.
void progress_line(Link& L, int slot, const char* what, size_t done, size_t total) {
    if (!L.progress || total == 0) return;
    int p = (int)(done * 100 / total);
    if (p == L.pct[slot] && done < total) return;
    if (L.pct[slot] == 1000) return;
    L.pct[slot] = done >= total ? 1000 : p;
    char b[160];
    snprintf(b, sizeof b, "%s: %3d%% (%zu/%zu)%s", what, p, done, total, done >= total ? ", done.\n" : "\r");
    say(L.g, b);
}

int cb_transfer(const git_indexer_progress* st, void* payload) {
    Link* L = (Link*)payload;
    if (!L->g.c.alive()) return -1;
    if (L->local) return 0;
    progress_line(*L, 0, "Receiving objects", st->received_objects, st->total_objects);
    if (st->received_objects >= st->total_objects && st->total_deltas)
        progress_line(*L, 1, "Resolving deltas", st->indexed_deltas, st->total_deltas);
    return 0;
}

int cb_push_transfer(unsigned int current, unsigned int total, size_t, void* payload) {
    Link* L = (Link*)payload;
    if (!L->g.c.alive()) return -1;
    if (!L->local) progress_line(*L, 2, "Writing objects", current, total);
    return 0;
}

int cb_push_ref(const char* refname, const char* status, void* payload) {
    Link* L = (Link*)payload;
    L->pushed[refname] = status ? status : "";
    return 0;
}

void callbacks(Link& L, git_remote_callbacks& cb) {
    cb.credentials = cb_credentials;
    cb.certificate_check = cb_certificate;
    // libgit2's local transport makes up its own progress text, unlike
    // anything git prints: only real remotes' sideband is shown.
    if (!L.local) cb.sideband_progress = cb_sideband;
    cb.transfer_progress = cb_transfer;
    cb.push_transfer_progress = cb_push_transfer;
    cb.push_update_reference = cb_push_ref;
    cb.payload = &L;
}

// http.proxy, then the shell's https_proxy and friends; libgit2 looks at the
// program's environment itself when neither is set.
void proxy_opts(Link& L, git_proxy_options& po) {
    po.type = GIT_PROXY_AUTO;
    if (L.local || L.ssh) return;
    L.proxy = L.g.cfg_str("http.proxy");
    bool https = to_lower(L.url.substr(0, 8)) == "https://";
    for (const char* v : {https ? "https_proxy" : "http_proxy", https ? "HTTPS_PROXY" : "HTTP_PROXY", "all_proxy",
                          "ALL_PROXY"})
        if (L.proxy.empty()) L.proxy = L.g.c.sh->get(v);
    if (!L.proxy.empty()) {
        po.type = GIT_PROXY_SPECIFIED;
        po.url = L.proxy.c_str();
        po.credentials = cb_credentials;
        po.certificate_check = cb_certificate;
        po.payload = &L;
    }
}

// The URL libgit2 is given, and git's message when a local repository is
// not there; then libgit2's remote. False: message printed.
bool prepare(Link& L, const std::string& base) {
    Git& g = L.g;
    register_ssh();
    if (is_local(L.url)) {
        L.local = true;
        L.local_git = find_repo_dir(local_vpath(L.url, base));
        if (L.local_git.empty()) {
            g.fatal("'" + L.url + "' does not appear to be a git repository");
            g.fatal(kNoRepo);
            return false;
        }
        L.lib = g.gp(L.local_git);
    } else {
        L.lib = L.url;
        std::string low = to_lower(L.url);
        L.ssh = !is_url(L.url) || starts(low, "ssh://") || starts(low, "git+ssh://") || starts(low, "ssh+git://");
    }
    L.progress = g.c.tty && g.c.sh->opt.terminal;
    int rc;
    if (!L.name.empty() && g.repo) {
        rc = git_remote_lookup(L.r.out(), g.repo, L.name.c_str());
        if (rc == 0) {
            git_remote_set_instance_url(L.r.get(), L.lib.c_str());
            git_remote_set_instance_pushurl(L.r.get(), L.lib.c_str());
        }
    } else if (g.repo) {
        rc = git_remote_create_anonymous(L.r.out(), g.repo, L.lib.c_str());
    } else {
        rc = git_remote_create_detached(L.r.out(), L.lib.c_str());
    }
    if (rc < 0) {
        g.gfail();
        return false;
    }
    return true;
}

// git's message for a failed transfer. Returns 128.
int fail(Link& L) {
    Git& g = L.g;
    flush_sideband(L);
    g.rethrow();
    if (L.ssh) return g.fatal(kNoRepo);   // ssh said why
    std::string e = g.lasterr();
    std::string u = anonymize(L.url);
    if (!ends(u, "/")) u += "/";
    if (L.local) return g.fatal(e);
    if (L.need_user) {
        std::string where = scheme_host(anonymize(L.url));
        if (!L.cred_user.empty()) {
            size_t sp = where.find("://");
            where = where.substr(0, sp + 3) + L.cred_user + "@" + where.substr(sp + 3);
            return g.fatal("could not read Password for '" + where + "': terminal prompts disabled");
        }
        return g.fatal("could not read Username for '" + where + "': terminal prompts disabled");
    }
    if (L.auth_failed || e.find("status code: 401") != std::string::npos ||
        e.find("authentication") != std::string::npos)
        return g.fatal("Authentication failed for '" + u + "'");
    if (L.cert_failed || e.find("certificate") != std::string::npos) {
        std::string why = "unable to get local issuer certificate";
        if (e.find("expired") != std::string::npos) why = "certificate has expired";
        else if (e.find("CN") != std::string::npos || e.find("name") != std::string::npos)
            why = "certificate subject name does not match target host name";
        return g.fatal("unable to access '" + u + "': SSL certificate problem: " + why);
    }
    if (e.find("status code: 404") != std::string::npos) return g.fatal("repository '" + u + "' not found");
    if (e.find("status code: 403") != std::string::npos)
        return g.fatal("unable to access '" + u + "': The requested URL returned error: 403");
    size_t rp = e.find("failed to resolve address for ");
    if (rp != std::string::npos) {
        std::string host = e.substr(rp + 30);
        host = host.substr(0, host.find(':'));
        return g.fatal("unable to access '" + u + "': Could not resolve host: " + host);
    }
    if (starts(e, "failed to connect to ")) {
        // curl's words, as git over HTTP prints them.
        std::string host = e.substr(21);
        host = host.substr(0, host.find(':'));
        std::string port = to_lower(L.url.substr(0, 8)) == "https://" ? "443" : "80";
        size_t hs = L.url.find("://");
        if (hs != std::string::npos) {
            std::string auth = L.url.substr(hs + 3);
            auth = auth.substr(0, auth.find('/'));
            auth = auth.substr(auth.find('@') == std::string::npos ? 0 : auth.find('@') + 1);
            size_t pc = auth.rfind(':');
            if (pc != std::string::npos && auth.find(']', pc) == std::string::npos) port = auth.substr(pc + 1);
        }
        long long ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - L.t0).count();
        bool refused = e.find("refused") != std::string::npos;
        return g.fatal("unable to access '" + u + "': Failed to connect to " + host + " port " + port + " after " +
                       std::to_string(ms) + " ms: " + (refused ? "Couldn't connect to server" : "Timeout was reached"));
    }
    return g.fatal("unable to access '" + u + "': " + e);
}

// Connects for fetching or pushing and lists the remote's refs. False:
// git's message printed.
bool connect(Link& L, git_direction dir) {
    git_remote_callbacks cb = GIT_REMOTE_CALLBACKS_INIT;
    callbacks(L, cb);
    git_proxy_options po = GIT_PROXY_OPTIONS_INIT;
    proxy_opts(L, po);
    t_git = &L.g;
    L.t0 = std::chrono::steady_clock::now();
    git_oc_no_progress = !L.progress;
    if (git_remote_connect(L.r.get(), dir, &cb, &po, nullptr) < 0) {
        fail(L);
        return false;
    }
    const git_remote_head** hs = nullptr;
    size_t n = 0;
    if (git_remote_ls(&hs, &n, L.r.get()) < 0) {
        fail(L);
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        RHead h;
        h.name = hs[i]->name;
        h.id = hs[i]->oid;
        if (hs[i]->symref_target) h.symref = hs[i]->symref_target;
        L.heads.push_back(h);
    }
    return true;
}

// The repository argument: a configured remote, or a URL or path.
void resolve(Git& g, Link& L, const std::string& arg, bool push) {
    L.url = arg;
    if (!remote_exists(g, arg)) return;
    L.name = arg;
    G<git_remote> r;
    git_remote_lookup(r.out(), g.repo, arg.c_str());
    const char* u = push ? git_remote_pushurl(r.get()) : nullptr;
    if (!u) u = git_remote_url(r.get());
    if (u) L.url = u;
}

std::vector<std::string> strarray(git_strarray& a) {
    std::vector<std::string> out;
    for (size_t i = 0; i < a.count; i++) out.push_back(a.strings[i]);
    git_strarray_dispose(&a);
    return out;
}

std::vector<Spec> remote_specs(Git& g, const std::string& name, bool push) {
    std::vector<Spec> out;
    if (name.empty() || !g.repo) return out;
    G<git_remote> r;
    if (git_remote_lookup(r.out(), g.repo, name.c_str()) < 0) return out;
    git_strarray a = {nullptr, 0};
    if ((push ? git_remote_get_push_refspecs(&a, r.get()) : git_remote_get_fetch_refspecs(&a, r.get())) < 0) return out;
    for (const std::string& s : strarray(a)) out.push_back(parse_spec(s));
    return out;
}

// Downloads what the remote's refs srcs need. False: the transfer failed.
bool download(Link& L, const std::vector<std::string>& srcs, int depth) {
    git_fetch_options fo = GIT_FETCH_OPTIONS_INIT;
    callbacks(L, fo.callbacks);
    proxy_opts(L, fo.proxy_opts);
    fo.download_tags = GIT_REMOTE_DOWNLOAD_TAGS_NONE;
    fo.prune = GIT_FETCH_NO_PRUNE;
    fo.update_fetchhead = 0;
    if (!L.local) fo.depth = depth;
    Specs sp;
    for (const std::string& s : srcs)
        if (std::find(sp.v.begin(), sp.v.end(), s) == sp.v.end()) sp.v.push_back(s);
    git_strarray arr = sp.arr();
    t_git = &L.g;
    git_oc_no_progress = !L.progress;
    int rc = git_remote_download(L.r.get(), &arr, &fo);
    flush_sideband(L);
    return rc == 0;
}

// --depth through the local transport, which can't make a shallow pack:
// everything comes, and .git/shallow cuts the history at the depth asked.
void shallow_local(Git& g, const std::vector<git_oid>& tips, int depth) {
    std::map<std::string, int> seen;
    std::vector<std::pair<git_oid, int>> todo;
    for (auto& t : tips) {
        git_oid c;
        if (peel_commit(g, t, c)) todo.push_back({c, 1});
    }
    std::set<std::string> cut;
    while (!todo.empty()) {
        auto [id, d] = todo.back();
        todo.pop_back();
        std::string h = g.hex(&id);
        auto it = seen.find(h);
        if (it != seen.end() && it->second <= d) continue;
        seen[h] = d;
        if (d >= depth) {
            cut.insert(h);
            continue;
        }
        cut.erase(h);
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), g.repo, &id) < 0) continue;
        for (unsigned i = 0; i < git_commit_parentcount(cm.get()); i++) todo.push_back({*git_commit_parent_id(cm.get(), i), d + 1});
    }
    for (const std::string& line : split_lines(g.read_git_file("shallow")))
        if (!trim(line).empty() && !seen.count(trim(line))) cut.insert(trim(line));
    std::string text;
    for (const std::string& h : cut) text += h + "\n";
    g.c.before_write(g.gitdir + "/shallow");
    g.write_git_file("shallow", text);
}

// ── fetch ──

struct FetchOpts {
    int tags = 0;                    // -1 --no-tags, 1 --tags, 0 follow tags
    bool tags_given = false;
    int prune = -1, prune_tags = -1; // -1: as configured
    bool force = false, dry = false, append = false, update_head_ok = false, write_head = true;
    int verbosity = 0;               // -1 -q, 1 -v
    int depth = 0;
    std::string rla = "fetch";       // the reflog's "fetch <args>"
};

// A ref the fetch brings: from the remote's src to the local dst ("": only
// FETCH_HEAD). status: -1 to merge, 0 not for merge, 1 not in FETCH_HEAD
// (refs updated because a configured refspec covers them).
struct Ent {
    std::string src, dst;
    git_oid id{};
    bool force = false;
    int status = 0;
};

struct MergeHead {
    git_oid id{};
    std::string note;   // "branch 'master' of /gw/hub"
};

// fetch's lines: " * [new branch]      master     -> origin/master".
struct Show {
    Git& g;
    std::string url;
    bool shown = false;
    size_t sw = 17, rw = 10;
    int verbosity = 0;
    void line(char code, const std::string& summary, const std::string& err, const std::string& remote,
              const std::string& local) {
        if (verbosity < 0) return;
        std::string s;
        if (!shown) {
            s = "From " + url + "\n";
            shown = true;
        }
        s += std::string(" ") + code + " " + pad(summary, sw) + " " + pad(pretty(remote), rw) + " -> " + pretty(local);
        if (!err.empty()) s += "  (" + err + ")";
        g.c.err += s + "\n";
    }
};

size_t summary_width(Git& g, const std::vector<git_oid>& ids) {
    size_t w = 7;
    for (auto& id : ids) w = std::max(w, g.abbrev(&id).size());
    return 2 * w + 3;
}

// The width of the remote names: git's adjust_refcol_width.
size_t refcol(Git& g, const std::vector<Ent>& map, int verbosity) {
    size_t w = 10;
    int cols = atoi(g.c.sh->get("COLUMNS").c_str());
    if (cols <= 0) cols = 80;
    for (auto& e : map) {
        if (e.dst.empty() || e.src == "HEAD") continue;
        git_oid cur;
        if (verbosity <= 0 && ref_id(g, e.dst, cur) && git_oid_equal(&cur, &e.id)) continue;
        size_t rlen = pretty(e.src).size(), llen = pretty(e.dst).size();
        if (21 + rlen + 4 + llen >= (size_t)cols) continue;
        w = std::max(w, rlen);
    }
    return w;
}

// The remote ref a short name means: git's find_ref_by_name_abbrev.
const RHead* abbrev_head(const std::vector<RHead>& heads, const std::string& name) {
    const RHead* best = nullptr;
    int score = 0;
    for (auto& h : heads) {
        int s = name_score(name, h.name);
        if (s > score) {
            best = &h;
            score = s;
        }
    }
    return best;
}

bool full_hex(const std::string& s) {
    if (s.size() != 40) return false;
    for (char c : s)
        if (!isxdigit((unsigned char)c)) return false;
    return true;
}

// Remote tags to follow: not here yet, and pointing at what this fetch
// brings or what is here already (git's find_non_local_tags), by name.
void follow_tags(Git& g, Link& L, const std::vector<Ent>& map, std::vector<Ent>& out) {
    std::set<std::string> fetching, names;
    for (auto& e : map) {
        fetching.insert(g.hex(&e.id));
        names.insert(e.src);
    }
    G<git_odb> odb;
    git_repository_odb(odb.out(), g.repo);
    auto have = [&](const git_oid& id) { return git_odb_exists(odb.get(), &id) || fetching.count(g.hex(&id)); };
    std::vector<Ent> found;
    for (size_t i = 0; i < L.heads.size(); i++) {
        const RHead& h = L.heads[i];
        if (!starts(h.name, "refs/tags/") || ends(h.name, "^{}") || names.count(h.name)) continue;
        git_oid here;
        if (ref_id(g, h.name, here)) continue;
        bool peeled = i + 1 < L.heads.size() && L.heads[i + 1].name == h.name + "^{}";
        if (!(have(h.id) || (peeled && have(L.heads[i + 1].id)))) continue;
        Ent e;
        e.src = e.dst = h.name;
        e.id = h.id;
        found.push_back(e);
        names.insert(h.name);
    }
    std::sort(found.begin(), found.end(), [](const Ent& a, const Ent& b) { return a.src < b.src; });
    out.insert(out.end(), found.begin(), found.end());
}

// What a fetch brings and where it goes: git's get_ref_map. False: fatal
// printed.
bool build_map(Git& g, Link& L, const std::vector<Spec>& cmd, const std::vector<Spec>& conf, FetchOpts& o,
               std::vector<Ent>& out, bool& autotags) {
    auto expand = [&](const Spec& sp, const std::vector<RHead>& heads, std::vector<Ent>& to, bool missing_ok) -> bool {
        if (sp.neg) return true;
        if (is_pattern(sp.src)) {
            for (auto& h : heads) {
                std::string star;
                if (h.name.find('^') != std::string::npos || !pat_match(sp.src, h.name, star)) continue;
                Ent e;
                e.src = h.name;
                e.id = h.id;
                e.dst = sp.dst.empty() ? "" : pat_apply(sp.dst, star);
                e.force = sp.force;
                to.push_back(e);
            }
            return true;
        }
        std::string name = sp.src.empty() ? "HEAD" : sp.src;
        const RHead* h = abbrev_head(heads, name);
        Ent e;
        if (h) {
            e.src = h->name;
            e.id = h->id;
        } else if (full_hex(name)) {
            e.src = name;
            git_oid_fromstr(&e.id, name.c_str());
        } else {
            if (missing_ok) return true;
            g.fatal("couldn't find remote ref " + name);
            return false;
        }
        e.dst = local_ref_name(sp.dst);
        e.force = sp.force;
        to.push_back(e);
        return true;
    };
    std::vector<Ent> orefs;
    std::string cur = g.head_name();
    if (!cmd.empty()) {
        for (auto& sp : cmd) {
            if (!expand(sp, L.heads, out, false)) return false;
            if (!sp.dst.empty()) autotags = true;
        }
        for (auto& e : out) e.status = -1;
        // What the configured refspecs say about the same refs.
        std::vector<RHead> got;
        for (auto& e : out) {
            RHead h;
            h.name = e.src;
            h.id = e.id;
            got.push_back(h);
        }
        for (auto& sp : conf)
            if (!sp.dst.empty()) expand(sp, got, orefs, true);
    } else {
        std::vector<std::string> merges = cur.empty() ? std::vector<std::string>() : cfg_all(g, "branch." + cur + ".merge");
        bool has_merge = !merges.empty() && !L.name.empty() && g.cfg_str("branch." + cur + ".remote") == L.name;
        if (!L.name.empty() && (!conf.empty() || has_merge)) {
            for (size_t i = 0; i < conf.size(); i++) {
                if (!expand(conf[i], L.heads, out, false)) return false;
                if (!conf[i].dst.empty()) autotags = true;
                if (i == 0 && !has_merge && !out.empty() && !is_pattern(conf[0].src)) out[0].status = -1;
            }
            if (has_merge) {
                for (const std::string& m : merges) {
                    bool marked = false;
                    for (auto& e : out)
                        if (name_score(m, e.src)) {
                            e.status = -1;
                            marked = true;
                            break;
                        }
                    if (marked) continue;
                    size_t before = out.size();
                    Spec sp;
                    sp.src = m;
                    expand(sp, L.heads, out, true);
                    for (size_t k = before; k < out.size(); k++) out[k].status = -1;
                }
            }
        } else {
            const RHead* h = L.head("HEAD");
            if (!h) {
                g.fatal("couldn't find remote ref HEAD");
                return false;
            }
            Ent e;
            e.src = "HEAD";
            e.id = h->id;
            e.status = -1;
            out.push_back(e);
        }
    }
    if (o.tags == 1) {
        Spec t;
        t.src = t.dst = "refs/tags/*";
        expand(t, L.heads, out, true);
    } else if (o.tags == 0 && autotags) {
        follow_tags(g, L, out, out);
    }
    for (auto& e : orefs) {
        e.status = 1;
        out.push_back(e);
    }
    // Negative refspecs take refs out.
    for (const std::vector<Spec>* list : {&cmd, &conf})
        for (auto& sp : *list) {
            if (!sp.neg) continue;
            out.erase(std::remove_if(out.begin(), out.end(),
                                     [&](const Ent& e) {
                                         std::string star;
                                         return is_pattern(sp.src) ? pat_match(sp.src, e.src, star) : e.src == sp.src;
                                     }),
                      out.end());
        }
    // The same local ref twice: git's ref_remove_duplicates.
    std::vector<Ent> kept;
    std::map<std::string, size_t> by_dst;
    for (auto& e : out) {
        if (e.dst.empty()) {
            kept.push_back(e);
            continue;
        }
        auto it = by_dst.find(e.dst);
        if (it == by_dst.end()) {
            by_dst[e.dst] = kept.size();
            kept.push_back(e);
            continue;
        }
        const Ent& first = kept[it->second];
        if (first.src == e.src) continue;
        if (first.status != 1 && e.status != 1) {
            g.fatal("Cannot fetch both " + first.src + " and " + e.src + " to " + e.dst);
            return false;
        }
        if (first.status != 1) g.warning(e.dst + " usually tracks " + e.src + ", not " + first.src);
        else {
            g.fatal(e.dst + " tracks both " + first.src + " and " + e.src);
            return false;
        }
    }
    out = kept;
    return true;
}

// Local refs a refspec fills whose remote ref is gone (git's
// get_stale_heads), deleted and shown. True when something was.
void prune_refs(Git& g, Show& sh, const std::vector<Spec>& specs, const std::vector<Ent>& map, bool dry) {
    std::set<std::string> have;
    for (auto& e : map) have.insert(e.src);
    std::vector<std::pair<std::string, bool>> refs = all_refs(g.repo);
    std::vector<std::pair<std::string, git_oid>> stale;
    for (auto& [name, sym] : refs) {
        if (sym) continue;
        bool matched = false, keep = false;
        for (auto& sp : specs) {
            if (sp.neg || sp.dst.empty()) continue;
            std::string src, star;
            if (is_pattern(sp.dst)) {
                if (!pat_match(sp.dst, name, star)) continue;
                src = pat_apply(sp.src, star);
            } else {
                if (sp.dst != name) continue;
                src = sp.src;
            }
            matched = true;
            if (have.count(src)) keep = true;
        }
        git_oid id;
        if (matched && !keep && ref_id(g, name, id)) stale.push_back({name, id});
    }
    if (stale.empty()) return;
    std::vector<git_oid> ids;
    for (auto& s : stale) ids.push_back(s.second);
    size_t keep_sw = sh.sw;
    sh.sw = summary_width(g, ids);
    for (auto& [name, id] : stale) {
        sh.line('-', "[deleted]", "", "(none)", name);
        if (!dry) del_ref(g, name);
        for (auto& [sname, sym] : refs) {
            if (!sym) continue;
            G<git_reference> r;
            if (git_reference_lookup(r.out(), g.repo, sname.c_str()) == 0 &&
                git_reference_type(r.get()) == GIT_REFERENCE_SYMBOLIC && name == git_reference_symbolic_target(r.get()) &&
                sh.verbosity >= 0)
                g.c.err += "   (" + sname + (dry ? " will become dangling)\n" : " has become dangling)\n");
        }
    }
    sh.sw = keep_sw;
}

// One local ref from the remote: git's update_local_ref. 1: rejected.
int update_local(Git& g, Show& sh, const Ent& e, const FetchOpts& o) {
    git_oid old;
    bool have_old = ref_id(g, e.dst, old);
    if (have_old && git_oid_equal(&old, &e.id)) {
        if (sh.verbosity > 0) sh.line('=', "[up to date]", "", e.src, e.dst);
        return 0;
    }
    auto store = [&](const std::string& msg) -> bool {
        if (o.dry) return true;
        return set_ref(g, e.dst, e.id, o.rla + ": " + msg);
    };
    std::string cur = g.head_name();
    if (!o.update_head_ok && have_old && !g.workdir.empty() && !cur.empty() && e.dst == "refs/heads/" + cur) {
        sh.line('!', "[rejected]", "can't fetch into checked-out branch", e.src, e.dst);
        return 1;
    }
    if (have_old && starts(e.dst, "refs/tags/")) {
        if (o.force || e.force) {
            bool ok = store("updating tag");
            sh.line(ok ? 't' : '!', "[tag update]", ok ? "" : "unable to update local ref", e.src, e.dst);
            return ok ? 0 : 1;
        }
        sh.line('!', "[rejected]", "would clobber existing tag", e.src, e.dst);
        return 1;
    }
    git_oid oc, nc;
    if (!have_old || !peel_commit(g, old, oc) || !peel_commit(g, e.id, nc)) {
        std::string msg = "storing ref", what = "[new ref]";
        if (starts(e.src, "refs/tags/")) msg = "storing tag", what = "[new tag]";
        else if (starts(e.src, "refs/heads/")) msg = "storing head", what = "[new branch]";
        bool ok = store(msg);
        sh.line(ok ? '*' : '!', what, ok ? "" : "unable to update local ref", e.src, e.dst);
        return ok ? 0 : 1;
    }
    if (ancestor_of(g, oc, nc)) {
        bool ok = store("fast-forward");
        sh.line(ok ? ' ' : '!', g.abbrev(&old) + ".." + g.abbrev(&e.id), ok ? "" : "unable to update local ref", e.src,
                e.dst);
        return ok ? 0 : 1;
    }
    if (o.force || e.force) {
        bool ok = store("forced-update");
        sh.line(ok ? '+' : '!', g.abbrev(&old) + "..." + g.abbrev(&e.id), ok ? "forced update" : "unable to update local ref",
                e.src, e.dst);
        return ok ? 0 : 1;
    }
    sh.line('!', "[rejected]", "non-fast-forward", e.src, e.dst);
    return 1;
}

// Updates the local refs and FETCH_HEAD's text, merge entries first (git's
// store_updated_refs). The merge entries go to *merges.
int store_refs(Git& g, Show& sh, std::vector<Ent>& map, const FetchOpts& o, std::string& fetch_head,
               std::vector<MergeHead>* merges) {
    int rc = 0;
    for (auto& e : map) {
        git_oid c;
        if (e.status != 1 && !peel_commit(g, e.id, c)) e.status = 0;
    }
    for (int want = -1; want <= 1; want++)
        for (auto& e : map) {
            if (e.status != want) continue;
            std::string kind, what;
            if (e.src == "HEAD") {
            } else if (starts(e.src, "refs/heads/")) {
                kind = "branch", what = e.src.substr(11);
            } else if (starts(e.src, "refs/tags/")) {
                kind = "tag", what = e.src.substr(10);
            } else if (starts(e.src, "refs/remotes/")) {
                kind = "remote-tracking branch", what = e.src.substr(13);
            } else {
                what = e.src;
            }
            if (want != 1) {
                std::string note;
                if (!what.empty()) note = (kind.empty() ? "" : kind + " ") + "'" + what + "' of ";
                fetch_head += g.hex(&e.id) + "\t" + (want == -1 ? "" : "not-for-merge") + "\t" + note + sh.url + "\n";
                if (want == -1 && merges) merges->push_back({e.id, note + sh.url});
            }
            if (!e.dst.empty()) rc |= update_local(g, sh, e, o);
            else if (o.write_head || o.dry) sh.line('*', kind.empty() ? "branch" : kind, "", e.src, "FETCH_HEAD");
        }
    return rc;
}

// One fetch from a remote: what `git fetch <remote> <refspec>...` does.
// 0, 1 (refs rejected) or 128 (message printed).
int fetch_remote(Git& g, Link& L, const std::vector<std::string>& specs, FetchOpts& o, std::vector<MergeHead>* merges) {
    if (!L.name.empty() && !o.tags_given) {
        std::string topt = g.cfg_str("remote." + L.name + ".tagopt");
        if (topt == "--no-tags") o.tags = -1;
        else if (topt == "--tags") o.tags = 1;
    }
    bool fprune = g.cfg_bool("fetch.prune", false), fprune_tags = g.cfg_bool("fetch.prunetags", false);
    if (!L.name.empty()) {
        fprune = g.cfg_bool("remote." + L.name + ".prune", fprune);
        fprune_tags = g.cfg_bool("remote." + L.name + ".prunetags", fprune_tags);
    }
    bool prune = o.prune >= 0 ? o.prune > 0 : fprune;
    bool prune_tags = o.prune_tags >= 0 ? o.prune_tags > 0 : fprune_tags;
    bool write_head = o.write_head && !o.dry;
    if (write_head && !o.append) {
        g.c.before_write(g.gitdir + "/FETCH_HEAD");
        g.write_git_file("FETCH_HEAD", "");
    }
    if (!prepare(L, base_dir(g)) || !connect(L, GIT_DIRECTION_FETCH)) return 128;
    std::vector<Spec> cmd, conf = remote_specs(g, L.name, false);
    for (size_t i = 0; i < specs.size(); i++) {
        if (specs[i] == "tag" && i + 1 < specs.size()) {
            cmd.push_back(parse_spec("refs/tags/" + specs[i + 1] + ":refs/tags/" + specs[i + 1]));
            i++;
        } else {
            cmd.push_back(parse_spec(specs[i]));
        }
    }
    bool autotags = false;
    std::vector<Ent> map;
    if (!build_map(g, L, cmd, conf, o, map, autotags)) return 128;
    Show sh{g, fetch_url_text(L.url)};
    sh.verbosity = o.verbosity;
    std::vector<git_oid> ids;
    for (auto& e : map) ids.push_back(e.id);
    sh.sw = summary_width(g, ids);
    sh.rw = refcol(g, map, o.verbosity);
    if (prune) {
        std::vector<Spec> ps = cmd.empty() ? conf : cmd;
        if (prune_tags) ps.push_back(parse_spec("refs/tags/*:refs/tags/*"));
        prune_refs(g, sh, ps, map, o.dry);
    }
    std::vector<std::string> srcs;
    for (auto& e : map) srcs.push_back(e.src);
    if (!srcs.empty() && !download(L, srcs, o.depth)) return fail(L);
    if (L.local && o.depth > 0) shallow_local(g, ids, o.depth);
    std::string fetch_head = o.append ? g.read_git_file("FETCH_HEAD") : "";
    int rc = store_refs(g, sh, map, o, fetch_head, merges);
    // Tags whose commits came with this fetch (git's backfill).
    if (o.tags == 0 && autotags) {
        std::vector<Ent> more;
        follow_tags(g, L, map, more);
        std::vector<std::string> need;
        for (auto& e : more)
            if (!has_object(g, e.id)) need.push_back(e.src);
        bool ok = true;
        if (!need.empty()) {
            git_remote_disconnect(L.r.get());
            ok = download(L, need, 0);
        }
        if (ok) rc |= store_refs(g, sh, more, o, fetch_head, nullptr);
    }
    if (write_head) g.write_git_file("FETCH_HEAD", fetch_head);
    return rc;
}

std::vector<std::string> remote_names(Git& g) {
    std::vector<std::string> out;
    git_strarray a = {nullptr, 0};
    if (g.repo && git_remote_list(&a, g.repo) == 0) out = strarray(a);
    std::sort(out.begin(), out.end());
    return out;
}

int unknown_option(Git& g, const std::string& s, const char* usage) {
    g.c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n" + usage;
    return 129;
}

}   // namespace

// ── ls-remote ──

int Git::cmd_ls_remote(std::vector<std::string> a) {
    static const char* usage =
        "usage: git ls-remote [--branches] [--tags] [--refs] [--upload-pack=<exec>]\n"
        "                     [-q | --quiet] [--exit-code] [--get-url] [--sort=<key>]\n"
        "                     [--symref] [<repository> [<patterns>...]]\n";
    bool heads = false, tags = false, refs_only = false, quiet = false, exit_code = false, get_url = false,
         symref = false, dashdash = false;
    std::vector<std::string> pos;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-') pos.push_back(s);
        else if (s == "--") dashdash = true;
        else if (s == "-h" || s == "--heads" || s == "--branches") heads = true;
        else if (s == "-t" || s == "--tags") tags = true;
        else if (s == "--refs") refs_only = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "--exit-code") exit_code = true;
        else if (s == "--get-url") get_url = true;
        else if (s == "--symref") symref = true;
        else if (take_value(a, i, "", "--sort", v) || take_value(a, i, "-u", "--upload-pack", v) ||
                 take_value(a, i, "", "--exec", v) || take_value(a, i, "-o", "--server-option", v)) {
        } else return unknown_option(*this, s, usage);
    }
    try_open(*this);
    std::string arg;
    if (!pos.empty()) {
        arg = pos[0];
    } else {
        arg = default_remote(*this);
        if (!remote_exists(*this, arg)) return fatal("No remote configured to list refs from.");
    }
    Link L(*this);
    resolve(*this, L, arg, false);
    if (get_url) {
        c.out += L.url + "\n";
        return 0;
    }
    if (!prepare(L, repo ? base_dir(*this) : cwd) || !connect(L, GIT_DIRECTION_FETCH)) return 128;
    if (pos.empty() && !quiet) c.err += "From " + L.url + "\n";
    std::vector<std::string> pats(pos.size() > 1 ? pos.begin() + 1 : pos.end(), pos.end());
    int shown = 0;
    for (auto& h : L.heads) {
        bool is_head = starts(h.name, "refs/heads/"), is_tag = starts(h.name, "refs/tags/");
        if ((heads || tags) && !((heads && is_head) || (tags && is_tag))) continue;
        if (refs_only && (ends(h.name, "^{}") || !starts(h.name, "refs/"))) continue;
        if (!pats.empty()) {
            bool m = false;
            for (auto& p : pats)
                if (fnmatch(("*/" + p).c_str(), ("/" + h.name).c_str(), 0) == 0) m = true;
            if (!m) continue;
        }
        if (symref && !h.symref.empty()) c.out += "ref: " + h.symref + "\t" + h.name + "\n";
        c.out += hex(&h.id) + "\t" + h.name + "\n";
        shown++;
    }
    return exit_code && !shown ? 2 : 0;
}

// ── remote ──

int Git::cmd_remote(std::vector<std::string> a) {
    static const char* usage =
        "usage: git remote [-v | --verbose]\n"
        "   or: git remote add [-t <branch>] [-m <master>] [-f] [--tags | --no-tags] [--mirror=<fetch|push>] <name> <url>\n"
        "   or: git remote rename [--[no-]progress] <old> <new>\n"
        "   or: git remote remove <name>\n"
        "   or: git remote set-head <name> (-a | --auto | -d | --delete | <branch>)\n"
        "   or: git remote [-v | --verbose] show [-n] <name>\n"
        "   or: git remote prune [-n | --dry-run] <name>\n"
        "   or: git remote [-v | --verbose] update [-p | --prune] [(<group> | <remote>)...]\n"
        "   or: git remote set-branches [--add] <name> <branch>...\n"
        "   or: git remote get-url [--push] [--all] <name>\n"
        "   or: git remote set-url [--push] <name> <newurl> [<oldurl>]\n"
        "   or: git remote set-url --add <name> <newurl>\n"
        "   or: git remote set-url --delete <name> <url>\n\n";
    if (!open(false)) return 128;
    bool verbose = false;
    size_t i = 0;
    while (i < a.size() && (a[i] == "-v" || a[i] == "--verbose")) {
        verbose = true;
        i++;
    }
    std::string sub = i < a.size() ? a[i] : "";
    std::vector<std::string> args(i < a.size() ? a.begin() + i + 1 : a.end(), a.end());
    auto urls = [&](const std::string& name, bool push) {
        std::vector<std::string> out;
        G<git_remote> r;
        if (git_remote_lookup(r.out(), repo, name.c_str()) < 0) return out;
        if (push) {
            std::vector<std::string> p = cfg_all(*this, "remote." + name + ".pushurl");
            if (!p.empty()) {
                if (const char* u = git_remote_pushurl(r.get())) p[0] = u;
                return p;
            }
        }
        std::vector<std::string> u = cfg_all(*this, "remote." + name + ".url");
        if (!u.empty() && git_remote_url(r.get())) u[0] = git_remote_url(r.get());
        return u;
    };
    auto no_such = [&](const std::string& name) {
        error("No such remote: '" + name + "'");
        return 2;
    };
    auto write_cfg = [&]() {
        c.before_write(commondir + "/config");
        return local_cfg(*this, repo);
    };
    if (sub.empty()) {
        for (const std::string& n : remote_names(*this)) {
            if (!verbose) {
                c.out += n + "\n";
                continue;
            }
            for (auto& u : urls(n, false)) c.out += n + "\t" + u + " (fetch)\n";
            for (auto& u : urls(n, true)) c.out += n + "\t" + u + " (push)\n";
        }
        return 0;
    }
    if (sub == "add") {
        std::vector<std::string> branches, pos;
        std::string master, mirror;
        bool fetch = false;
        int tags = 0;
        for (size_t k = 0; k < args.size(); k++) {
            const std::string& s = args[k];
            std::string v;
            if (s.empty() || s[0] != '-') pos.push_back(s);
            else if (take_value(args, k, "-t", "--track", v)) branches.push_back(v);
            else if (take_value(args, k, "-m", "--master", v)) master = v;
            else if (s == "-f" || s == "--fetch") fetch = true;
            else if (s == "--tags") tags = 1;
            else if (s == "--no-tags") tags = -1;
            else if (s == "--mirror") mirror = "both";
            else if (take_value(args, k, "", "--mirror", v)) mirror = v;
            else return unknown_option(*this, s, usage);
        }
        if (pos.size() != 2) {
            c.err += usage;
            return 129;
        }
        const std::string &name = pos[0], &url = pos[1];
        int valid = 0;
        git_remote_name_is_valid(&valid, name.c_str());
        if (!valid) return fatal("'" + name + "' is not a valid remote name");
        if (remote_exists(*this, name)) return error("remote " + name + " already exists.", 3);
        G<git_config> cfg = write_cfg();
        if (!cfg) return gfail();
        std::string sec = "remote." + name;
        git_config_set_string(cfg.get(), (sec + ".url").c_str(), url.c_str());
        if (mirror != "push") {
            if (!mirror.empty()) {
                git_config_set_multivar(cfg.get(), (sec + ".fetch").c_str(), "^$", "+refs/*:refs/*");
            } else if (branches.empty()) {
                std::string spec = "+refs/heads/*:refs/remotes/" + name + "/*";
                git_config_set_multivar(cfg.get(), (sec + ".fetch").c_str(), "^$", spec.c_str());
            } else {
                for (auto& b : branches) {
                    std::string spec = "+refs/heads/" + b + ":refs/remotes/" + name + "/" + b;
                    git_config_set_multivar(cfg.get(), (sec + ".fetch").c_str(), "^$", spec.c_str());
                }
            }
        }
        if (!mirror.empty()) git_config_set_bool(cfg.get(), (sec + ".mirror").c_str(), 1);
        if (tags) git_config_set_string(cfg.get(), (sec + ".tagOpt").c_str(), tags > 0 ? "--tags" : "--no-tags");
        if (!master.empty()) {
            std::string head = "refs/remotes/" + name + "/HEAD";
            c.before_write(gitdir + "/" + head);
            G<git_reference> r;
            git_reference_symbolic_create(r.out(), repo, head.c_str(), ("refs/remotes/" + name + "/" + master).c_str(), 1,
                                          "remote add");
        }
        if (fetch) {
            c.out += "Updating " + name + "\n";
            Link L(*this);
            resolve(*this, L, name, false);
            FetchOpts o;
            o.rla = "fetch " + name;
            return fetch_remote(*this, L, {}, o, nullptr) ? 1 : 0;
        }
        return 0;
    }
    if (sub == "rename") {
        std::vector<std::string> pos;
        for (auto& s : args)
            if (s != "--progress" && s != "--no-progress") pos.push_back(s);
        if (pos.size() != 2) {
            c.err += usage;
            return 129;
        }
        if (!remote_exists(*this, pos[0])) return no_such(pos[0]);
        if (remote_exists(*this, pos[1])) return error("remote " + pos[1] + " already exists.", 3);
        int valid = 0;
        git_remote_name_is_valid(&valid, pos[1].c_str());
        if (!valid) return fatal("'" + pos[1] + "' is not a valid remote name");
        write_cfg();
        for (auto& [name, sym] : all_refs(repo))
            if (starts(name, "refs/remotes/" + pos[0] + "/")) {
                c.before_write(gitdir + "/" + name);
                c.before_write(commondir + "/refs/remotes/" + pos[1] + name.substr(13 + pos[0].size()));
            }
        if (vfs::exists(commondir + "/packed-refs")) c.before_write(commondir + "/packed-refs");
        StrArray problems;
        if (git_remote_rename(&problems.a, repo, pos[0].c_str(), pos[1].c_str()) < 0) return gfail();
        for (size_t k = 0; k < problems.a.count; k++)
            warning(std::string("Not updating non-default fetch refspec\n\t") + problems.a.strings[k] +
                    "\n\tPlease update the configuration manually if necessary.");
        return 0;
    }
    if (sub == "remove" || sub == "rm") {
        if (args.size() != 1) {
            c.err += usage;
            return 129;
        }
        if (!remote_exists(*this, args[0])) return no_such(args[0]);
        write_cfg();
        for (auto& [name, sym] : all_refs(repo))
            if (starts(name, "refs/remotes/" + args[0] + "/")) c.before_write(gitdir + "/" + name);
        if (vfs::exists(commondir + "/packed-refs")) c.before_write(commondir + "/packed-refs");
        if (git_remote_delete(repo, args[0].c_str()) < 0) return gfail();
        return 0;
    }
    if (sub == "get-url") {
        bool push = false, all = false;
        std::vector<std::string> pos;
        for (auto& s : args) {
            if (s == "--push") push = true;
            else if (s == "--all") all = true;
            else if (!s.empty() && s[0] == '-') return unknown_option(*this, s, usage);
            else pos.push_back(s);
        }
        if (pos.size() != 1) {
            c.err += usage;
            return 129;
        }
        if (!remote_exists(*this, pos[0])) return fatal("No such remote '" + pos[0] + "'", 2);
        std::vector<std::string> u = urls(pos[0], push);
        for (size_t k = 0; k < u.size() && (all || k == 0); k++) c.out += u[k] + "\n";
        return 0;
    }
    if (sub == "set-url") {
        bool push = false, add = false, del = false;
        std::vector<std::string> pos;
        for (auto& s : args) {
            if (s == "--push") push = true;
            else if (s == "--add") add = true;
            else if (s == "--delete") del = true;
            else if (!s.empty() && s[0] == '-') return unknown_option(*this, s, usage);
            else pos.push_back(s);
        }
        if (pos.size() < 2 || pos.size() > (add || del ? 2u : 3u)) {
            c.err += usage;
            return 129;
        }
        if (!remote_exists(*this, pos[0])) return fatal("No such remote '" + pos[0] + "'", 2);
        std::string key = "remote." + pos[0] + (push ? ".pushurl" : ".url");
        G<git_config> cfg = write_cfg();
        if (!cfg) return gfail();
        std::vector<std::string> have = cfg_all(*this, key);
        if (add) {
            git_config_set_multivar(cfg.get(), key.c_str(), "^$", pos[1].c_str());
        } else if (del) {
            size_t left = 0;
            for (auto& u : have)
                if (fnmatch(("*" + pos[1] + "*").c_str(), u.c_str(), 0) != 0) left++;
            if (!push && left == 0) return fatal("Will not delete all non-push URLs");
            if (left == have.size()) return fatal("No such URL found: " + pos[1]);
            git_config_delete_multivar(cfg.get(), key.c_str(), pos[1].c_str());
        } else if (pos.size() == 3) {
            if (git_config_set_multivar(cfg.get(), key.c_str(), pos[2].c_str(), pos[1].c_str()) < 0)
                return fatal("No such URL found: " + pos[2]);
        } else if (have.size() > 1) {
            git_config_set_multivar(cfg.get(), key.c_str(), ("^" + have[0] + "$").c_str(), pos[1].c_str());
        } else {
            git_config_set_string(cfg.get(), key.c_str(), pos[1].c_str());
        }
        return 0;
    }
    if (sub == "set-head") {
        if (args.size() != 2) {
            c.err += usage;
            return 129;
        }
        const std::string& name = args[0];
        std::string head = "refs/remotes/" + name + "/HEAD";
        if (args[1] == "-d" || args[1] == "--delete") {
            if (!del_ref(*this, head)) return gfail();
            return 0;
        }
        std::string branch = args[1];
        if (args[1] == "-a" || args[1] == "--auto") {
            if (!remote_exists(*this, name)) return no_such(name);
            Link L(*this);
            resolve(*this, L, name, false);
            if (!prepare(L, base_dir(*this)) || !connect(L, GIT_DIRECTION_FETCH)) return 128;
            const RHead* h = L.head("HEAD");
            std::vector<std::string> cand;
            if (h && starts(h->symref, "refs/heads/")) cand.push_back(h->symref.substr(11));
            else if (h)
                for (auto& x : L.heads)
                    if (starts(x.name, "refs/heads/") && git_oid_equal(&x.id, &h->id)) cand.push_back(x.name.substr(11));
            if (cand.empty()) return error("Cannot determine remote HEAD");
            if (cand.size() > 1) {
                std::string m = "Multiple remote HEAD branches. Please choose one explicitly with:";
                for (auto& b : cand) m += "\n  git remote set-head " + name + " " + b;
                return error(m);
            }
            branch = cand[0];
        }
        std::string target = "refs/remotes/" + name + "/" + branch;
        git_oid id;
        if (!ref_id(*this, target, id)) return error("Not a valid ref: " + target);
        c.before_write(gitdir + "/" + head);
        G<git_reference> r;
        if (git_reference_symbolic_create(r.out(), repo, head.c_str(), target.c_str(), 1, "remote set-head") < 0)
            return gfail();
        if (args[1] == "-a" || args[1] == "--auto") c.out += name + "/HEAD set to " + branch + "\n";
        return 0;
    }
    if (sub == "set-branches") {
        bool add = false;
        std::vector<std::string> pos;
        for (auto& s : args) {
            if (s == "--add") add = true;
            else pos.push_back(s);
        }
        if (pos.size() < 2) {
            c.err += usage;
            return 129;
        }
        if (!remote_exists(*this, pos[0])) return no_such(pos[0]);
        G<git_config> cfg = write_cfg();
        std::string key = "remote." + pos[0] + ".fetch";
        if (!add) git_config_delete_multivar(cfg.get(), key.c_str(), ".*");
        for (size_t k = 1; k < pos.size(); k++) {
            std::string spec = "+refs/heads/" + pos[k] + ":refs/remotes/" + pos[0] + "/" + pos[k];
            git_config_set_multivar(cfg.get(), key.c_str(), "^$", spec.c_str());
        }
        return 0;
    }
    if (sub == "show" || sub == "prune") {
        bool no_query = false, dry = false;
        std::vector<std::string> names;
        for (auto& s : args) {
            if (s == "-n" && sub == "show") no_query = true;
            else if ((s == "-n" || s == "--dry-run") && sub == "prune") dry = true;
            else if (!s.empty() && s[0] == '-') return unknown_option(*this, s, usage);
            else names.push_back(s);
        }
        if (names.empty()) {
            if (sub == "show")
                for (const std::string& n : remote_names(*this)) c.out += n + "\n";
            return 0;
        }
        int rc = 0;
        for (const std::string& name : names) {
            std::vector<Spec> specs = remote_specs(*this, name, false);
            // Tracking refs, and the remote branches they track.
            std::map<std::string, std::string> tracked;   // remote ref → local ref
            for (auto& [ref, sym] : all_refs(repo)) {
                if (sym) continue;
                for (auto& sp : specs) {
                    std::string star;
                    if (!sp.neg && is_pattern(sp.dst) && pat_match(sp.dst, ref, star)) tracked[pat_apply(sp.src, star)] = ref;
                    else if (!sp.neg && sp.dst == ref) tracked[sp.src] = ref;
                }
            }
            Link L(*this);
            resolve(*this, L, name, false);
            bool queried = !(sub == "show" && no_query);
            if (queried && (!prepare(L, base_dir(*this)) || !connect(L, GIT_DIRECTION_FETCH))) {
                rc = 128;
                continue;
            }
            std::set<std::string> remote_heads;
            for (auto& h : L.heads)
                if (starts(h.name, "refs/heads/")) remote_heads.insert(h.name);
            if (sub == "prune") {
                std::vector<std::string> stale;
                for (auto& [src, local] : tracked)
                    if (!remote_heads.count(src) && starts(src, "refs/heads/")) stale.push_back(local);
                if (stale.empty()) continue;
                c.out += "Pruning " + name + "\nURL: " + L.url + "\n";
                for (auto& local : stale) {
                    if (!dry) del_ref(*this, local);
                    c.out += std::string(" * [") + (dry ? "would prune" : "pruned") + "] " + pretty(local) + "\n";
                }
                continue;
            }
            c.out += "* remote " + name + "\n";
            std::vector<std::string> fu = urls(name, false), pu = urls(name, true);
            c.out += "  Fetch URL: " + (fu.empty() ? name : fu[0]) + "\n";
            for (auto& u : pu) c.out += "  Push  URL: " + u + "\n";
            if (pu.empty()) c.out += "  Push  URL: " + name + "\n";
            if (!queried) {
                c.out += "  HEAD branch: (not queried)\n";
            } else {
                const RHead* h = L.head("HEAD");
                std::vector<std::string> cand;
                if (h && starts(h->symref, "refs/heads/")) cand.push_back(h->symref.substr(11));
                else if (h)
                    for (auto& x : L.heads)
                        if (starts(x.name, "refs/heads/") && git_oid_equal(&x.id, &h->id)) cand.push_back(x.name.substr(11));
                if (cand.size() == 1) c.out += "  HEAD branch: " + cand[0] + "\n";
                else if (cand.empty()) c.out += "  HEAD branch: (unknown)\n";
                else {
                    c.out += "  HEAD branch (remote HEAD is ambiguous, may be one of the following):\n";
                    for (auto& b : cand) c.out += "    " + b + "\n";
                }
            }
            // Remote branches.
            std::vector<std::pair<std::string, std::string>> rows;   // name, state
            if (!queried) {
                for (auto& [src, local] : tracked)
                    if (starts(src, "refs/heads/")) rows.push_back({src.substr(11), ""});
            } else {
                std::set<std::string> names_all = remote_heads;
                for (auto& [src, local] : tracked)
                    if (starts(src, "refs/heads/")) names_all.insert(src);
                for (const std::string& rn : names_all) {
                    std::string state;
                    bool covered = false;
                    for (auto& sp : specs) {
                        std::string star;
                        if (!sp.neg && (is_pattern(sp.src) ? pat_match(sp.src, rn, star) : name_score(sp.src, rn) > 0))
                            covered = true;
                    }
                    if (!remote_heads.count(rn)) state = "stale (use 'git remote prune' to remove)";
                    else if (tracked.count(rn)) state = "tracked";
                    else if (covered) state = "new (next fetch will store in remotes/" + name + ")";
                    else state = "skipped";
                    rows.push_back({rn.substr(11), state});
                }
            }
            if (!rows.empty()) {
                c.out += std::string(rows.size() == 1 ? "  Remote branch:" : "  Remote branches:") +
                         (queried ? "" : " (status not queried)") + "\n";
                size_t w = 0;
                for (auto& r : rows) w = std::max(w, r.first.size());
                for (auto& r : rows) c.out += "    " + (r.second.empty() ? r.first : pad(r.first, w) + " " + r.second) + "\n";
            }
            // Local branches pulling from here.
            std::vector<std::pair<std::string, std::string>> pulls;
            G<git_branch_iterator> bi;
            if (git_branch_iterator_new(bi.out(), repo, GIT_BRANCH_LOCAL) == 0) {
                git_reference* br;
                git_branch_t bt;
                while (git_branch_next(&br, &bt, bi.get()) == 0) {
                    std::string bn = git_reference_shorthand(br);
                    git_reference_free(br);
                    if (cfg_str("branch." + bn + ".remote") != name) continue;
                    std::vector<std::string> ms = cfg_all(*this, "branch." + bn + ".merge");
                    if (ms.empty()) continue;
                    bool reb = cfg_bool("branch." + bn + ".rebase", cfg_bool("pull.rebase", false));
                    std::string m = ms[0];
                    pulls.push_back({bn, std::string(reb ? "rebases onto remote " : "merges with remote ") + pretty(m)});
                }
            }
            std::sort(pulls.begin(), pulls.end());
            if (!pulls.empty()) {
                c.out += std::string(pulls.size() == 1 ? "  Local branch configured for 'git pull':\n"
                                                       : "  Local branches configured for 'git pull':\n");
                size_t w = 0;
                for (auto& p : pulls) w = std::max(w, p.first.size());
                for (auto& p : pulls) c.out += "    " + pad(p.first, w) + " " + p.second + "\n";
            }
            // What push sends.
            std::vector<Spec> pspecs = remote_specs(*this, name, true);
            if (!pspecs.empty()) {
                c.out += std::string(pspecs.size() == 1 ? "  Local ref configured for 'git push'"
                                                        : "  Local refs configured for 'git push'") +
                         (queried ? "" : " (status not queried)") + ":\n";
                for (auto& sp : pspecs)
                    c.out += "    " + std::string(sp.force ? "+" : "") + pretty(sp.src) + " pushes to " +
                             pretty(sp.dst.empty() ? sp.src : sp.dst) + "\n";
            } else if (!queried) {
                c.out += "  Local ref configured for 'git push' (status not queried):\n"
                         "    (matching) pushes to (matching)\n";
            } else {
                std::vector<std::pair<std::string, std::string>> rows2;
                for (auto& [ref, sym] : all_refs(repo)) {
                    if (sym || !starts(ref, "refs/heads/") || !remote_heads.count(ref)) continue;
                    git_oid lid;
                    ref_id(*this, ref, lid);
                    const RHead* rh = L.head(ref);
                    std::string st;
                    if (git_oid_equal(&lid, &rh->id)) st = "up to date";
                    else if (has_object(*this, rh->id) && ancestor_of(*this, rh->id, lid)) st = "fast-forwardable";
                    else st = "local out of date";
                    rows2.push_back({ref.substr(11), st});
                }
                if (!rows2.empty()) {
                    c.out += std::string(rows2.size() == 1 ? "  Local ref configured for 'git push':\n"
                                                           : "  Local refs configured for 'git push':\n");
                    size_t w = 0;
                    for (auto& r : rows2) w = std::max(w, r.first.size());
                    for (auto& r : rows2) c.out += "    " + pad(r.first, w) + " pushes to " + pad(r.first, w) + " (" + r.second + ")\n";
                }
            }
        }
        return rc;
    }
    if (sub == "update") {
        bool prune = false;
        std::vector<std::string> names;
        for (auto& s : args) {
            if (s == "-p" || s == "--prune") prune = true;
            else names.push_back(s);
        }
        std::vector<std::string> list;
        if (names.empty()) names.push_back("default");
        for (auto& n : names) {
            std::vector<std::string> group = cfg_all(*this, "remotes." + n);
            if (!group.empty()) {
                for (auto& gname : group)
                    for (auto& w : words(gname)) list.push_back(w);
            } else if (n == "default") {
                for (auto& r : remote_names(*this))
                    if (!cfg_bool("remote." + r + ".skipdefaultupdate", false)) list.push_back(r);
            } else {
                list.push_back(n);
            }
        }
        int rc = 0;
        for (auto& r : list) {
            if (list.size() > 1) c.out += "Fetching " + r + "\n";
            Link L(*this);
            resolve(*this, L, r, false);
            FetchOpts o;
            o.prune = prune ? 1 : -1;
            o.rla = "fetch --multiple" + std::string(prune ? " --prune" : "") + " " + r;
            int x = fetch_remote(*this, L, {}, o, nullptr);
            if (x) rc = 1;
        }
        return rc;
    }
    c.err += "error: unknown subcommand: `" + sub + "'\n" + usage;
    return 129;
}

// ── fetch ──

namespace {

const char* kFetchUsage =
    "usage: git fetch [<options>] [<repository> [<refspec>...]]\n"
    "   or: git fetch [<options>] <group>\n"
    "   or: git fetch --multiple [<options>] [(<repository> | <group>)...]\n"
    "   or: git fetch --all [<options>]\n\n";

// Options fetch and pull share. True when s was one.
bool fetch_option(Git& g, const std::vector<std::string>& a, size_t& i, FetchOpts& o, bool& all) {
    const std::string& s = a[i];
    std::string v;
    if (s == "--all") all = true;
    else if (s == "-p" || s == "--prune") o.prune = 1;
    else if (s == "--no-prune") o.prune = 0;
    else if (s == "-P" || s == "--prune-tags") o.prune_tags = 1, o.prune = o.prune < 0 ? 1 : o.prune;
    else if (s == "--no-prune-tags") o.prune_tags = 0;
    else if (s == "-t" || s == "--tags") o.tags = 1, o.tags_given = true;
    else if (s == "--no-tags") o.tags = -1, o.tags_given = true;
    else if (s == "-f" || s == "--force") o.force = true;
    else if (s == "--dry-run") o.dry = true;
    else if (s == "-a" || s == "--append") o.append = true;
    else if (s == "-u" || s == "--update-head-ok") o.update_head_ok = true;
    else if (s == "--no-write-fetch-head") o.write_head = false;
    else if (s == "--write-fetch-head") o.write_head = true;
    else if (take_value(a, i, "", "--depth", v) || take_value(a, i, "", "--deepen", v)) o.depth = atoi(v.c_str());
    else if (s == "--unshallow") {
        o.depth = GIT_FETCH_DEPTH_UNSHALLOW;
    } else if (take_value(a, i, "", "--filter", v)) {
        g.warning("filtering not recognized by server, ignoring");
    } else if (take_value(a, i, "-j", "--jobs", v) || take_value(a, i, "", "--upload-pack", v) ||
               take_value(a, i, "-o", "--server-option", v) || take_value(a, i, "", "--negotiation-tip", v) ||
               take_value(a, i, "", "--shallow-since", v) || take_value(a, i, "", "--shallow-exclude", v) ||
               take_value(a, i, "", "--refmap", v) || starts(s, "--recurse-submodules")) {
    } else if (s == "-k" || s == "--keep" || s == "--progress" || s == "--no-progress" || s == "-4" || s == "-6" ||
               s == "--ipv4" || s == "--ipv6" || s == "--atomic" || s == "--no-recurse-submodules" ||
               s == "--show-forced-updates" || s == "--no-show-forced-updates" || s == "--auto-maintenance" ||
               s == "--no-auto-maintenance" || s == "--auto-gc" || s == "--no-auto-gc" || s == "--update-shallow" ||
               s == "--set-upstream") {
    } else return false;
    return true;
}

}   // namespace

int Git::cmd_fetch(std::vector<std::string> a) {
    FetchOpts o;
    bool all = false, multiple = false, dashdash = false;
    std::vector<std::string> pos;
    std::string env_rla = c.sh->get("GIT_REFLOG_ACTION");
    o.rla = "fetch";
    for (auto& s : a) o.rla += " " + s;
    if (!env_rla.empty()) o.rla = env_rla;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (dashdash || s.empty() || s[0] != '-') pos.push_back(s);
        else if (s == "--") dashdash = true;
        else if (s == "-q" || s == "--quiet") o.verbosity = -1;
        else if (s == "-v" || s == "--verbose" || s == "-vv") o.verbosity = 1;
        else if (s == "--multiple") multiple = true;
        else if (!fetch_option(*this, a, i, o, all)) return unknown_option(*this, s, kFetchUsage);
    }
    if (!open(false)) return 128;
    std::vector<std::string> list;
    if (all) {
        if (!pos.empty()) return fatal("fetch --all does not take a repository argument");
        for (auto& r : remote_names(*this))
            if (!cfg_bool("remote." + r + ".skipfetchall", false)) list.push_back(r);
        if (list.empty()) return 0;
    } else if (multiple) {
        for (auto& p : pos) {
            std::vector<std::string> group = cfg_all(*this, "remotes." + p);
            if (group.empty()) list.push_back(p);
            for (auto& gname : group)
                for (auto& w : words(gname)) list.push_back(w);
        }
    }
    if (all || multiple) {
        int rc = 0;
        for (auto& r : list) {
            if (list.size() > 1 && o.verbosity >= 0) c.out += "Fetching " + r + "\n";
            Link L(*this);
            resolve(*this, L, r, false);
            FetchOpts each = o;
            if (fetch_remote(*this, L, {}, each, nullptr)) rc = 1;
        }
        return rc;
    }
    std::string r;
    if (!pos.empty()) {
        r = pos[0];
        // A group of remotes (remotes.<name>).
        std::vector<std::string> group = remote_exists(*this, r) ? std::vector<std::string>() : cfg_all(*this, "remotes." + r);
        if (!group.empty()) {
            std::vector<std::string> args = {"--multiple"};
            for (auto& x : a)
                if (x != r) args.push_back(x);
            args.push_back(r);
            return cmd_fetch(args);
        }
    } else {
        // No remote to fall back on: git fetches from none, quietly.
        r = default_remote(*this);
        if (!remote_exists(*this, r)) return 0;
    }
    Link L(*this);
    resolve(*this, L, r, false);
    std::vector<std::string> specs(pos.size() > 1 ? pos.begin() + 1 : pos.end(), pos.end());
    return fetch_remote(*this, L, specs, o, nullptr);
}

// ── pull ──

int Git::cmd_pull(std::vector<std::string> a) {
    static const char* usage = "usage: git pull [<options>] [<repository> [<refspec>...]]\n\n";
    FetchOpts o;
    o.update_head_ok = true;
    std::string ff;
    int rebase = -1, autostash = -1;   // rebase: 1 true, 2 interactive, 3 merges
    bool all = false, dashdash = false;
    std::vector<std::string> pos, margs, rargs;   // rargs: what goes on to git rebase
    auto rebase_value = [](std::string v) {
        v = to_lower(v);
        if (v == "false" || v == "no" || v == "off" || v == "0") return 0;
        if (v == "interactive" || v == "i") return 2;
        if (v == "merges" || v == "m") return 3;
        return 1;
    };
    std::string rla = c.sh->get("GIT_REFLOG_ACTION");
    if (rla.empty()) {
        rla = "pull";
        for (auto& s : a) rla += " " + s;
    }
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-') pos.push_back(s);
        else if (s == "--") dashdash = true;
        else if (s == "-q" || s == "--quiet") o.verbosity = -1, margs.push_back("-q");
        else if (s == "-v" || s == "--verbose") o.verbosity = 1;
        else if (s == "--ff-only" || s == "--ff" || s == "--no-ff") ff = s;
        else if (s == "-r" || s == "--rebase") rebase = 1;
        else if (starts(s, "--rebase=")) rebase = rebase_value(s.substr(9));
        else if (s == "--no-rebase") rebase = 0;
        else if (s == "--autostash") autostash = 1, margs.push_back(s);
        else if (s == "--no-autostash") autostash = 0, margs.push_back(s);
        else if (s == "--stat" || s == "-n" || s == "--no-stat") margs.push_back(s), rargs.push_back(s);
        else if (s == "--signoff") margs.push_back(s), rargs.push_back(s);
        else if (s == "--squash" || s == "--no-squash" || s == "--commit" || s == "--no-commit" || s == "-e" ||
                 s == "--edit" || s == "--no-edit" || s == "--stat" || s == "-n" || s == "--no-stat" ||
                 s == "--summary" || s == "--no-summary" || starts(s, "--log") || s == "--no-log" ||
                 s == "--signoff" || s == "--no-signoff" || s == "--verify" || s == "--no-verify" ||
                 s == "--allow-unrelated-histories" ||
                 starts(s, "--cleanup") || s == "--no-gpg-sign")
            margs.push_back(s);
        else if (take_value(a, i, "-s", "--strategy", v)) margs.insert(margs.end(), {"-s", v}), rargs.push_back("--strategy=" + v);
        else if (take_value(a, i, "-X", "--strategy-option", v))
            margs.insert(margs.end(), {"-X", v}), rargs.push_back("--strategy-option=" + v);
        else if (!fetch_option(*this, a, i, o, all)) return unknown_option(*this, s, usage);
    }
    if (!open()) return 128;
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) == 0 && git_index_has_conflicts(idx.get())) {
        error("Pulling is not possible because you have unmerged files.");
        hint("Fix them up in the work tree, and then use 'git add/rm <file>'\n"
             "as appropriate to mark resolution and make a commit.");
        return fatal("Exiting because of an unresolved conflict.");
    }
    if (vfs::exists(gitdir + "/MERGE_HEAD")) {
        error("You have not concluded your merge (MERGE_HEAD exists).");
        hint("Please, commit your changes before merging.");
        return fatal("Exiting because of unfinished merge.");
    }
    std::string cur = head_name();
    if (ff.empty()) {
        std::string pf = to_lower(cfg_str("pull.ff"));
        if (pf == "only") ff = "--ff-only";
        else if (pf == "true" || pf == "yes" || pf == "on" || pf == "1") ff = "--ff";
        else if (pf == "false" || pf == "no" || pf == "off" || pf == "0") ff = "--no-ff";
    }
    bool rebase_unspecified = false;
    if (rebase < 0) {
        std::string rv = cur.empty() ? "" : cfg_str("branch." + cur + ".rebase");
        if (rv.empty()) rv = cfg_str("pull.rebase");
        if (rv.empty()) rebase_unspecified = true, rebase = 0;
        else rebase = rebase_value(rv);
    }
    if (rebase == 3) return fatal("'git pull --rebase=merges' is not available in OpenCodeNX's git yet");
    if (autostash < 0) autostash = cfg_bool("rebase.autoStash", false) ? 1 : 0;
    // A rebase needs a clean tree (unless stashed), and where the branch
    // forked from its upstream, which the fetch is about to move.
    git_oid fork_point{};
    bool have_fork_point = false;
    if (rebase > 0) {
        if (!autostash && !clean_work_tree(*this, "pull with rebase", true)) return 128;
        G<git_commit> h;
        std::string track;
        std::string br = cur.empty() ? "" : cfg_str("branch." + cur + ".merge");
        std::string rem = pos.empty() ? (cur.empty() ? "" : cfg_str("branch." + cur + ".remote")) : pos[0];
        if (pos.size() > 1) br = pos[1].substr(0, pos[1].find(':'));
        if (starts(br, "refs/heads/")) br = br.substr(11);
        if (!br.empty() && !rem.empty() && rem != ".") track = "refs/remotes/" + rem + "/" + br;
        else if (!br.empty() && rem == ".") track = "refs/heads/" + br;
        if (!track.empty() && head_commit(h)) have_fork_point = fork_point_of(*this, track, git_commit_id(h.get()), fork_point);
    }
    // The fetch.
    o.rla = rla;
    std::string r;
    if (all) {
        std::vector<std::string> fa = {"--all"};
        if (o.verbosity < 0) fa.push_back("-q");
        int rc = cmd_fetch(fa);
        if (rc) return rc;
        r = default_remote(*this);
    } else {
        r = pos.empty() ? default_remote(*this) : pos[0];
    }
    Link L(*this);
    std::vector<std::string> specs(pos.size() > 1 ? pos.begin() + 1 : pos.end(), pos.end());
    std::vector<MergeHead> merges;
    if (!pos.empty() || remote_exists(*this, r)) {   // else git's fetch fetches nothing
        resolve(*this, L, r, false);
        int rc = fetch_remote(*this, L, specs, o, &merges);
        if (rc) return rc;
    }
    if (o.dry) return 0;
    if (merges.empty()) {
        std::string up_remote = cur.empty() ? "" : cfg_str("branch." + cur + ".remote");
        std::vector<std::string> ups = cur.empty() ? std::vector<std::string>() : cfg_all(*this, "branch." + cur + ".merge");
        if (!specs.empty()) {
            c.err += std::string(rebase > 0 ? "There is no candidate for rebasing against among the refs that you just fetched.\n"
                                            : "There are no candidates for merging among the refs that you just fetched.\n") +
                     "Generally this means that you provided a wildcard refspec which had no\nmatches on the remote end.\n";
        } else if (!pos.empty() && !cur.empty() && (up_remote.empty() || up_remote != pos[0])) {
            c.err += "You asked to pull from the remote '" + pos[0] +
                     "', but did not specify\na branch. Because this is not the default configured remote\n"
                     "for your current branch, you must specify a branch on the command line.\n";
        } else if (cur.empty()) {
            c.err += std::string("You are not currently on a branch.\n") +
                     (rebase > 0 ? "Please specify which branch you want to rebase against.\n"
                                 : "Please specify which branch you want to merge with.\n") +
                     "See git-pull(1) for details.\n\n    git pull <remote> <branch>\n\n";
        } else if (ups.empty()) {
            std::vector<std::string> rs = remote_names(*this);
            std::string rn = rs.size() == 1 ? rs[0] : "<remote>";
            c.err += std::string("There is no tracking information for the current branch.\n") +
                     (rebase > 0 ? "Please specify which branch you want to rebase against.\n"
                                 : "Please specify which branch you want to merge with.\n") +
                     "See git-pull(1) for details.\n\n    git pull <remote> <branch>\n\n"
                     "If you wish to set tracking information for this branch you can do so with:\n\n"
                     "    git branch --set-upstream-to=" + rn + "/<branch> " + cur + "\n\n";
        } else {
            c.err += "Your configuration specifies to merge with the ref '" + ups[0] +
                     "'\nfrom the remote, but no such ref was fetched.\n";
        }
        return 1;
    }
    const MergeHead& mh = merges[0];
    std::string note = mh.note;
    if (ends(note, " of .")) note.resize(note.size() - 5);
    merge_action = rla;
    merge_msg = "Merge " + note;
    merge_label = hex(&mh.id);
    if (merges.size() > 1) return fatal("OpenCodeNX's git merges one branch at a time: pull them one after another");
    if (!unborn()) {
        G<git_commit> head;
        head_commit(head);
        git_oid ours = *git_commit_id(head.get()), theirs;
        if (!peel_commit(*this, mh.id, theirs)) theirs = mh.id;
        bool can_ff = ancestor_of(*this, ours, theirs), up_to_date = ancestor_of(*this, theirs, ours);
        bool divergent = !can_ff && !up_to_date;
        if (ff == "--ff-only") {
            if (divergent) {
                hint("Diverging branches can't be fast-forwarded, you need to either:\n\n\tgit merge --no-ff\n\nor:\n\n"
                     "\tgit rebase\n\nDisable this message with \"git config advice.diverging false\"");
                return fatal("Not possible to fast-forward, aborting.");
            }
            rebase = 0;
        }
        if (ff.empty() && rebase_unspecified && divergent) {
            hint("You have divergent branches and need to specify how to reconcile them.\n"
                 "You can do so by running one of the following commands sometime before\n"
                 "your next pull:\n\n"
                 "  git config pull.rebase false  # merge\n"
                 "  git config pull.rebase true   # rebase\n"
                 "  git config pull.ff only       # fast-forward only\n\n"
                 "You can replace \"git config\" with \"git config --global\" to set a default\n"
                 "preference for all repositories. You can also pass --rebase, --no-rebase,\n"
                 "or --ff-only on the command line to override the configured default per\n"
                 "invocation.");
            return fatal("Need to specify how to reconcile divergent branches.");
        }
        if (rebase > 0 && !can_ff) {
            // git rebase --onto <what was fetched> <the fork point, or it>.
            std::vector<std::string> ra;
            if (o.verbosity < 0) ra.push_back("-q");
            else if (o.verbosity > 0) ra.push_back("-v");
            if (rebase == 2) ra.push_back("--interactive");
            ra.insert(ra.end(), rargs.begin(), rargs.end());
            ra.push_back(autostash ? "--autostash" : "--no-autostash");
            ra.insert(ra.end(), {"--onto", hex(&theirs), have_fork_point ? hex(&fork_point) : hex(&theirs)});
            bool had = c.sh->isset("GIT_REFLOG_ACTION");
            std::string old = c.sh->get("GIT_REFLOG_ACTION");
            c.sh->setvar("GIT_REFLOG_ACTION", rla);
            std::string fetched;
            fetched.swap(c.err);
            live_err(c, fetched);   // the fetch's report first, as git's own process prints it
            int rc = cmd_rebase(ra);
            if (had) c.sh->setvar("GIT_REFLOG_ACTION", old);
            else c.sh->unsetvar("GIT_REFLOG_ACTION");
            return rc;
        }
        if (rebase > 0) ff = "--ff-only";
    }
    std::vector<std::string> args = margs;
    if (!ff.empty()) args.push_back(ff);
    args.push_back(hex(&mh.id));
    return cmd_merge(args);
}

// ── clone ──

// git's guess_dir_name: "https://host/a/b.git" clones into "b".
std::string guess_dir(const std::string& repo, bool bare) {
    size_t start = 0, end = repo.size();
    size_t sp = repo.find("://");
    if (sp != std::string::npos) start = sp + 3;
    size_t p = start;
    while (p < end && repo[p] != '/' && repo[p] != '@') p++;
    if (p < end && repo[p] == '@') start = p + 1;
    while (start < end && (repo[end - 1] == '/' || isspace((unsigned char)repo[end - 1]))) end--;
    if (end - start > 5 && repo[end - 5] == '/' && repo.compare(end - 4, 4, ".git") == 0) {
        end -= 5;
        while (start < end && repo[end - 1] == '/') end--;
    }
    std::string mid = repo.substr(start, end - start);
    if (mid.find('/') == std::string::npos && mid.find(':') != std::string::npos) {
        size_t q = end;
        while (start < q && isdigit((unsigned char)repo[q - 1])) q--;
        if (start < q && repo[q - 1] == ':') end = q - 1;
    }
    p = end;
    while (start < p && repo[p - 1] != '/' && repo[p - 1] != ':') p--;
    std::string name = repo.substr(p, end - p);
    if (ends(name, ".git")) name.resize(name.size() - 4);
    if (name.empty()) return "";
    return bare ? name + ".git" : name;
}

namespace {

bool dir_empty(const std::string& v) {
    std::vector<vfs::Entry> es;
    return vfs::list_dir(v, es) && es.empty();
}

}   // namespace

// A new repository's packed-refs, as git clone writes it: sorted, with the
// commit each annotated tag peels to.
static void write_packed_refs(Git& g, std::vector<std::pair<std::string, git_oid>> refs) {
    if (refs.empty()) return;
    std::sort(refs.begin(), refs.end(), [](const std::pair<std::string, git_oid>& a,
                                           const std::pair<std::string, git_oid>& b) { return a.first < b.first; });
    std::string out = "# pack-refs with: peeled fully-peeled sorted \n";
    for (auto& r : refs) {
        out += g.hex(&r.second) + " " + r.first + "\n";
        G<git_object> o, peeled;
        if (git_object_lookup(o.out(), g.repo, &r.second, GIT_OBJECT_ANY) == 0 && git_object_type(o.get()) == GIT_OBJECT_TAG &&
            git_object_peel(peeled.out(), o.get(), GIT_OBJECT_ANY) == 0) {
            git_object* p = peeled.get();
            G<git_object> deeper;
            while (git_object_type(p) == GIT_OBJECT_TAG && git_tag_target(deeper.out(), (git_tag*)p) == 0) {
                peeled = std::move(deeper);
                p = peeled.get();
            }
            out += "^" + g.hex(git_object_id(p)) + "\n";
        }
    }
    vfs::write_file(g.commondir + "/packed-refs", out);
}

int Git::cmd_clone(std::vector<std::string> a) {
    static const char* usage = "usage: git clone [<options>] [--] <repo> [<dir>]\n\n";
    bool quiet = false, bare = false, mirror = false, no_checkout = false, single = false, no_single = false,
         no_tags = false, dashdash = false;
    std::string origin, branch, tmpl, sep;
    int depth = 0;
    std::vector<std::string> configs, pos, recurse;
    bool recursive = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-') pos.push_back(s);
        else if (s == "--") dashdash = true;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "-n" || s == "--no-checkout") no_checkout = true;
        else if (s == "--bare") bare = true;
        else if (s == "--mirror") mirror = bare = true;
        else if (s == "--single-branch") single = true;
        else if (s == "--no-single-branch") no_single = true;
        else if (s == "--no-tags") no_tags = true;
        else if (s == "--tags") no_tags = false;
        else if (take_value(a, i, "-o", "--origin", v)) origin = v;
        else if (take_value(a, i, "-b", "--branch", v)) branch = v;
        else if (take_value(a, i, "-c", "--config", v)) configs.push_back(v);
        else if (take_value(a, i, "", "--depth", v)) depth = atoi(v.c_str());
        else if (take_value(a, i, "", "--template", v)) tmpl = v;
        else if (take_value(a, i, "", "--filter", v)) warning("filtering not recognized by server, ignoring");
        else if (take_value(a, i, "", "--separate-git-dir", v)) sep = v;
        else if (s == "--recurse-submodules" || s == "--recursive" || s == "--recurse") recursive = true;
        else if (starts(s, "--recurse-submodules=") || starts(s, "--recursive=")) {
            recursive = true;
            recurse.push_back(s.substr(s.find('=') + 1));
        } else if (s == "--no-recurse-submodules") recursive = false, recurse.clear();
        else if (take_value(a, i, "-u", "--upload-pack", v) || take_value(a, i, "", "--reference", v) ||
                 take_value(a, i, "", "--reference-if-able", v) || take_value(a, i, "-j", "--jobs", v) ||
                 take_value(a, i, "", "--shallow-since", v) || take_value(a, i, "", "--shallow-exclude", v) ||
                 take_value(a, i, "", "--server-option", v) || take_value(a, i, "", "--bundle-uri", v) ||
                 take_value(a, i, "", "--ref-format", v)) {
        } else if (s == "-v" || s == "--verbose" || s == "-l" || s == "--local" || s == "--no-local" || s == "-s" ||
                   s == "--shared" || s == "--no-hardlinks" || s == "--dissociate" || s == "--progress" ||
                   s == "--no-progress" || s == "--shallow-submodules" || s == "--no-shallow-submodules" ||
                   s == "--remote-submodules" || s == "--sparse" || s == "--also-filter-submodules" || s == "-4" ||
                   s == "-6" || s == "--ipv4" || s == "--ipv6" || s == "--reject-shallow" || s == "--no-reject-shallow") {
        } else return unknown_option(*this, s, usage);
    }
    if (pos.empty()) {
        c.err += "fatal: You must specify a repository to clone.\n\n" + std::string(usage);
        return 129;
    }
    if (pos.size() > 2) {
        c.err += "fatal: Too many arguments.\n\n" + std::string(usage);
        return 129;
    }
    if (origin.empty()) origin = cfg_str("clone.defaultremotename", "origin");
    int valid = 0;
    git_remote_name_is_valid(&valid, origin.c_str());
    if (!valid) return fatal("'" + origin + "' is not a valid remote name");
    const std::string& url = pos[0];
    bool local = is_local(url);
    std::string stored = url;
    if (local) {
        std::string v = local_vpath(url, cwd);
        if (find_repo_dir(v).empty()) return fatal("repository '" + url + "' does not exist");
        if (!is_file_url(url)) stored = v;
    }
    std::string dir = pos.size() > 1 ? pos[1] : guess_dir(url, bare);
    if (dir.empty()) return fatal("No directory name could be guessed.\nPlease specify a directory on the command line");
    std::string dest = vfs::normalize(cwd, dir);
    if (vfs::exists(dest) && !(vfs::is_dir(dest) && dir_empty(dest)))
        return fatal("destination path '" + dir + "' already exists and is not an empty directory.");
    if (!quiet) say(*this, std::string("Cloning into ") + (bare ? "bare repository '" : "'") + dir + "'...\n");
    // A submodule command clones local repositories only with protocol.file.allow=always.
    if (deny_local && local) return fatal("transport 'file' not allowed");
    std::string sep_dir = sep.empty() ? "" : vfs::normalize(cwd, sep);
    if (!sep_dir.empty() && vfs::exists(sep_dir) && !(vfs::is_dir(sep_dir) && dir_empty(sep_dir)))
        return fatal("'" + sep + "' already exists");
    c.before_write(dest);
    if (!sep_dir.empty()) c.before_write(sep_dir);
    bool created = !vfs::exists(dest), sep_created = !sep_dir.empty() && !vfs::exists(sep_dir);
    auto cleanup = [&]() {
        if (repo) {
            git_repository_free(repo);
            repo = nullptr;
        }
        if (sep_created) vfs::remove_tree(sep_dir);
        if (created) {
            vfs::remove_tree(dest);
            return;
        }
        std::vector<vfs::Entry> es;
        if (vfs::list_dir(dest, es))
            for (auto& e : es) vfs::remove_tree(vfs::join(dest, e.name));
    };
    // The new repository.
    std::string init_branch = cfg_str("init.defaultbranch", "master");
    git_repository_init_options io = GIT_REPOSITORY_INIT_OPTIONS_INIT;
    io.flags = GIT_REPOSITORY_INIT_MKPATH | GIT_REPOSITORY_INIT_EXTERNAL_TEMPLATE;
    if (bare) io.flags |= GIT_REPOSITORY_INIT_BARE;
    io.initial_head = init_branch.c_str();
    std::string tg, wd_real = gp(dest);
    if (!tmpl.empty()) {
        tg = gp(vfs::normalize(cwd, tmpl));
        io.template_path = tg.c_str();
    }
    if (!sep_dir.empty() && !bare) {
        // The repository elsewhere, and a .git file in the work tree naming it.
        io.flags |= GIT_REPOSITORY_INIT_NO_DOTGIT_DIR | GIT_REPOSITORY_INIT_RELATIVE_GITLINK;
        io.workdir_path = wd_real.c_str();
    }
    if (git_repository_init_ext(&repo, gp(!sep_dir.empty() && !bare ? sep_dir : dest).c_str(), &io) < 0) {
        int rc = gfail();
        cleanup();
        return rc;
    }
    gitdir = bare ? dest : !sep_dir.empty() ? sep_dir : vfs::join(dest, ".git");
    commondir = gitdir;
    workdir = bare ? "" : dest;
    prefix.clear();
    if (!vfs::exists(gitdir + "/branches")) vfs::mkdirs(gitdir + "/branches");
    G<git_config> cfg = local_cfg(*this, repo);
    for (auto& kv : configs) {
        size_t eq = kv.find('=');
        std::string k = kv.substr(0, eq), val = eq == std::string::npos ? "true" : kv.substr(eq + 1);
        git_config_set_multivar(cfg.get(), k.c_str(), "^$", val.c_str());
    }
    std::string sec = "remote." + origin;
    git_config_set_string(cfg.get(), (sec + ".url").c_str(), stored.c_str());
    if (mirror) git_config_set_bool(cfg.get(), (sec + ".mirror").c_str(), 1);
    if (no_tags) git_config_set_string(cfg.get(), (sec + ".tagOpt").c_str(), "--no-tags");
    Link L(*this);
    L.name = origin;
    L.url = stored;
    if (!prepare(L, cwd) || !connect(L, GIT_DIRECTION_FETCH)) {
        cleanup();
        return 128;
    }
    // Which branch HEAD names over there.
    const RHead* rh = L.head("HEAD");
    std::string head_ref;
    bool detach = false;
    git_oid detach_at{};
    if (rh && !rh->symref.empty()) {
        head_ref = rh->symref;
    } else if (rh) {
        for (auto& h : L.heads)
            if (starts(h.name, "refs/heads/") && git_oid_equal(&h.id, &rh->id) &&
                (head_ref.empty() || h.name == "refs/heads/" + init_branch))
                head_ref = h.name;
        if (head_ref.empty()) detach = true, detach_at = rh->id;
    }
    bool empty = true;
    for (auto& h : L.heads)
        if (starts(h.name, "refs/")) empty = false;
    if (!branch.empty() && !empty) {
        if (L.head("refs/heads/" + branch)) {
            head_ref = "refs/heads/" + branch;
            detach = false;
        } else if (const RHead* t = L.head("refs/tags/" + branch)) {
            const RHead* peeled = L.head("refs/tags/" + branch + "^{}");
            detach = true;
            detach_at = peeled ? peeled->id : t->id;
            head_ref = "refs/tags/" + branch;
        } else {
            if (single || (depth > 0 && !no_single)) warning("Could not find remote branch " + branch + " to clone.");
            fatal("Remote branch " + branch + " not found in upstream " + origin);
            cleanup();
            return 128;
        }
    }
    if (depth > 0 && !no_single) single = true;   // even where --depth is then ignored, as git does
    if (depth > 0 && local && !is_file_url(url)) {
        warning("--depth is ignored in local clones; use file:// instead.");
        depth = 0;
    }
    bool head_is_branch = starts(head_ref, "refs/heads/") && L.head(head_ref);
    // Fetch refspec and what to download.
    std::vector<std::string> srcs;
    if (mirror) {
        git_config_set_multivar(cfg.get(), (sec + ".fetch").c_str(), "^$", "+refs/*:refs/*");
        for (auto& h : L.heads)
            if (starts(h.name, "refs/") && !ends(h.name, "^{}")) srcs.push_back(h.name);
    } else {
        std::string fspec;
        if (single && head_is_branch)
            fspec = "+" + head_ref + ":refs/remotes/" + origin + "/" + head_ref.substr(11);
        else if (!single)
            fspec = "+refs/heads/*:refs/remotes/" + origin + "/*";
        if (!bare && !fspec.empty()) git_config_set_multivar(cfg.get(), (sec + ".fetch").c_str(), "^$", fspec.c_str());
        for (auto& h : L.heads) {
            if (starts(h.name, "refs/heads/") && (!single || h.name == head_ref)) srcs.push_back(h.name);
            if (starts(h.name, "refs/tags/") && !ends(h.name, "^{}") &&
                ((!single && !no_tags) || (single && h.name == head_ref)))
                srcs.push_back(h.name);
        }
    }
    if (!srcs.empty() && !download(L, srcs, depth)) {
        int rc = fail(L);
        cleanup();
        return rc;
    }
    std::string msg = "clone: from " + stored;
    std::vector<git_oid> tips;
    // Like git, the refs a clone fetched go straight into packed-refs (no reflogs).
    std::vector<std::pair<std::string, git_oid>> fetched;
    for (auto& h : L.heads) {
        if (std::find(srcs.begin(), srcs.end(), h.name) == srcs.end()) continue;
        tips.push_back(h.id);
        std::string to = h.name;
        if (!mirror && !bare && starts(h.name, "refs/heads/")) to = "refs/remotes/" + origin + "/" + h.name.substr(11);
        fetched.push_back({to, h.id});
    }
    write_packed_refs(*this, fetched);
    if (local && depth > 0) shallow_local(*this, tips, depth);
    // A single branch: the tags its history has.
    if (single && !no_tags && !mirror) {
        std::vector<Ent> none, more;
        follow_tags(*this, L, none, more);
        std::vector<std::string> need;
        for (auto& e : more)
            if (!has_object(*this, e.id)) need.push_back(e.src);
        if (!need.empty()) {
            git_remote_disconnect(L.r.get());
            download(L, need, 0);
        }
        for (auto& e : more) {
            G<git_reference> r;
            if (has_object(*this, e.id)) git_reference_create(r.out(), repo, e.src.c_str(), &e.id, 1, msg.c_str());
        }
    }
    // HEAD and the branch.
    if (empty) {
        std::string b = rh && starts(rh->symref, "refs/heads/") ? rh->symref.substr(11) : init_branch;
        G<git_reference> r;
        git_reference_symbolic_create(r.out(), repo, "HEAD", ("refs/heads/" + b).c_str(), 1, nullptr);
        if (!bare) {
            git_config_set_string(cfg.get(), ("branch." + b + ".remote").c_str(), origin.c_str());
            git_config_set_string(cfg.get(), ("branch." + b + ".merge").c_str(), ("refs/heads/" + b).c_str());
        }
        warning("You appear to have cloned an empty repository.");
    } else if (detach) {
        G<git_reference> r;
        git_reference_create(r.out(), repo, "HEAD", &detach_at, 1, msg.c_str());
    } else if (head_is_branch) {
        const RHead* hb = L.head(head_ref);
        G<git_reference> r, b;
        git_reference_symbolic_create(r.out(), repo, "HEAD", head_ref.c_str(), 1, nullptr);
        if (!bare) {
            std::string rhead = "refs/remotes/" + origin + "/HEAD";
            G<git_reference> s;
            git_reference_symbolic_create(s.out(), repo, rhead.c_str(),
                                          ("refs/remotes/" + origin + "/" + head_ref.substr(11)).c_str(), 1, msg.c_str());
            git_reference_create(b.out(), repo, head_ref.c_str(), &hb->id, 1, msg.c_str());
            git_config_set_string(cfg.get(), ("branch." + head_ref.substr(11) + ".remote").c_str(), origin.c_str());
            git_config_set_string(cfg.get(), ("branch." + head_ref.substr(11) + ".merge").c_str(), head_ref.c_str());
        }
    }
    if (local && !is_file_url(url) && !quiet) c.err += "done.\n";
    if (!bare && !no_checkout && !empty) {
        git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
        co.checkout_strategy = GIT_CHECKOUT_FORCE;
        if (git_checkout_head(repo, &co) < 0) return gfail("unable to checkout working tree");
    }
    if (recursive && !bare && !no_checkout && !empty) {
        // git clone --recurse-submodules: submodule.active, then update --init --recursive.
        if (recurse.empty()) recurse.push_back(".");
        for (auto& r : recurse) git_config_set_multivar(cfg.get(), "submodule.active", "^$", r.c_str());
        Git sg(c);
        sg.cwd = dest;
        sg.overrides = overrides;
        std::vector<std::string> args = {"update", "--init", "--recursive"};
        if (quiet) args.insert(args.begin(), "--quiet");
        if (depth > 0) args.push_back("--depth=" + std::to_string(depth));
        if (!c.err.empty()) {
            live_err(c, c.err);
            c.err.clear();
        }
        return sg.cmd_submodule(args);
    }
    return 0;
}

// ── push ──

namespace {

enum PushStatus { P_NONE, P_OK, P_UPTODATE, P_NONFF, P_EXISTS, P_FETCH_FIRST, P_NEEDS_FORCE, P_STALE, P_REMOTE, P_ATOMIC };

struct Upd {
    std::string src;   // the local ref (or the name typed); "" deletes
    std::string dst;   // the remote ref
    git_oid id{};      // what it becomes
    git_oid old{};     // what it is over there
    bool have_old = false, force = false, forced = false, del = false, lease = false;
    git_oid expect{};
    bool have_expect = false;
    int st = P_NONE;
    std::string msg;
    size_t order = 0;
};

// count_refspec_match: refs a short name matches, strong ones first.
std::vector<std::string> match_refs(const std::string& pat, const std::vector<std::string>& refs) {
    std::vector<std::string> strong, weak;
    for (auto& r : refs) {
        if (!name_score(pat, r)) continue;
        bool w = r.size() != pat.size() && pat.size() != r.size() - 5 && !starts(r, "refs/heads/") && !starts(r, "refs/tags/");
        (w ? weak : strong).push_back(r);
    }
    return strong.empty() ? weak : strong;
}

// The name of the ref a symbolic one ends at ("HEAD" → "refs/heads/x").
std::string resolved_name(Git& g, const std::string& name) {
    G<git_reference> r, res;
    if (git_reference_lookup(r.out(), g.repo, name.c_str()) < 0) return "";
    if (git_reference_type(r.get()) == GIT_REFERENCE_DIRECT) return name;
    std::string t = git_reference_symbolic_target(r.get());
    for (int depth = 0; depth < 5; depth++) {
        G<git_reference> n;
        if (git_reference_lookup(n.out(), g.repo, t.c_str()) < 0) return t;   // unborn
        if (git_reference_type(n.get()) == GIT_REFERENCE_DIRECT) return t;
        t = git_reference_symbolic_target(n.get());
    }
    return t;
}

const char* kDenyCurrent =
    "By default, updating the current branch in a non-bare repository\n"
    "is denied, because it will make the index and work tree inconsistent\n"
    "with what you pushed, and will require 'git reset --hard' to match\n"
    "the work tree to HEAD.\n"
    "\n"
    "You can set the 'receive.denyCurrentBranch' configuration variable\n"
    "to 'ignore' or 'warn' in the remote repository to allow pushing into\n"
    "its current branch; however, this is not recommended unless you\n"
    "arranged to update its work tree to match what you pushed in some\n"
    "other way.\n"
    "\n"
    "To squelch this message and still keep the default behaviour, set\n"
    "'receive.denyCurrentBranch' configuration variable to 'refuse'.";

const char* kDenyDelete =
    "By default, deleting the current branch is denied, because the next\n"
    "'git clone' won't result in any file checked out, causing confusion.\n"
    "\n"
    "You can set 'receive.denyDeleteCurrent' configuration variable to\n"
    "'warn' or 'ignore' in the remote repository to allow deleting the\n"
    "current branch, with or without a warning message.\n"
    "\n"
    "To squelch this message, you can set it to 'refuse'.";

// What a local repository's receive-pack says about the refs it is asked
// to change: git's update() checks, in its order.
void deny_current(Link& L, std::vector<Upd>& ups) {
    G<git_repository> rr;
    if (git_repository_open(rr.out(), L.lib.c_str()) < 0) return;
    bool bare = git_repository_is_bare(rr.get());
    std::string cur;
    G<git_reference> head;
    if (git_reference_lookup(head.out(), rr.get(), "HEAD") == 0 && git_reference_type(head.get()) == GIT_REFERENCE_SYMBOLIC)
        cur = git_reference_symbolic_target(head.get());
    G<git_config> cfg, snap;
    git_repository_config(cfg.out(), rr.get());
    if (cfg) git_config_snapshot(snap.out(), cfg.get());
    // receive.deny*: "" when not set.
    auto mode = [&](const char* key) -> std::string {
        const char* v = nullptr;
        if (!snap || git_config_get_string(&v, snap.get(), key) < 0 || !v) return "";
        std::string m = to_lower(v);
        if (m == "ignore" || m == "false" || m == "no" || m == "off" || m == "0") return "ignore";
        if (m == "true" || m == "yes" || m == "on" || m == "1") return "refuse";
        return m;
    };
    std::vector<std::string> lines;
    auto add = [&](const std::string& prefix, const std::string& text) {
        std::vector<std::string> ls = split(text, '\n');
        for (size_t i = 0; i < ls.size(); i++) lines.push_back(i == 0 ? prefix + ls[i] : ls[i]);
    };
    for (auto& u : ups) {
        if (u.st != P_OK) continue;
        bool checked_out = !cur.empty() && u.dst == cur;
        if (checked_out && !bare) {
            std::string m = mode("receive.denycurrentbranch");
            if (m == "warn") add("warning: ", "updating the current branch");
            else if (m.empty() || m == "refuse") {
                add("error: ", "refusing to update checked out branch: " + u.dst);
                if (m.empty()) add("error: ", kDenyCurrent);
                u.st = P_REMOTE;
                u.msg = "branch is currently checked out";
                continue;
            }
        }
        if (u.del && u.have_old) {
            const char* dv = nullptr;
            int deny_deletes = 0;
            if (snap && git_config_get_string(&dv, snap.get(), "receive.denydeletes") == 0)
                git_config_get_bool(&deny_deletes, snap.get(), "receive.denydeletes");
            if (deny_deletes && starts(u.dst, "refs/heads/")) {
                add("error: ", "denying ref deletion for " + u.dst);
                u.st = P_REMOTE;
                u.msg = "deletion prohibited";
                continue;
            }
            if (checked_out) {
                std::string m = mode("receive.denydeletecurrent");
                if (m == "warn") add("warning: ", "deleting the current branch");
                else if (m != "ignore") {
                    if (m.empty()) add("error: ", kDenyDelete);
                    add("error: ", "refusing to delete the current branch: " + u.dst);
                    u.st = P_REMOTE;
                    u.msg = "deletion of the current branch prohibited";
                    continue;
                }
            }
        }
        // updateInstead: git's push_to_deploy wants a clean work tree.
        if (checked_out && !bare && !u.del && mode("receive.denycurrentbranch") == "updateinstead") {
            G<git_status_list> sl;
            git_status_options so = GIT_STATUS_OPTIONS_INIT;
            so.flags = 0;
            bool unstaged = false, staged = false;
            if (git_status_list_new(sl.out(), rr.get(), &so) == 0)
                for (size_t i = 0, n = git_status_list_entrycount(sl.get()); i < n; i++) {
                    const git_status_entry* e = git_status_byindex(sl.get(), i);
                    if (e->status & (GIT_STATUS_WT_MODIFIED | GIT_STATUS_WT_DELETED | GIT_STATUS_WT_TYPECHANGE)) unstaged = true;
                    if (e->status & (GIT_STATUS_INDEX_NEW | GIT_STATUS_INDEX_MODIFIED | GIT_STATUS_INDEX_DELETED |
                                     GIT_STATUS_INDEX_RENAMED | GIT_STATUS_INDEX_TYPECHANGE))
                        staged = true;
                }
            if (unstaged || staged) {
                u.st = P_REMOTE;
                u.msg = unstaged ? "Working directory has unstaged changes" : "Working directory has staged changes";
            }
        }
    }
    if (lines.empty()) return;
    const char* suffix = L.progress ? "\033[K" : "        ";
    std::string out;
    for (auto& l : lines) out += "remote: " + l + (l.empty() ? "" : suffix) + "\n";
    say(L.g, out);
}

// After a local push with receive.denyCurrentBranch=updateInstead: the work
// tree there follows.
void update_instead(Link& L, const std::vector<Upd>& ups) {
    G<git_repository> rr;
    if (git_repository_open(rr.out(), L.lib.c_str()) < 0 || git_repository_is_bare(rr.get())) return;
    G<git_config> cfg, snap;
    git_repository_config(cfg.out(), rr.get());
    const char* v = nullptr;
    if (!cfg || git_config_snapshot(snap.out(), cfg.get()) < 0 ||
        git_config_get_string(&v, snap.get(), "receive.denycurrentbranch") < 0 || !v || to_lower(v) != "updateinstead")
        return;
    G<git_reference> head;
    if (git_reference_lookup(head.out(), rr.get(), "HEAD") < 0 || git_reference_type(head.get()) != GIT_REFERENCE_SYMBOLIC)
        return;
    std::string cur = git_reference_symbolic_target(head.get());
    for (auto& u : ups)
        if (u.st == P_OK && !u.del && u.dst == cur) {
            git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
            co.checkout_strategy = GIT_CHECKOUT_FORCE;
            git_checkout_head(rr.get(), &co);
        }
}

}   // namespace

int Git::cmd_push(std::vector<std::string> a) {
    static const char* usage = "usage: git push [<options>] [<repository> [<refspec>...]]\n\n";
    bool all = false, mirror = false, tags = false, dry = false, porcelain = false, force = false, del = false,
         prune = false, set_upstream = false, atomic = false, dashdash = false;
    int verbosity = 0, follow_tags = -1;
    std::vector<std::string> pos, push_opts, leases;
    bool lease_all = false;
    std::string repo_opt;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-') pos.push_back(s);
        else if (s == "--") dashdash = true;
        else if (s == "--all" || s == "--branches") all = true;
        else if (s == "--mirror") mirror = true;
        else if (s == "--tags") tags = true;
        else if (s == "--follow-tags") follow_tags = 1;
        else if (s == "--no-follow-tags") follow_tags = 0;
        else if (s == "-n" || s == "--dry-run") dry = true;
        else if (s == "--porcelain") porcelain = true;
        else if (s == "-f" || s == "--force") force = true;
        else if (s == "--force-with-lease") lease_all = true;
        else if (starts(s, "--force-with-lease=")) leases.push_back(s.substr(19));
        else if (s == "--no-force-with-lease") lease_all = false, leases.clear();
        else if (s == "-d" || s == "--delete") del = true;
        else if (s == "--prune") prune = true;
        else if (s == "-q" || s == "--quiet") verbosity = -1;
        else if (s == "-v" || s == "--verbose") verbosity = 1;
        else if (s == "-u" || s == "--set-upstream") set_upstream = true;
        else if (s == "--atomic") atomic = true;
        else if (s == "--no-atomic") atomic = false;
        else if (take_value(a, i, "-o", "--push-option", v)) push_opts.push_back(v);
        else if (take_value(a, i, "", "--repo", v)) repo_opt = v;
        else if (take_value(a, i, "", "--receive-pack", v) || take_value(a, i, "", "--exec", v) ||
                 starts(s, "--recurse-submodules") || starts(s, "--signed") || starts(s, "--push-option=")) {
            if (starts(s, "--push-option=")) push_opts.push_back(s.substr(14));
        } else if (s == "--no-verify" || s == "--verify" || s == "--thin" || s == "--no-thin" || s == "--progress" ||
                   s == "--no-progress" || s == "--no-signed" || s == "-4" || s == "-6" || s == "--ipv4" ||
                   s == "--ipv6" || s == "--force-if-includes" || s == "--no-force-if-includes") {
        } else return unknown_option(*this, s, usage);
    }
    if (!open(false)) return 128;
    if (follow_tags < 0) follow_tags = cfg_bool("push.followtags", false) ? 1 : 0;
    std::string cur = head_name();
    // Where to.
    std::string rname = !pos.empty() ? pos[0] : repo_opt;
    bool named = !rname.empty();
    if (rname.empty()) {
        if (!cur.empty()) rname = cfg_str("branch." + cur + ".pushremote");
        if (rname.empty()) rname = cfg_str("remote.pushdefault");
        if (rname.empty() && !cur.empty()) rname = cfg_str("branch." + cur + ".remote");
        if (rname.empty()) rname = "origin";
        if (!remote_exists(*this, rname))
            return fatal("No configured push destination.\n"
                         "Either specify the URL from the command-line or configure a remote repository using\n\n"
                         "    git remote add <name> <url>\n\n"
                         "and then push using the remote name\n\n"
                         "    git push <name>\n");
    }
    (void)named;
    Link L(*this);
    resolve(*this, L, rname, true);
    std::string rdisplay = L.name.empty() ? L.url : L.name;
    // What to push.
    std::vector<Spec> specs;
    std::vector<std::string> args(pos.size() > 1 ? pos.begin() + 1 : pos.end(), pos.end());
    for (size_t i = 0; i < args.size(); i++) {
        if (args[i] == "tag" && i + 1 < args.size()) {
            specs.push_back(parse_spec("refs/tags/" + args[i + 1]));
            i++;
            continue;
        }
        Spec sp = parse_spec(args[i]);
        if (del) {
            if (args[i].find(':') != std::string::npos) return fatal("--delete only accepts plain target ref names");
            sp.dst = sp.src;
            sp.src.clear();
            sp.force = false;
        }
        specs.push_back(sp);
    }
    if (del && specs.empty()) return fatal("--delete doesn't make sense without any refs");
    if (mirror) {
        Spec sp = parse_spec("+refs/*:refs/*");
        specs.push_back(sp);
        prune = true;
    }
    if (all) specs.push_back(parse_spec("refs/heads/*:refs/heads/*"));
    if (tags) specs.push_back(parse_spec("refs/tags/*:refs/tags/*"));
    if (specs.empty() && !L.name.empty()) specs = remote_specs(*this, L.name, true);
    if (specs.empty()) {
        std::string mode = to_lower(cfg_str("push.default"));
        if (mode == "matching") {
            specs.push_back(parse_spec(":"));
        } else if (mode == "nothing") {
            return fatal("You didn't specify any refspecs to push, and push.default is \"nothing\".");
        } else {
            if (cur.empty())
                return fatal("You are not currently on a branch.\n"
                             "To push the history leading to the current (detached HEAD)\n"
                             "state now, use\n\n"
                             "    git push " + rdisplay + " HEAD:<name-of-remote-branch>\n");
            std::string br_remote = cfg_str("branch." + cur + ".remote");
            bool same_remote = rdisplay == (br_remote.empty() ? std::string("origin") : br_remote);
            std::vector<std::string> merges = cfg_all(*this, "branch." + cur + ".merge");
            bool auto_up = cfg_bool("push.autosetupremote", false);
            auto upstream_ref = [&](std::string& out) -> int {
                if (merges.empty() && auto_up) {
                    set_upstream = true;
                    out = "refs/heads/" + cur;
                    return 0;
                }
                if (merges.empty() || br_remote.empty())
                    return fatal("The current branch " + cur +
                                 " has no upstream branch.\n"
                                 "To push the current branch and set the remote as upstream, use\n\n"
                                 "    git push --set-upstream " + rdisplay + " " + cur + "\n" +
                                 (auto_up ? "" : "\nTo have this happen automatically for branches without a tracking\n"
                                                 "upstream, see 'push.autoSetupRemote' in 'git help config'.\n"));
                if (merges.size() != 1)
                    return fatal("The current branch " + cur + " has multiple upstream branches, refusing to push.");
                out = merges[0];
                return 0;
            };
            std::string dst = "refs/heads/" + cur;
            if (mode == "upstream" || mode == "tracking") {
                if (!same_remote)
                    return fatal("You are pushing to remote '" + rdisplay + "', which is not the upstream of\n"
                                 "your current branch '" + cur + "', without telling me what to push\n"
                                 "to update which remote branch.");
                if (upstream_ref(dst)) return 128;
            } else if (mode != "current" && same_remote) {
                std::string up;
                if (upstream_ref(up)) return 128;
                if (up != "refs/heads/" + cur) {
                    std::string su = starts(up, "refs/heads/") ? up.substr(11) : up;
                    std::string m = "The upstream branch of your current branch does not match\n"
                                    "the name of your current branch.  To push to the upstream branch\n"
                                    "on the remote, use\n\n"
                                    "    git push " + rdisplay + " HEAD:" + su + "\n\n"
                                    "To push to the branch of the same name on the remote, use\n\n"
                                    "    git push " + rdisplay + " HEAD\n";
                    if (mode.empty()) m += "\nTo choose either option permanently, see push.default in 'git help config'.\n";
                    if (to_lower(cfg_str("branch.autosetupmerge")) != "simple")
                        m += "\nTo avoid automatically configuring an upstream branch when its name\n"
                             "won't match the local branch, see option 'simple' of branch.autoSetupMerge\n"
                             "in 'git help config'.\n";
                    return fatal(m);
                }
            }
            specs.push_back(parse_spec("refs/heads/" + cur + ":" + dst));
        }
    }
    if (verbosity > 0) c.err += "Pushing to " + anonymize(L.url) + "\n";
    if (!prepare(L, base_dir(*this)) || !connect(L, GIT_DIRECTION_PUSH)) return 128;
    std::string anon = anonymize(L.url);
    // The remote's refs, as receive-pack shows them.
    std::vector<std::string> rrefs;
    std::map<std::string, size_t> rindex;
    for (auto& h : L.heads)
        if (starts(h.name, "refs/") && !ends(h.name, "^{}")) {
            rindex[h.name] = rrefs.size();
            rrefs.push_back(h.name);
        }
    std::vector<std::string> lrefs;
    for (auto& [n, sym] : all_refs(repo)) lrefs.push_back(n);
    std::vector<Upd> ups;
    std::map<std::string, size_t> by_dst;
    size_t fresh = 0;
    bool bad = false;
    auto add_upd = [&](Upd u) -> bool {
        if (by_dst.count(u.dst)) {
            if (ups[by_dst[u.dst]].src == u.src) return true;
            error("dst ref " + u.dst + " receives from more than one src");
            return false;
        }
        auto it = rindex.find(u.dst);
        u.order = it != rindex.end() ? it->second : rrefs.size() + fresh++;
        if (const RHead* h = L.head(u.dst)) {
            u.old = h->id;
            u.have_old = true;
        }
        by_dst[u.dst] = ups.size();
        ups.push_back(u);
        return true;
    };
    for (auto& sp : specs) {
        if (sp.neg) continue;
        if (sp.src.empty() && sp.dst.empty()) {   // ":": matching branches
            for (auto& r : lrefs)
                if (starts(r, "refs/heads/") && rindex.count(r)) {
                    Upd u;
                    u.src = u.dst = r;
                    ref_id(*this, r, u.id);
                    u.force = sp.force;
                    add_upd(u);
                }
            continue;
        }
        if (is_pattern(sp.src)) {
            std::string dpat = sp.dst.empty() ? sp.src : sp.dst;
            for (auto& r : lrefs) {
                std::string star;
                if (!pat_match(sp.src, r, star)) continue;
                G<git_reference> ref;
                if (git_reference_lookup(ref.out(), repo, r.c_str()) == 0 && git_reference_type(ref.get()) != GIT_REFERENCE_DIRECT)
                    continue;
                Upd u;
                u.src = r;
                u.dst = pat_apply(dpat, star);
                ref_id(*this, r, u.id);
                u.force = sp.force;
                if (!add_upd(u)) bad = true;
            }
            if (prune) {
                for (auto& r : rrefs) {
                    std::string star;
                    if (!pat_match(dpat, r, star) || by_dst.count(r)) continue;
                    git_oid x;
                    if (ref_id(*this, pat_apply(sp.src, star), x)) continue;
                    Upd u;
                    u.dst = r;
                    u.del = true;
                    add_upd(u);
                }
            }
            continue;
        }
        Upd u;
        u.force = sp.force;
        std::string src_full;
        if (!sp.src.empty()) {
            std::vector<std::string> m = match_refs(sp.src, lrefs);
            if (m.size() > 1) {
                error("src refspec " + sp.src + " matches more than one");
                bad = true;
                continue;
            }
            if (m.size() == 1) {
                u.src = m[0];
                ref_id(*this, m[0], u.id);
            } else {
                G<git_object> o(rev(sp.src));
                if (!o) {
                    error("src refspec " + sp.src + " does not match any");
                    bad = true;
                    continue;
                }
                u.src = sp.src;
                u.id = *git_object_id(o.get());
            }
        } else {
            u.del = true;
        }
        std::string dv = sp.dst;
        if (dv.empty()) {
            std::string rn = resolved_name(*this, u.src);
            if (rn.empty() || (rn != u.src && !starts(rn, "refs/heads/"))) {
                bad = true;
                fatal(u.src + " cannot be resolved to branch");
                return 128;
            }
            dv = rn;
        }
        std::vector<std::string> m = match_refs(dv, rrefs);
        if (m.size() == 1) {
            u.dst = m[0];
        } else if (m.size() > 1) {
            error("dst refspec " + dv + " matches more than one");
            bad = true;
            continue;
        } else if (starts(dv, "refs/")) {
            u.dst = dv;
        } else if (u.del) {
            error("unable to delete '" + dv + "': remote ref does not exist");
            bad = true;
            continue;
        } else {
            std::string rn = resolved_name(*this, u.src);
            if (starts(rn, "refs/heads/")) u.dst = "refs/heads/" + dv;
            else if (starts(rn, "refs/tags/")) u.dst = "refs/tags/" + dv;
            else {
                error("The destination you provided is not a full refname (i.e.,\n"
                      "starting with \"refs/\"). We tried to guess what you meant by:\n\n"
                      "- Looking for a ref that matches '" + dv + "' on the remote side.\n"
                      "- Checking if the <src> being pushed ('" + u.src + "')\n"
                      "  is a ref in \"refs/{heads,tags}/\". If so we add a corresponding\n"
                      "  refs/{heads,tags}/ prefix on the remote side.\n\n"
                      "Neither worked, so we gave up. You must fully qualify the ref.");
                G<git_object> o(rev(u.src));
                const char* what = "commit", *where = "heads", *verb = "create a new branch";
                if (o && git_object_type(o.get()) == GIT_OBJECT_TAG) what = "tag", where = "tags", verb = "create a new tag";
                else if (o && git_object_type(o.get()) == GIT_OBJECT_TREE) what = "tree", where = "tags", verb = "tag a new tree";
                else if (o && git_object_type(o.get()) == GIT_OBJECT_BLOB) what = "blob", where = "tags", verb = "tag a new blob";
                hint(std::string("The <src> part of the refspec is a ") + what + " object.\nDid you mean to " + verb +
                     " by pushing to\n'" + u.src + ":refs/" + where + "/" + dv + "'?");
                bad = true;
                continue;
            }
        }
        if (!add_upd(u)) bad = true;
    }
    if (bad) {
        error("failed to push some refs to '" + anon + "'");
        return 1;
    }
    // Annotated tags the pushed commits have.
    if (follow_tags) {
        for (auto& r : lrefs) {
            if (!starts(r, "refs/tags/") || by_dst.count(r) || rindex.count(r)) continue;
            git_oid tid, pc;
            G<git_object> o;
            if (!ref_id(*this, r, tid) || git_object_lookup(o.out(), repo, &tid, GIT_OBJECT_ANY) < 0 ||
                git_object_type(o.get()) != GIT_OBJECT_TAG || !peel_commit(*this, tid, pc))
                continue;
            for (auto& u : std::vector<Upd>(ups)) {
                git_oid nc;
                if (!u.del && peel_commit(*this, u.id, nc) && ancestor_of(*this, pc, nc)) {
                    Upd t;
                    t.src = t.dst = r;
                    t.id = tid;
                    add_upd(t);
                    break;
                }
            }
        }
    }
    // Leases.
    for (auto& u : ups) {
        std::string expect_spec;
        bool lease = lease_all;
        for (auto& l : leases) {
            size_t c2 = l.find(':');
            std::string ref = l.substr(0, c2);
            if (name_score(ref, u.dst) || ref == u.dst) {
                lease = true;
                expect_spec = c2 == std::string::npos ? "" : l.substr(c2 + 1);
            }
        }
        if (!lease) continue;
        u.lease = true;
        if (!expect_spec.empty()) {
            G<git_object> o(rev(expect_spec));
            if (o) u.expect = *git_object_id(o.get()), u.have_expect = true;
        } else if (!L.name.empty()) {
            for (auto& sp : remote_specs(*this, L.name, false)) {
                std::string star, track;
                if (is_pattern(sp.src) && pat_match(sp.src, u.dst, star)) track = pat_apply(sp.dst, star);
                else if (sp.src == u.dst) track = sp.dst;
                if (!track.empty() && ref_id(*this, track, u.expect)) {
                    u.have_expect = true;
                    break;
                }
            }
        }
    }
    // git's set_ref_status_for_push.
    for (auto& u : ups) {
        bool force_it = u.force || force;
        int reject = P_NONE;
        if (!u.del && u.have_old && git_oid_equal(&u.old, &u.id)) {
            u.st = P_UPTODATE;
            continue;
        }
        if (u.lease) {
            git_oid zero{};
            const git_oid& now = u.have_old ? u.old : zero;
            if (!u.have_expect || !git_oid_equal(&now, &u.expect)) reject = P_STALE;
            else force_it = true;
        }
        if (reject == P_NONE && !u.del && u.have_old) {
            git_oid oc, nc;
            if (starts(u.dst, "refs/tags/")) reject = P_EXISTS;
            else if (!has_object(*this, u.old)) reject = P_FETCH_FIRST;
            else if (!peel_commit(*this, u.old, oc) || !peel_commit(*this, u.id, nc)) reject = P_NEEDS_FORCE;
            else if (!ancestor_of(*this, oc, nc)) reject = P_NONFF;
        }
        if (u.del && !u.have_old) {
            u.st = P_NONE;
            continue;
        }
        if (!force_it || reject == P_STALE) u.st = reject == P_NONE ? P_OK : reject;
        else {
            u.st = P_OK;
            if (reject != P_NONE) u.forced = true;
        }
    }
    if (atomic) {
        bool rej = false;
        for (auto& u : ups)
            if (u.st != P_OK && u.st != P_UPTODATE && u.st != P_NONE) rej = true;
        if (rej)
            for (auto& u : ups)
                if (u.st == P_OK) u.st = P_ATOMIC;
    }
    // The local repository's own rule for its checked-out branch.
    if (L.local && !dry) deny_current(L, ups);
    // Send.
    Specs send;
    for (auto& u : ups) {
        if (u.st != P_OK) continue;
        send.v.push_back(u.del ? ":" + u.dst : "+" + hex(&u.id) + ":" + u.dst);
    }
    if (!send.empty() && !dry) {
        if (L.local)
            for (auto& u : ups)
                if (u.st == P_OK) {
                    c.before_write(L.local_git + "/" + u.dst);
                    if (u.del && vfs::exists(L.local_git + "/packed-refs")) c.before_write(L.local_git + "/packed-refs");
                }
        git_push_options po = GIT_PUSH_OPTIONS_INIT;
        callbacks(L, po.callbacks);
        proxy_opts(L, po.proxy_opts);
        Specs popts;
        popts.v = push_opts;
        po.remote_push_options = popts.arr();
        git_strarray arr = send.arr();
        t_git = this;
        int rc = git_remote_upload(L.r.get(), &arr, &po);
        flush_sideband(L);
        if (rc < 0) return fail(L);
        for (auto& u : ups) {
            if (u.st != P_OK) continue;
            auto it = L.pushed.find(u.dst);
            if (it != L.pushed.end() && !it->second.empty()) {
                u.st = P_REMOTE;
                u.msg = it->second;
            }
        }
        if (L.local) update_instead(L, ups);
    }
    // Report.
    std::sort(ups.begin(), ups.end(), [](const Upd& x, const Upd& y) { return x.order < y.order; });
    std::vector<git_oid> ids;
    for (auto& h : L.heads) ids.push_back(h.id);
    for (auto& u : ups)
        if (!u.del) ids.push_back(u.id);
    size_t sw = summary_width(*this, ids);
    std::string& sink = porcelain ? c.out : c.err;
    std::string report;
    bool shown_to = false;
    auto line = [&](char flag, const std::string& summary, const Upd& u, bool from, const std::string& m) {
        if (!shown_to) {
            report += "To " + anon + "\n";
            shown_to = true;
        }
        if (porcelain) {
            report += std::string(1, flag) + "\t" + (from ? u.src : "") + ":" + u.dst + "\t" + summary +
                      (m.empty() ? "" : " (" + m + ")") + "\n";
            return;
        }
        report += std::string(" ") + flag + " " + pad(summary, sw) + " " +
                  (from ? pretty(u.src) + " -> " + pretty(u.dst) : pretty(u.dst)) + (m.empty() ? "" : " (" + m + ")") + "\n";
    };
    auto one = [&](const Upd& u) {
        switch (u.st) {
        case P_UPTODATE: line('=', "[up to date]", u, true, ""); break;
        case P_NONFF: line('!', "[rejected]", u, true, "non-fast-forward"); break;
        case P_EXISTS: line('!', "[rejected]", u, true, "already exists"); break;
        case P_FETCH_FIRST: line('!', "[rejected]", u, true, "fetch first"); break;
        case P_NEEDS_FORCE: line('!', "[rejected]", u, true, "needs force"); break;
        case P_STALE: line('!', "[rejected]", u, true, "stale info"); break;
        case P_REMOTE: line('!', "[remote rejected]", u, !u.del, u.msg); break;
        case P_ATOMIC: line('!', "[rejected]", u, true, "atomic push failed"); break;
        case P_OK:
            if (u.del) line('-', "[deleted]", u, false, "");
            else if (!u.have_old)
                line('*', starts(u.dst, "refs/tags/") ? "[new tag]" : starts(u.dst, "refs/heads/") ? "[new branch]" : "[new reference]",
                     u, true, "");
            else if (u.forced) line('+', abbrev(&u.old) + "..." + abbrev(&u.id), u, true, "forced update");
            else line(' ', abbrev(&u.old) + ".." + abbrev(&u.id), u, true, "");
            break;
        }
    };
    bool errors = false;
    for (auto& u : ups)
        if (u.st != P_NONE && u.st != P_OK && u.st != P_UPTODATE) errors = true;
    if (verbosity >= 0 || errors) {
        if (verbosity > 0 || porcelain)
            for (auto& u : ups)
                if (u.st == P_UPTODATE) one(u);
        for (auto& u : ups)
            if (u.st == P_OK) one(u);
        for (auto& u : ups)
            if (u.st != P_NONE && u.st != P_UPTODATE && u.st != P_OK) one(u);
    }
    sink += report;
    // -u: the branches pushed track what they were pushed to.
    if (set_upstream && !L.name.empty()) {
        for (auto& u : ups) {
            if ((u.st != P_OK && u.st != P_UPTODATE) || u.del) continue;
            std::string local = resolved_name(*this, u.src);
            if (!starts(local, "refs/heads/") || !starts(u.dst, "refs/heads/")) continue;
            std::string b = local.substr(11);
            if (dry) {
                if (verbosity >= 0)
                    c.out += "Would set upstream of '" + b + "' to '" + u.dst.substr(11) + "' of '" + L.name + "'\n";
                continue;
            }
            G<git_config> cfg = local_cfg(*this, repo);
            c.before_write(commondir + "/config");
            git_config_set_string(cfg.get(), ("branch." + b + ".remote").c_str(), L.name.c_str());
            git_config_set_string(cfg.get(), ("branch." + b + ".merge").c_str(), u.dst.c_str());
            if (verbosity >= 0) c.out += "branch '" + b + "' set up to track '" + L.name + "/" + u.dst.substr(11) + "'.\n";
        }
    }
    // Remote-tracking refs follow what was pushed.
    if (!dry && !L.name.empty()) {
        std::vector<Spec> fs = remote_specs(*this, L.name, false);
        for (auto& u : ups) {
            if (u.st != P_OK && u.st != P_UPTODATE) continue;
            std::string track;
            for (auto& sp : fs) {
                std::string star;
                if (sp.neg || sp.dst.empty()) continue;
                if (is_pattern(sp.src) && pat_match(sp.src, u.dst, star)) track = pat_apply(sp.dst, star);
                else if (!is_pattern(sp.src) && sp.src == u.dst) track = sp.dst;
                if (!track.empty()) break;
            }
            if (track.empty()) continue;
            if (verbosity > 0) c.err += "updating local tracking ref '" + track + "'\n";
            if (u.del) del_ref(*this, track);
            else set_ref(*this, track, u.id, "update by push");
        }
    }
    if (porcelain) c.out += "Done\n";
    bool pushed = false;
    for (auto& u : ups)
        if (u.st != P_NONE && u.st != P_UPTODATE) pushed = true;
    if (!errors) {
        if (!porcelain && verbosity >= 0 && !pushed) c.err += "Everything up-to-date\n";
        return 0;
    }
    error("failed to push some refs to '" + anon + "'");
    std::string head_ref = cur.empty() ? "" : "refs/heads/" + cur;
    bool nonff_head = false, nonff_other = false, exists = false, fetch_first = false, needs_force = false;
    for (auto& u : ups) {
        if (u.st == P_NONFF) (u.dst == head_ref ? nonff_head : nonff_other) = true;
        else if (u.st == P_EXISTS) exists = true;
        else if (u.st == P_FETCH_FIRST) fetch_first = true;
        else if (u.st == P_NEEDS_FORCE) needs_force = true;
    }
    if (nonff_head)
        hint("Updates were rejected because the tip of your current branch is behind\n"
             "its remote counterpart. If you want to integrate the remote changes,\n"
             "use 'git pull' before pushing again.\n"
             "See the 'Note about fast-forwards' in 'git push --help' for details.");
    else if (nonff_other)
        hint("Updates were rejected because a pushed branch tip is behind its remote\n"
             "counterpart. If you want to integrate the remote changes, use 'git pull'\n"
             "before pushing again.\n"
             "See the 'Note about fast-forwards' in 'git push --help' for details.");
    else if (exists)
        hint("Updates were rejected because the tag already exists in the remote.");
    else if (fetch_first)
        hint("Updates were rejected because the remote contains work that you do not\n"
             "have locally. This is usually caused by another repository pushing to\n"
             "the same ref. If you want to integrate the remote changes, use\n"
             "'git pull' before pushing again.\n"
             "See the 'Note about fast-forwards' in 'git push --help' for details.");
    else if (needs_force)
        hint("You cannot update a remote ref that points at a non-commit object,\n"
             "or update a remote ref to make it point at a non-commit object,\n"
             "without using the '--force' option.\n");
    return 1;
}

}   // namespace oc::nxsh::git
