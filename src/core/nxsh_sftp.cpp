// nxsh_sftp.cpp — scp and sftp (Phase 6.5), on the SSH client of
// src/core/nxsh_ssh.cpp. scp copies over SFTP, as OpenSSH's has done by
// default since 9.0 (-O: the old SCP protocol, for single files); sftp runs
// OpenSSH's commands from a batch file (-b) or stdin, echoing each one as
// sftp does when stdin isn't a terminal, with its messages.
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fnmatch.h>
#include <map>
#include <memory>
#include <set>

#include "nxsh_cmd.hpp"
#include "nxsh_ssh.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

using namespace ssh;

namespace {

const char* fx_text(unsigned long e) {
    static const char* t[] = {"No error",
                              "End of file",
                              "No such file or directory",
                              "Permission denied",
                              "Failure",
                              "Bad message",
                              "No connection",
                              "Connection lost",
                              "Operation unsupported",
                              "Invalid handle",
                              "No such path",
                              "File already exists",
                              "Write protected",
                              "No media",
                              "No space left on device",
                              "Quota exceeded",
                              "Unknown principal",
                              "Lock conflict",
                              "Directory not empty",
                              "Not a directory",
                              "Invalid filename",
                              "Link loop"};
    return e < sizeof t / sizeof t[0] ? t[e] : "Unknown status";
}

bool has_glob(const std::string& s) { return s.find_first_of("*?[") != std::string::npos; }

std::string base_name(const std::string& p) {
    std::string s = p;
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    size_t sl = s.rfind('/');
    return sl == std::string::npos ? s : s.substr(sl + 1);
}

std::string path_join(const std::string& a, const std::string& b) {
    if (b.empty()) return a;
    if (b[0] == '/') return b;
    if (a.empty()) return b;
    return a.back() == '/' ? a + b : a + "/" + b;
}

// SFTP on a client: the calls scp and sftp make, with OpenSSH's errors.
struct Sftp {
    Client& cl;
    LIBSSH2_SFTP* sf = nullptr;
    std::string prog;
    bool preserve = false;
    explicit Sftp(Client& c, const std::string& p) : cl(c), prog(p) {}
    ~Sftp() {
        if (sf) libssh2_sftp_shutdown(sf);
    }
    unsigned long last() { return libssh2_sftp_last_error(sf); }
    std::string err() {
        int e = libssh2_session_last_errno(cl.s);
        if (e == LIBSSH2_ERROR_SFTP_PROTOCOL) return fx_text(last());
        return cl.last_error();
    }
    void say(const std::string& m) { cl.error(m); }

    bool stat(const std::string& p, LIBSSH2_SFTP_ATTRIBUTES& a, bool follow = true) {
        memset(&a, 0, sizeof a);
        return cl.call([&] {
                   return libssh2_sftp_stat_ex(sf, p.c_str(), (unsigned)p.size(), follow ? LIBSSH2_SFTP_STAT : LIBSSH2_SFTP_LSTAT,
                                               &a);
               }) == 0;
    }
    bool is_dir(const std::string& p) {
        LIBSSH2_SFTP_ATTRIBUTES a;
        return stat(p, a) && (a.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && LIBSSH2_SFTP_S_ISDIR(a.permissions);
    }
    bool realpath(const std::string& p, std::string& out) {
        char buf[4096];
        int n = cl.call([&] {
            return libssh2_sftp_symlink_ex(sf, p.c_str(), (unsigned)p.size(), buf, sizeof buf, LIBSSH2_SFTP_REALPATH);
        });
        if (n < 0) return false;
        out.assign(buf, (size_t)n);
        return true;
    }
    struct Ent {
        std::string name, longname;
        LIBSSH2_SFTP_ATTRIBUTES a;
    };
    bool list(const std::string& dir, std::vector<Ent>& out) {
        LIBSSH2_SFTP_HANDLE* h = cl.call_ptr([&] {
            return libssh2_sftp_open_ex(sf, dir.c_str(), (unsigned)dir.size(), 0, 0, LIBSSH2_SFTP_OPENDIR);
        });
        if (!h) return false;
        char name[1024], longname[2048];
        for (;;) {
            Ent e;
            int n = cl.call([&] { return libssh2_sftp_readdir_ex(h, name, sizeof name, longname, sizeof longname, &e.a); });
            if (n <= 0) break;
            e.name.assign(name, (size_t)n);
            e.longname = longname;
            out.push_back(e);
        }
        cl.call([&] { return libssh2_sftp_close_handle(h); });
        return true;
    }
    // Remote names matching a pattern (in its last part); the pattern itself
    // when nothing has wildcards.
    bool glob(const std::string& pat, std::vector<std::string>& out) {
        if (!has_glob(pat)) {
            out.push_back(pat);
            return true;
        }
        size_t sl = pat.rfind('/');
        std::string dir = sl == std::string::npos ? "." : (sl == 0 ? "/" : pat.substr(0, sl));
        std::string base = sl == std::string::npos ? pat : pat.substr(sl + 1);
        std::vector<Ent> ents;
        if (!list(dir, ents)) return false;
        std::vector<std::string> names;
        for (auto& e : ents) {
            if (e.name == "." || e.name == "..") continue;
            if (e.name[0] == '.' && base[0] != '.') continue;
            if (fnmatch(base.c_str(), e.name.c_str(), 0) == 0)
                names.push_back(sl == std::string::npos ? e.name : path_join(dir, e.name));
        }
        std::sort(names.begin(), names.end());
        out.insert(out.end(), names.begin(), names.end());
        return true;
    }

    void set_local_times(const std::string& vpath, const LIBSSH2_SFTP_ATTRIBUTES& a) {
        if (a.flags & LIBSSH2_SFTP_ATTR_ACMODTIME) vfs::set_mtime(vpath, (int64_t)a.mtime);
    }
    void set_remote_attrs(const std::string& rpath, const vfs::Stat& stt, bool dir) {
        LIBSSH2_SFTP_ATTRIBUTES a;
        memset(&a, 0, sizeof a);
        a.flags = LIBSSH2_SFTP_ATTR_ACMODTIME | LIBSSH2_SFTP_ATTR_PERMISSIONS;
        a.atime = a.mtime = (unsigned long)stt.mtime;
        a.permissions = dir ? 0755 : 0644;
        cl.call([&] {
            return libssh2_sftp_stat_ex(sf, rpath.c_str(), (unsigned)rpath.size(), LIBSSH2_SFTP_SETSTAT, &a);
        });
    }

    // Copies a remote file to a local one (offset > 0: resume).
    bool download(const std::string& rpath, const std::string& vpath, uint64_t offset = 0) {
        LIBSSH2_SFTP_HANDLE* h = cl.call_ptr([&] {
            return libssh2_sftp_open_ex(sf, rpath.c_str(), (unsigned)rpath.size(), LIBSSH2_FXF_READ, 0,
                                        LIBSSH2_SFTP_OPENFILE);
        });
        if (!h) {
            say(prog == "scp" ? "scp: remote open \"" + rpath + "\": " + err() : "remote open(\"" + rpath + "\"): " + err());
            return false;
        }
        LIBSSH2_SFTP_ATTRIBUTES a;
        memset(&a, 0, sizeof a);
        cl.call([&] { return libssh2_sftp_fstat_ex(h, &a, 0); });
        cl.c.before_write(vpath);
        FILE* f = fopen(vfs::real(vpath).c_str(), offset ? "ab" : "wb");
        if (!f) {
            say(std::string(prog == "scp" ? "scp: " : "") + "open local \"" + vpath + "\": " + strerror(errno));
            cl.call([&] { return libssh2_sftp_close_handle(h); });
            return false;
        }
        if (offset) libssh2_sftp_seek64(h, offset);
        std::vector<char> buf(256 * 1024);
        bool ok = true;
        for (;;) {
            ssize_t n = cl.call([&] { return libssh2_sftp_read(h, buf.data(), buf.size()); });
            if (n == 0) break;
            if (n < 0) {
                say(std::string(prog == "scp" ? "scp: " : "") + "read remote \"" + rpath + "\" : " + err());
                ok = false;
                break;
            }
            if (fwrite(buf.data(), 1, (size_t)n, f) != (size_t)n) {
                say(std::string(prog == "scp" ? "scp: " : "") + "write local \"" + vpath + "\": " + strerror(errno));
                ok = false;
                break;
            }
        }
        fclose(f);
        cl.call([&] { return libssh2_sftp_close_handle(h); });
        if (ok && preserve) set_local_times(vpath, a);
        return ok;
    }

    bool upload(const std::string& vpath, const std::string& rpath, bool append = false, uint64_t offset = 0) {
        FILE* f = fopen(vfs::real(vpath).c_str(), "rb");
        if (!f) {
            say(std::string(prog == "scp" ? "scp: " : "") + "open local \"" + vpath + "\": " + strerror(errno));
            return false;
        }
        unsigned long flags = LIBSSH2_FXF_WRITE | LIBSSH2_FXF_CREAT | (append ? 0 : LIBSSH2_FXF_TRUNC);
        LIBSSH2_SFTP_HANDLE* h = cl.call_ptr([&] {
            return libssh2_sftp_open_ex(sf, rpath.c_str(), (unsigned)rpath.size(), flags, 0644, LIBSSH2_SFTP_OPENFILE);
        });
        if (!h) {
            say(prog == "scp" ? "scp: dest open \"" + rpath + "\": " + err() : "remote open(\"" + rpath + "\"): " + err());
            fclose(f);
            return false;
        }
        if (offset) {
            fseek(f, (long)offset, SEEK_SET);
            libssh2_sftp_seek64(h, offset);
        }
        std::vector<char> buf(256 * 1024);
        bool ok = true;
        for (;;) {
            size_t n = fread(buf.data(), 1, buf.size(), f);
            if (n == 0) break;
            size_t done = 0;
            while (done < n) {
                ssize_t w = cl.call([&] { return libssh2_sftp_write(h, buf.data() + done, n - done); });
                if (w < 0) {
                    say(std::string(prog == "scp" ? "scp: " : "") + "write remote \"" + rpath + "\": " + err());
                    ok = false;
                    break;
                }
                done += (size_t)w;
            }
            if (!ok) break;
        }
        fclose(f);
        cl.call([&] { return libssh2_sftp_close_handle(h); });
        if (ok && preserve) set_remote_attrs(rpath, vfs::stat(vpath), false);
        return ok;
    }

    bool mkdir(const std::string& p, long mode = 0755) {
        return cl.call([&] { return libssh2_sftp_mkdir_ex(sf, p.c_str(), (unsigned)p.size(), mode); }) == 0;
    }

    // Folders, recursively.
    bool download_tree(const std::string& rdir, const std::string& vdir, bool verbose_names) {
        std::string e;
        cl.c.before_write(vdir);
        if (!vfs::is_dir(vdir) && !vfs::mkdirs(vdir, &e)) {
            say(std::string(prog == "scp" ? "scp: " : "") + "Couldn't create local directory \"" + vdir + "\": " + e);
            return false;
        }
        std::vector<Ent> ents;
        if (!list(rdir, ents)) {
            say(std::string(prog == "scp" ? "scp: " : "") + "remote readdir(\"" + rdir + "\"): " + err());
            return false;
        }
        bool ok = true;
        for (auto& en : ents) {
            if (en.name == "." || en.name == "..") continue;
            std::string r = path_join(rdir, en.name), v = vdir + "/" + en.name;
            bool dir = (en.a.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && LIBSSH2_SFTP_S_ISDIR(en.a.permissions);
            bool link = (en.a.flags & LIBSSH2_SFTP_ATTR_PERMISSIONS) && LIBSSH2_SFTP_S_ISLNK(en.a.permissions);
            if (link) {
                LIBSSH2_SFTP_ATTRIBUTES t;
                if (stat(r, t)) dir = LIBSSH2_SFTP_S_ISDIR(t.permissions);
            }
            if (dir) ok = download_tree(r, v, verbose_names) && ok;
            else {
                if (verbose_names) cl.c.out += "Fetching " + r + " to " + v + "\n";
                ok = download(r, v) && ok;
            }
        }
        if (preserve) {
            LIBSSH2_SFTP_ATTRIBUTES a;
            if (stat(rdir, a)) set_local_times(vdir, a);
        }
        return ok;
    }

    bool upload_tree(const std::string& vdir, const std::string& rdir, bool verbose_names) {
        if (!is_dir(rdir) && !mkdir(rdir)) {
            say(std::string(prog == "scp" ? "scp: " : "") + "remote mkdir \"" + rdir + "\": " + err());
            return false;
        }
        std::vector<vfs::Entry> ents;
        vfs::list_dir(vdir, ents);
        bool ok = true;
        for (auto& en : ents) {
            std::string v = vdir + "/" + en.name, r = path_join(rdir, en.name);
            if (en.is_dir) ok = upload_tree(v, r, verbose_names) && ok;
            else {
                if (verbose_names) cl.c.out += "Uploading " + v + " to " + r + "\n";
                ok = upload(v, r) && ok;
            }
        }
        if (preserve) set_remote_attrs(rdir, vfs::stat(vdir), true);
        return ok;
    }
};

// Options scp and sftp share with ssh.
bool common_option(char o, const std::string& v, Settings& st, Cmd& c, const char* prog) {
    std::string err;
    switch (o) {
    case 'F': st.config_file = v; return true;
    case 'i': st.cfg.put("identityfile", {v}); return true;
    case 'c': st.cfg.put("ciphers", {v}); return true;
    case 'J': st.cfg.put("proxyjump", {v}); return true;
    case 'o':
        if (!parse_option(st.cfg, v, err)) {
            live_err(c, std::string(prog) + ": command-line line 0: " + err + "\n");
            return false;
        }
        return true;
    default: return true;
    }
}

}  // namespace

// ─── scp ─────────────────────────────────────────────────────────────────────

int c_scp(Cmd& c) {
    static const char* usage =
        "usage: scp [-346ABCOpqRrsTv] [-c cipher] [-D sftp_server_path] [-F ssh_config]\n"
        "           [-i identity_file] [-J destination] [-l limit] [-o ssh_option]\n"
        "           [-P port] [-S program] [-X sftp_option] source ... target\n";
    Settings st;
    st.prog = "scp";
    bool recursive = false, preserve = false, legacy = false;
    std::vector<std::string> ops;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& w = c.args[i];
        if (w == "--") {
            ops.insert(ops.end(), c.args.begin() + (long)i + 1, c.args.end());
            break;
        }
        if (w.size() < 2 || w[0] != '-') {
            ops.push_back(w);
            continue;
        }
        for (size_t k = 1; k < w.size(); k++) {
            char o = w[k];
            if (strchr("cDFiJloPSX", o)) {
                std::string v;
                if (k + 1 < w.size()) v = w.substr(k + 1);
                else if (i + 1 < c.args.size()) v = c.args[++i];
                else {
                    live_err(c, std::string("scp: option requires an argument -- ") + o + "\n" + usage);
                    return 1;
                }
                k = w.size();
                if (o == 'P') st.cfg.put("port", {v});
                else if (!common_option(o, v, st, c, "scp")) return 1;
                continue;
            }
            switch (o) {
            case 'r': recursive = true; break;
            case 'p': preserve = true; break;
            case 'q': st.quiet = true; break;
            case 'v': st.verbose++; break;
            case 'C': st.cfg.put("compression", {"yes"}); break;
            case '4': st.cfg.put("addressfamily", {"inet"}); break;
            case '6': st.cfg.put("addressfamily", {"inet6"}); break;
            case 'B': st.cfg.put("batchmode", {"yes"}); break;
            case 'O': legacy = true; break;
            case 's': legacy = false; break;
            case '3': case 'A': case 'R': case 'T': break;
            default:
                live_err(c, std::string("scp: illegal option -- ") + o + "\n" + usage);
                return 1;
            }
        }
    }
    if (ops.size() < 2) {
        live_err(c, usage);
        return 1;
    }
    std::string target = ops.back();
    ops.pop_back();
    Dest td;
    bool remote_target = parse_remote(target, td);
    int status = 0;
    try {
        // Connections by user@host:port, opened as needed.
        std::map<std::string, std::unique_ptr<Client>> clients;
        std::map<std::string, std::unique_ptr<Sftp>> sftps;
        auto get = [&](const Dest& d) -> Sftp* {
            std::string key = d.user + "@" + d.host + ":" + std::to_string(d.port);
            if (sftps.count(key)) return sftps[key].get();
            auto cl = std::make_unique<Client>(c, st);
            if (!cl->configure(d.host, d.user, d.port) || !cl->open()) return nullptr;
            auto sp = std::make_unique<Sftp>(*cl, "scp");
            sp->preserve = preserve;
            if (!legacy) {
                sp->sf = cl->sftp();
                if (!sp->sf) return nullptr;
            }
            Sftp* raw = sp.get();
            clients[key] = std::move(cl);
            sftps[key] = std::move(sp);
            return raw;
        };
        auto rpath = [](const Dest& d) {
            std::string p = d.path;
            if (p == "~") p = "";
            else if (p.compare(0, 2, "~/") == 0) p = p.substr(2);
            return p.empty() ? std::string(".") : p;
        };
        for (auto& src : ops) {
            Dest sd;
            bool remote_src = parse_remote(src, sd);
            if (!remote_src && !remote_target) {
                // Both local: copy here.
                std::string from = c.path(src), to = c.path(target);
                if (vfs::is_dir(to)) to = vfs::join(to, vfs::basename(from));
                std::string e;
                if (vfs::is_dir(from)) {
                    if (!recursive) {
                        live_err(c, "scp: " + src + ": not a regular file\n");
                        status = 1;
                        continue;
                    }
                    c.before_write(to);
                    if (!vfs::copy_tree(from, to, &e)) {
                        live_err(c, "scp: " + to + ": " + e + "\n");
                        status = 1;
                    }
                } else {
                    c.before_write(to);
                    if (!vfs::copy_file(from, to, &e)) {
                        live_err(c, "scp: " + src + ": " + e + "\n");
                        status = 1;
                    }
                }
                continue;
            }
            if (!remote_src && remote_target) {
                // Upload.
                std::string from = c.path(src);
                vfs::Stat fs = vfs::stat(from);
                if (!fs.exists) {
                    live_err(c, "scp: stat local \"" + src + "\": No such file or directory\n");
                    status = 255;
                    continue;
                }
                if (fs.is_dir && !recursive) {
                    live_err(c, "scp: local \"" + src + "\" is not a regular file\nscp: failed to upload file " + src +
                                    " to " + td.path + "\n");
                    if (!status) status = 1;
                    continue;
                }
                Sftp* sp = get(td);
                if (!sp) return 255;
                std::string to = rpath(td);
                if (legacy) {
                    if (fs.is_dir) {
                        live_err(c, "scp: -r with -O is not supported on the console\n");
                        status = 1;
                        continue;
                    }
                    std::string data;
                    vfs::read_file(from, data);
                    // A target folder gets the file inside it.
                    if (to.back() == '/' || to == ".") to = path_join(to == "." ? "" : to, vfs::basename(from));
                    LIBSSH2_CHANNEL* ch = sp->cl.call_ptr([&] {
                        return libssh2_scp_send64(sp->cl.s, to.c_str(), 0644, (libssh2_int64_t)data.size(),
                                                  preserve ? (time_t)fs.mtime : 0, preserve ? (time_t)fs.mtime : 0);
                    });
                    if (!ch) {
                        live_err(c, "scp: " + to + ": " + sp->cl.last_error() + "\n");
                        status = 1;
                        continue;
                    }
                    size_t sent = 0;
                    while (sent < data.size()) {
                        ssize_t w = sp->cl.call([&] { return libssh2_channel_write(ch, data.data() + sent, data.size() - sent); });
                        if (w < 0) break;
                        sent += (size_t)w;
                    }
                    sp->cl.call([&] { return libssh2_channel_send_eof(ch); });
                    sp->cl.call([&] { return libssh2_channel_wait_eof(ch); });
                    sp->cl.call([&] { return libssh2_channel_wait_closed(ch); });
                    libssh2_channel_free(ch);
                    if (sent < data.size()) status = 1;
                    continue;
                }
                if (sp->is_dir(to)) to = path_join(to, vfs::basename(from));
                else if (ops.size() > 1) {
                    live_err(c, "scp: " + td.path + ": Not a directory\n");
                    return 1;
                }
                bool ok = fs.is_dir ? sp->upload_tree(from, to, false) : sp->upload(from, to);
                if (!ok) {
                    if (!fs.is_dir) live_err(c, "scp: failed to upload file " + src + " to " + td.path + "\n");
                    else live_err(c, "scp: failed to upload directory " + src + " to " + td.path + "\n");
                    if (!status) status = 1;
                }
                continue;
            }
            // Download (or remote to remote, through here).
            Sftp* sp = get(sd);
            if (!sp) return 255;
            std::string from = rpath(sd);
            if (legacy) {
                libssh2_struct_stat sst;
                memset(&sst, 0, sizeof sst);
                LIBSSH2_CHANNEL* ch = sp->cl.call_ptr([&] { return libssh2_scp_recv2(sp->cl.s, from.c_str(), &sst); });
                if (!ch) {
                    live_err(c, "scp: " + from + ": " + sp->cl.last_error() + "\n");
                    status = 1;
                    continue;
                }
                std::string data;
                char buf[32768];
                while ((libssh2_int64_t)data.size() < (libssh2_int64_t)sst.st_size) {
                    ssize_t n = sp->cl.call([&] {
                        return libssh2_channel_read(ch, buf, std::min<size_t>(sizeof buf, (size_t)sst.st_size - data.size()));
                    });
                    if (n <= 0) break;
                    data.append(buf, (size_t)n);
                }
                libssh2_channel_free(ch);
                std::string to = c.path(target);
                if (vfs::is_dir(to)) to = vfs::join(to, base_name(from));
                c.write_file(to, data, false);
                if (preserve) vfs::set_mtime(to, (int64_t)sst.st_mtime);
                continue;
            }
            std::vector<std::string> names;
            if (!sp->glob(from, names) || names.empty()) {
                live_err(c, "scp: " + from + ": No such file or directory\n");
                status = 1;
                continue;
            }
            for (auto& rp : names) {
                LIBSSH2_SFTP_ATTRIBUTES a;
                if (!sp->stat(rp, a)) {
                    live_err(c, "scp: " + rp + ": " + sp->err() + "\n");
                    status = 1;
                    continue;
                }
                bool dir = LIBSSH2_SFTP_S_ISDIR(a.permissions);
                if (dir && !recursive) {
                    live_err(c, "scp: download " + rp + (rp.back() == '/' ? "" : "/") + ": not a regular file\n");
                    status = 1;
                    continue;
                }
                if (remote_target) {
                    // Remote to remote, through the console.
                    Sftp* dp = get(td);
                    if (!dp) return 255;
                    std::string tmp = vfs::home() + "/.cache/scp-" + std::to_string(now_ms());
                    vfs::mkdirs(vfs::dirname(tmp));
                    bool ok = dir ? sp->download_tree(rp, tmp, false) : sp->download(rp, tmp);
                    std::string to = rpath(td);
                    if (dp->is_dir(to)) to = path_join(to, base_name(rp));
                    if (ok) ok = dir ? dp->upload_tree(tmp, to, false) : dp->upload(tmp, to);
                    vfs::remove_tree(tmp);
                    if (!ok) status = 1;
                    continue;
                }
                std::string to = c.path(target);
                if (vfs::is_dir(to)) to = vfs::join(to, base_name(rp));
                else if (names.size() > 1 || ops.size() > 1) {
                    live_err(c, "scp: " + target + ": Not a directory\n");
                    return 1;
                }
                bool ok = dir ? sp->download_tree(rp, to, false) : sp->download(rp, to);
                if (!ok) status = 1;
            }
        }
    } catch (Stop&) {
        return 1;
    }
    return status;
}

// ─── sftp ────────────────────────────────────────────────────────────────────

namespace {

const char* kSftpHelp =
    "Available commands:\n"
    "bye                                Quit sftp\n"
    "cd path                            Change remote directory to 'path'\n"
    "chgrp [-h] grp path                Change group of file 'path' to 'grp'\n"
    "chmod [-h] mode path               Change permissions of file 'path' to 'mode'\n"
    "chown [-h] own path                Change owner of file 'path' to 'own'\n"
    "df [-hi] [path]                    Display statistics for current directory or\n"
    "                                   filesystem containing 'path'\n"
    "exit                               Quit sftp\n"
    "get [-afpR] remote [local]         Download file\n"
    "help                               Display this help text\n"
    "lcd path                           Change local directory to 'path'\n"
    "lls [ls-options [path]]            Display local directory listing\n"
    "lmkdir path                        Create local directory\n"
    "ln [-s] oldpath newpath            Link remote file (-s for symlink)\n"
    "lpwd                               Print local working directory\n"
    "ls [-1afhlnrSt] [path]             Display remote directory listing\n"
    "lumask umask                       Set local umask to 'umask'\n"
    "mkdir path                         Create remote directory\n"
    "progress                           Toggle display of progress meter\n"
    "put [-afpR] local [remote]         Upload file\n"
    "pwd                                Display remote working directory\n"
    "quit                               Quit sftp\n"
    "reget [-fpR] remote [local]        Resume download file\n"
    "rename oldpath newpath             Rename remote file\n"
    "reput [-fpR] local [remote]        Resume upload file\n"
    "rm path                            Delete remote file\n"
    "rmdir path                         Remove remote directory\n"
    "symlink oldpath newpath            Symlink remote file\n"
    "version                            Show SFTP version\n"
    "!command                           Execute 'command' in local shell\n"
    "!                                  Escape to local shell\n"
    "?                                  Synonym for help\n";

// Splits an sftp command line: quotes and backslashes as sftp's makeargv().
std::vector<std::string> sftp_words(const std::string& s) {
    std::vector<std::string> out;
    std::string cur;
    bool in = false;
    char q = 0;
    for (size_t i = 0; i < s.size(); i++) {
        char ch = s[i];
        if (q) {
            if (ch == q) q = 0;
            else if (ch == '\\' && q == '"' && i + 1 < s.size()) cur += s[++i];
            else cur += ch;
            continue;
        }
        if (ch == '\'' || ch == '"') {
            q = ch;
            in = true;
            continue;
        }
        if (ch == '\\' && i + 1 < s.size()) {
            cur += s[++i];
            in = true;
            continue;
        }
        if (ch == ' ' || ch == '\t') {
            if (in) out.push_back(cur);
            cur.clear();
            in = false;
            continue;
        }
        cur += ch;
        in = true;
    }
    if (in) out.push_back(cur);
    return out;
}

std::string perm_string(unsigned long mode) {
    std::string s = LIBSSH2_SFTP_S_ISDIR(mode) ? "d" : LIBSSH2_SFTP_S_ISLNK(mode) ? "l" : "-";
    const char* rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) s += (mode & (1u << (8 - i))) ? rwx[i] : '-';
    return s;
}

std::string human(uint64_t n) {
    const char* units = "BKMGTPE";
    double v = (double)n;
    int u = 0;
    while (v >= 1024 && u < 6) {
        v /= 1024;
        u++;
    }
    char buf[32];
    if (u == 0) snprintf(buf, sizeof buf, "%lluB", (unsigned long long)n);
    else snprintf(buf, sizeof buf, v < 10 ? "%.1f%c" : "%.0f%c", v, units[u]);
    return buf;
}

struct SftpShell {
    Cmd& c;
    Sftp& sp;
    SftpShell(Cmd& cmd, Sftp& s) : c(cmd), sp(s) {}
    std::string rcwd;     // remote working directory
    std::string lcwd;     // local
    bool quiet = false;
    bool progress = true;

    std::string rabs(const std::string& p) {
        if (p.empty()) return rcwd;
        if (p == "~") return rcwd_home;
        if (p.compare(0, 2, "~/") == 0) return path_join(rcwd_home, p.substr(2));
        return path_join(rcwd, p);
    }
    std::string labs(const std::string& p) { return vfs::normalize(lcwd, p.empty() ? "." : p); }
    std::string rcwd_home;

    void err(const std::string& m) { live_err(c, m + "\n"); }
    void out(const std::string& m) {
        live_out(c) += m;
        live_out(c);
    }

    int run(const std::vector<std::string>& w) {
        const std::string& cmd = w[0];
        auto flags = [&](const std::string& allowed, std::set<char>& f, size_t& i) {
            i = 1;
            while (i < w.size() && w[i].size() > 1 && w[i][0] == '-') {
                if (w[i] == "--") {
                    i++;
                    break;
                }
                for (size_t k = 1; k < w[i].size(); k++) {
                    if (allowed.find(w[i][k]) == std::string::npos) {
                        err(cmd + ": Invalid flag -" + w[i][k]);
                        return false;
                    }
                    f.insert(w[i][k]);
                }
                i++;
            }
            return true;
        };
        std::set<char> f;
        size_t i = 1;
        if (cmd == "bye" || cmd == "exit" || cmd == "quit") return 2;
        if (cmd == "help" || cmd == "?") {
            out(kSftpHelp);
            return 0;
        }
        if (cmd == "version") {
            out("SFTP protocol version 3\n");
            return 0;
        }
        if (cmd == "progress") {
            progress = !progress;
            out(std::string("Progress meter ") + (progress ? "enabled" : "disabled") + "\n");
            return 0;
        }
        if (cmd == "pwd") {
            out("Remote working directory: " + rcwd + "\n");
            return 0;
        }
        if (cmd == "lpwd") {
            out("Local working directory: " + lcwd + "\n");
            return 0;
        }
        if (cmd == "cd") {
            std::string p = rabs(w.size() > 1 ? w[1] : "~"), real;
            if (!sp.realpath(p, real)) {
                err("realpath " + p + ": " + sp.err());
                return 1;
            }
            LIBSSH2_SFTP_ATTRIBUTES a;
            if (!sp.stat(real, a)) {
                err("Can't change directory: Can't check target");
                return 1;
            }
            if (!LIBSSH2_SFTP_S_ISDIR(a.permissions)) {
                err("Can't change directory: \"" + real + "\" is not a directory");
                return 1;
            }
            rcwd = real;
            return 0;
        }
        if (cmd == "lcd") {
            std::string p = labs(w.size() > 1 ? w[1] : home_dir(c));
            if (!vfs::is_dir(p)) {
                err("Couldn't change local directory to \"" + (w.size() > 1 ? w[1] : p) + "\": No such file or directory");
                return 1;
            }
            lcwd = p;
            return 0;
        }
        if (cmd == "lmkdir") {
            if (w.size() < 2) {
                err("You must specify a path after a lmkdir command.");
                return 1;
            }
            std::string p = labs(w[1]), e;
            c.before_write(p);
            if (!vfs::mkdirs(p, &e)) {
                err("Couldn't create local directory \"" + w[1] + "\": " + e);
                return 1;
            }
            return 0;
        }
        if (cmd == "lls" || cmd == "lumask") {
            if (cmd == "lumask") return 0;
            std::string o;
            std::vector<std::string> argv = {"ls"};
            argv.insert(argv.end(), w.begin() + 1, w.end());
            std::string saved = c.sh->cwd;
            c.sh->cwd = lcwd;
            c.sh->run_argv(argv, nullptr, false, o);
            c.sh->cwd = saved;
            out(o);
            return 0;
        }
        if (cmd == "ls" || cmd == "dir") {
            if (!flags("1afhlnrSt", f, i)) return 1;
            std::string p = rabs(i < w.size() ? w[i] : "");
            std::vector<Sftp::Ent> ents;
            std::vector<std::string> globbed;
            if (has_glob(p)) {
                sp.glob(p, globbed);
                for (auto& g : globbed) {
                    Sftp::Ent e;
                    e.name = base_name(g);
                    sp.stat(g, e.a, false);
                    ents.push_back(e);
                }
            } else {
                LIBSSH2_SFTP_ATTRIBUTES a;
                if (!sp.stat(p, a)) {
                    err("Can't ls: \"" + p + "\" not found");
                    return 1;
                }
                if (!LIBSSH2_SFTP_S_ISDIR(a.permissions)) {
                    Sftp::Ent e;
                    e.name = i < w.size() ? w[i] : p;
                    e.a = a;
                    ents.push_back(e);
                } else if (!sp.list(p, ents)) {
                    err("remote readdir(\"" + p + "\"): " + sp.err());
                    return 1;
                }
            }
            std::vector<Sftp::Ent> shown;
            for (auto& e : ents) {
                if (!f.count('a') && !e.name.empty() && e.name[0] == '.') continue;
                shown.push_back(e);
            }
            if (!f.count('f')) {
                bool rev = f.count('r') > 0;
                std::stable_sort(shown.begin(), shown.end(), [&](const Sftp::Ent& x, const Sftp::Ent& y) {
                    bool lt;
                    if (f.count('t')) lt = x.a.mtime > y.a.mtime;
                    else if (f.count('S')) lt = x.a.filesize > y.a.filesize;
                    else lt = x.name < y.name;
                    return rev ? !lt && !(x.name == y.name) : lt;
                });
            }
            bool longf = f.count('l') || f.count('n') || f.count('h');
            if (longf) {
                for (auto& e : shown) {
                    if (!e.longname.empty() && !f.count('n') && !f.count('h')) {
                        out(e.longname + "\n");
                        continue;
                    }
                    char tb[32] = "";
                    time_t t = (time_t)e.a.mtime;
                    struct tm tmv;
                    localtime_r(&t, &tmv);
                    strftime(tb, sizeof tb, "%b %d %H:%M", &tmv);
                    std::string size = f.count('h') ? human(e.a.filesize) : std::to_string(e.a.filesize);
                    char line[512];
                    snprintf(line, sizeof line, "%s    ? %-8lu %-8lu %8s %s %s\n", perm_string(e.a.permissions).c_str(),
                             e.a.uid, e.a.gid, size.c_str(), tb, e.name.c_str());
                    out(line);
                }
                return 0;
            }
            if (f.count('1')) {
                for (auto& e : shown) out(e.name + "\n");
                return 0;
            }
            // Columns across, as sftp lays them out in 80 columns.
            size_t width = 0;
            for (auto& e : shown) width = std::max(width, e.name.size());
            size_t colw = width + 2, cols = std::max<size_t>(1, 80 / colw);
            std::string line;
            size_t k = 0;
            for (auto& e : shown) {
                std::string cell = e.name;
                if (++k % cols == 0 || k == shown.size()) {
                    line += cell + "\n";
                    out(line);
                    line.clear();
                } else {
                    line += cell + std::string(colw - cell.size(), ' ');
                }
            }
            return 0;
        }
        if (cmd == "get" || cmd == "reget") {
            if (!flags("afpPR", f, i)) return 1;
            if (i >= w.size()) {
                err("You must specify at least one path after a get command.");
                return 1;
            }
            bool resume = cmd == "reget" || f.count('a');
            sp.preserve = f.count('p') || f.count('P');
            std::vector<std::string> names;
            std::string pat = rabs(w[i]);
            if (!sp.glob(pat, names) || names.empty()) {
                err("File \"" + pat + "\" not found.");
                return 1;
            }
            std::string dest = i + 1 < w.size() ? labs(w[i + 1]) : lcwd;
            bool status = true;
            for (auto& rp : names) {
                LIBSSH2_SFTP_ATTRIBUTES a;
                if (!sp.stat(rp, a)) {
                    err("File \"" + rp + "\" not found.");
                    status = false;
                    continue;
                }
                std::string to = (i + 1 < w.size() && !vfs::is_dir(dest)) ? dest : vfs::join(dest, base_name(rp));
                if (LIBSSH2_SFTP_S_ISDIR(a.permissions)) {
                    if (!f.count('R')) {
                        err("download " + rp + ": not a regular file");
                        status = false;
                        continue;
                    }
                    if (!quiet) out("Fetching " + rp + "/ to " + to + "\n");
                    status = sp.download_tree(rp, to, !quiet) && status;
                    continue;
                }
                uint64_t off = 0;
                if (resume) {
                    vfs::Stat ls = vfs::stat(to);
                    if (ls.exists) off = ls.size;
                    if (off >= a.filesize && ls.exists) {
                        if (!quiet) out("Local file \"" + to + "\" is already complete\n");
                        continue;
                    }
                    if (!quiet) out("Resuming " + rp + " to " + to + "\n");
                } else if (!quiet) {
                    out("Fetching " + rp + " to " + to + "\n");
                }
                status = sp.download(rp, to, off) && status;
            }
            return status ? 0 : 1;
        }
        if (cmd == "put" || cmd == "reput") {
            if (!flags("afpPR", f, i)) return 1;
            if (i >= w.size()) {
                err("You must specify at least one path after a put command.");
                return 1;
            }
            bool resume = cmd == "reput" || f.count('a');
            sp.preserve = f.count('p') || f.count('P');
            std::string src = labs(w[i]);
            std::vector<std::string> names;
            if (has_glob(w[i])) {
                std::vector<vfs::Entry> ents;
                std::string dir = vfs::dirname(src), base = vfs::basename(src);
                vfs::list_dir(dir, ents);
                for (auto& e : ents)
                    if (fnmatch(base.c_str(), e.name.c_str(), 0) == 0) names.push_back(vfs::join(dir, e.name));
                std::sort(names.begin(), names.end());
            } else if (vfs::exists(src)) {
                names.push_back(src);
            }
            if (names.empty()) {
                err("File \"" + src + "\" not found.");
                return 1;
            }
            std::string dest = i + 1 < w.size() ? rabs(w[i + 1]) : rcwd;
            bool dest_dir = sp.is_dir(dest);
            bool status = true;
            for (auto& lp : names) {
                std::string to = dest_dir ? path_join(dest, vfs::basename(lp)) : dest;
                if (vfs::is_dir(lp)) {
                    if (!f.count('R')) {
                        err("Skipping non-regular file " + lp);
                        continue;
                    }
                    if (!quiet) out("Entering " + lp + "/\n");
                    status = sp.upload_tree(lp, to, !quiet) && status;
                    continue;
                }
                uint64_t off = 0;
                if (resume) {
                    LIBSSH2_SFTP_ATTRIBUTES a;
                    if (sp.stat(to, a)) off = a.filesize;
                    if (!quiet) out("Resuming upload of " + lp + " to " + to + "\n");
                } else if (!quiet) {
                    out("Uploading " + lp + " to " + to + "\n");
                }
                status = sp.upload(lp, to, resume && off > 0, off) && status;
            }
            return status ? 0 : 1;
        }
        if (cmd == "mkdir") {
            if (w.size() < 2) {
                err("You must specify a path after a mkdir command.");
                return 1;
            }
            if (!sp.mkdir(rabs(w[1]))) {
                err("remote mkdir \"" + rabs(w[1]) + "\": " + sp.err());
                return 1;
            }
            return 0;
        }
        if (cmd == "rmdir") {
            if (w.size() < 2) {
                err("You must specify a path after a rmdir command.");
                return 1;
            }
            std::string p = rabs(w[1]);
            if (sp.cl.call([&] { return libssh2_sftp_rmdir_ex(sp.sf, p.c_str(), (unsigned)p.size()); })) {
                err("remote rmdir \"" + p + "\": " + sp.err());
                return 1;
            }
            return 0;
        }
        if (cmd == "rm") {
            if (!flags("f", f, i)) return 1;
            if (i >= w.size()) {
                err("You must specify a path after a rm command.");
                return 1;
            }
            std::vector<std::string> names;
            sp.glob(rabs(w[i]), names);
            bool status = true;
            for (auto& p : names) {
                if (!quiet) out("Removing " + p + "\n");
                if (sp.cl.call([&] { return libssh2_sftp_unlink_ex(sp.sf, p.c_str(), (unsigned)p.size()); })) {
                    err("remote delete " + p + ": " + sp.err());
                    status = false;
                }
            }
            return status ? 0 : 1;
        }
        if (cmd == "rename") {
            if (!flags("l", f, i)) return 1;
            if (i + 1 >= w.size()) {
                err("You must specify two paths after a rename command.");
                return 1;
            }
            std::string a = rabs(w[i]), b = rabs(w[i + 1]);
            int rc = sp.cl.call([&] {
                return libssh2_sftp_rename_ex(sp.sf, a.c_str(), (unsigned)a.size(), b.c_str(), (unsigned)b.size(),
                                              LIBSSH2_SFTP_RENAME_OVERWRITE | LIBSSH2_SFTP_RENAME_ATOMIC |
                                                  LIBSSH2_SFTP_RENAME_NATIVE);
            });
            if (rc) {
                err("remote rename \"" + a + "\" to \"" + b + "\": " + sp.err());
                return 1;
            }
            return 0;
        }
        if (cmd == "ln" || cmd == "symlink") {
            if (!flags("s", f, i)) return 1;
            if (i + 1 >= w.size()) {
                err("You must specify two paths after a " + cmd + " command.");
                return 1;
            }
            if (cmd == "ln" && !f.count('s')) {
                err("Server does not support hardlink@openssh.com extension");
                return 1;
            }
            std::string target = w[i], link = rabs(w[i + 1]);
            int rc = sp.cl.call([&] {
                return libssh2_sftp_symlink_ex(sp.sf, link.c_str(), (unsigned)link.size(), (char*)target.c_str(),
                                               (unsigned)target.size(), LIBSSH2_SFTP_SYMLINK);
            });
            if (rc) {
                err("remote symlink file \"" + target + "\" to \"" + link + "\": " + sp.err());
                return 1;
            }
            return 0;
        }
        if (cmd == "chmod" || cmd == "chown" || cmd == "chgrp") {
            if (!flags("h", f, i)) return 1;
            if (i + 1 >= w.size()) {
                err("You must supply a numeric argument to the " + cmd + " command.");
                return 1;
            }
            char* end = nullptr;
            unsigned long val = strtoul(w[i].c_str(), &end, cmd == "chmod" ? 8 : 10);
            if (!end || *end) {
                err("You must supply a numeric argument to the " + cmd + " command.");
                return 1;
            }
            std::vector<std::string> names;
            sp.glob(rabs(w[i + 1]), names);
            bool status = true;
            for (auto& p : names) {
                LIBSSH2_SFTP_ATTRIBUTES a;
                if (!sp.stat(p, a, !f.count('h'))) {
                    err("stat remote: " + sp.err());
                    status = false;
                    continue;
                }
                LIBSSH2_SFTP_ATTRIBUTES n;
                memset(&n, 0, sizeof n);
                if (cmd == "chmod") {
                    n.flags = LIBSSH2_SFTP_ATTR_PERMISSIONS;
                    n.permissions = val & 07777;
                    if (!quiet) {
                        char m[8];
                        snprintf(m, sizeof m, "%lo", val & 07777);
                        out("Changing mode on " + p + "\n");
                    }
                } else {
                    n.flags = LIBSSH2_SFTP_ATTR_UIDGID;
                    n.uid = cmd == "chown" ? val : a.uid;
                    n.gid = cmd == "chgrp" ? val : a.gid;
                    if (!quiet) out(std::string(cmd == "chown" ? "Changing owner on " : "Changing group on ") + p + "\n");
                }
                if (sp.cl.call([&] {
                        return libssh2_sftp_stat_ex(sp.sf, p.c_str(), (unsigned)p.size(), LIBSSH2_SFTP_SETSTAT, &n);
                    })) {
                    err("remote setstat \"" + p + "\": " + sp.err());
                    status = false;
                }
            }
            return status ? 0 : 1;
        }
        if (cmd == "df") {
            if (!flags("hi", f, i)) return 1;
            std::string p = rabs(i < w.size() ? w[i] : "");
            LIBSSH2_SFTP_STATVFS v;
            if (sp.cl.call([&] { return libssh2_sftp_statvfs(sp.sf, p.c_str(), p.size(), &v); })) {
                if (libssh2_session_last_errno(sp.cl.s) == LIBSSH2_ERROR_SFTP_PROTOCOL && sp.last() == 8)
                    err("Server does not support statvfs@openssh.com extension");
                else
                    err("remote statvfs: " + sp.err());
                return 1;
            }
            char line[256];
            if (f.count('i')) {
                out("     Inodes        Used       Avail      (root)    %Capacity\n");
                snprintf(line, sizeof line, "%11llu %11llu %11llu %11llu         %3llu%%\n", (unsigned long long)v.f_files,
                         (unsigned long long)(v.f_files - v.f_ffree), (unsigned long long)v.f_favail,
                         (unsigned long long)v.f_ffree,
                         (unsigned long long)(v.f_files ? 100 * (v.f_files - v.f_ffree) / v.f_files : 0));
            } else if (f.count('h')) {
                out("    Size     Used    Avail   (root)    %Capacity\n");
                uint64_t sz = v.f_frsize * v.f_blocks, fr = v.f_frsize * v.f_bfree, av = v.f_frsize * v.f_bavail;
                snprintf(line, sizeof line, "%8s %8s %8s %8s          %3llu%%\n", human(sz).c_str(), human(sz - fr).c_str(),
                         human(av).c_str(), human(fr).c_str(), (unsigned long long)(sz ? 100 * (sz - fr) / sz : 0));
            } else {
                out("        Size         Used        Avail       (root)    %Capacity\n");
                uint64_t sz = v.f_frsize * v.f_blocks / 1024, fr = v.f_frsize * v.f_bfree / 1024,
                         av = v.f_frsize * v.f_bavail / 1024;
                snprintf(line, sizeof line, "%12llu %12llu %12llu %12llu         %3llu%%\n", (unsigned long long)sz,
                         (unsigned long long)(sz - fr), (unsigned long long)av, (unsigned long long)fr,
                         (unsigned long long)(sz ? 100 * (sz - fr) / sz : 0));
            }
            out(line);
            return 0;
        }
        if (cmd == "copy" || cmd == "cp") {
            err("Server does not support copy-data extension");
            return 1;
        }
        err("Invalid command.");
        return 1;
    }
};

}  // namespace

int c_sftp(Cmd& c) {
    static const char* usage =
        "usage: sftp [-46AaCfNpqrv] [-B buffer_size] [-b batchfile] [-c cipher]\n"
        "          [-D sftp_server_command] [-F ssh_config] [-i identity_file]\n"
        "          [-J destination] [-l limit] [-o ssh_option] [-P port]\n"
        "          [-R num_requests] [-S program] [-s subsystem | sftp_server]\n"
        "          [-X sftp_option] destination\n";
    Settings st;
    st.prog = "sftp";
    std::string batch;
    bool have_batch = false, preserve = false, recurse = false;
    std::vector<std::string> ops;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& w = c.args[i];
        if (w.size() < 2 || w[0] != '-') {
            ops.push_back(w);
            continue;
        }
        for (size_t k = 1; k < w.size(); k++) {
            char o = w[k];
            if (strchr("BbcDFiJloPRSsX", o)) {
                std::string v;
                if (k + 1 < w.size()) v = w.substr(k + 1);
                else if (i + 1 < c.args.size()) v = c.args[++i];
                else {
                    live_err(c, std::string("sftp: option requires an argument -- ") + o + "\n" + usage);
                    return 1;
                }
                k = w.size();
                if (o == 'P') st.cfg.put("port", {v});
                else if (o == 'b') {
                    batch = v;
                    have_batch = true;
                } else if (!common_option(o, v, st, c, "sftp")) return 1;
                continue;
            }
            switch (o) {
            case 'q': st.quiet = true; break;
            case 'v': st.verbose++; break;
            case 'C': st.cfg.put("compression", {"yes"}); break;
            case '4': st.cfg.put("addressfamily", {"inet"}); break;
            case '6': st.cfg.put("addressfamily", {"inet6"}); break;
            case 'p': preserve = true; break;
            case 'r': recurse = true; break;
            case 'A': case 'a': case 'f': case 'N': break;
            default:
                live_err(c, std::string("sftp: illegal option -- ") + o + "\n" + usage);
                return 1;
            }
        }
    }
    if (ops.empty()) {
        live_err(c, usage);
        return 1;
    }
    Dest d;
    if (!parse_uri(ops[0], "sftp", d)) {
        std::string s = ops[0];
        if (!parse_remote(s, d)) {
            size_t at = s.rfind('@');
            if (at != std::string::npos) {
                d.user = s.substr(0, at);
                s = s.substr(at + 1);
            }
            d.host = s;
        }
    }
    // Commands: the batch file ("-": stdin), or stdin.
    std::string script;
    if (have_batch) {
        if (batch == "-") script = c.has_in && c.in ? *c.in : "";
        else if (!vfs::read_file(c.path(batch), script)) {
            live_err(c, "Couldn't open \"" + batch + "\": No such file or directory\n");
            return 1;
        }
        st.quiet = true;
    } else {
        script = c.has_in && c.in ? *c.in : "";
    }
    try {
        Client cl(c, st);
        if (!cl.configure(d.host, d.user, d.port) || !cl.open()) return 255;
        Sftp sp(cl, "sftp");
        sp.sf = cl.sftp();
        if (!sp.sf) return 255;
        SftpShell sh(c, sp);
        sh.quiet = st.quiet;
        sh.lcwd = c.sh->cwd;
        if (!sp.realpath(".", sh.rcwd)) sh.rcwd = "/";
        sh.rcwd_home = sh.rcwd;
        if (!st.quiet) live_err(c, "Connected to " + cl.host + ".\n");
        if (d.has_path && !d.path.empty()) {
            std::string p = sh.rabs(d.path);
            LIBSSH2_SFTP_ATTRIBUTES a;
            if (sp.stat(p, a) && LIBSSH2_SFTP_S_ISDIR(a.permissions)) {
                std::string real;
                sh.rcwd = sp.realpath(p, real) ? real : p;
            } else if (!have_batch) {
                // host:file fetches the file(s) and is done.
                std::vector<std::string> w = {"get"};
                if (preserve) w.push_back("-p");
                if (recurse) w.push_back("-R");
                w.push_back(p);
                if (ops.size() > 1) w.push_back(ops[1]);
                return sh.run(w) == 0 ? 0 : 1;
            }
        }
        int last = 0;
        for (auto& raw : split(script, '\n', false)) {
            std::string line = raw;
            if (!line.empty() && line.back() == '\r') line.pop_back();
            std::string t = trim(line);
            if (have_batch || !c.sh->opt.terminal) {
                live_out(c) += "sftp> " + line + "\n";
                live_out(c);
            }
            if (t.empty() || t[0] == '#') continue;
            bool ignore = false;
            if (t[0] == '-') {
                ignore = true;
                t = trim(t.substr(1));
            } else if (t[0] == '@') {
                t = trim(t.substr(1));
            }
            if (t[0] == '!') {
                std::string o;
                std::string saved = c.sh->cwd;
                c.sh->cwd = sh.lcwd;
                c.sh->eval(t.substr(1), nullptr, false, o);
                c.sh->cwd = saved;
                live_out(c) += o;
                live_out(c);
                continue;
            }
            std::vector<std::string> w = sftp_words(t);
            if (w.empty()) continue;
            int rc = sh.run(w);
            if (rc == 2) return 0;
            if (rc != 0 && have_batch && !ignore) return 1;
            last = rc;
        }
        (void)last;
        return 0;
    } catch (Stop&) {
        return 1;
    }
}

}  // namespace oc::nxsh
