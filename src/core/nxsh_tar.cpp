// nxsh_tar.cpp — tar, as GNU tar works: create, extract, list, append,
// update, delete and compare; GNU, ustar, pax and v7 archives (long names,
// pax headers, base-256 sizes); gzip, bzip2, xz, lzma and zstd compression,
// detected by itself when reading. Everything streams: an archive never has to
// fit in memory. The console's file system has no owners, permissions or
// links, so files go in as switch/switch (uid 1000) 0644 and folders 0755,
// and a link comes out as a copy of what it points to.
#include <fnmatch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>

#include "codec.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_regex.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {

namespace {

constexpr size_t kBlock = 512;
constexpr size_t kRecord = 20 * kBlock;

enum class Format { Gnu, Ustar, Pax, V7 };

struct Member {
    std::string name, link, uname, gname;
    char type = '0';
    uint64_t size = 0;
    int64_t mtime = 0;
    unsigned mode = 0644, uid = 0, gid = 0, devmajor = 0, devminor = 0;
};

bool has_data(char t) { return !strchr("123456", t); }

std::string field(const char* p, size_t n) {
    size_t l = 0;
    while (l < n && p[l]) l++;
    return std::string(p, l);
}

// Octal (with spaces and NULs around it) or GNU's base-256.
bool parse_num(const char* p, size_t n, uint64_t& out) {
    const unsigned char* u = (const unsigned char*)p;
    if (u[0] & 0x80) {
        uint64_t v = u[0] & 0x3f;
        for (size_t i = 1; i < n; i++) v = v << 8 | u[i];
        out = v;
        return true;
    }
    size_t i = 0;
    while (i < n && (p[i] == ' ' || p[i] == 0)) {
        if (p[i] == 0 && i + 1 < n && p[i + 1] == 0 && i == 0) { out = 0; return true; }
        i++;
    }
    uint64_t v = 0;
    bool any = false;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) { v = v * 8 + (uint64_t)(p[i] - '0'); any = true; }
    out = v;
    return any || i == n;
}

void put_num(char* f, size_t len, uint64_t v, bool base256) {
    uint64_t max = len - 1 >= 22 ? UINT64_MAX : (1ull << (3 * (len - 1))) - 1;
    if (v <= max) {
        snprintf(f, len, "%0*llo", (int)(len - 1), (unsigned long long)v);
        return;
    }
    if (!base256) {   // can't happen for the sizes we write: callers check
        memset(f, '7', len - 1);
        f[len - 1] = 0;
        return;
    }
    memset(f, 0, len);
    f[0] = (char)0x80;
    for (size_t i = len - 1; i > 0 && v; i--) { f[i] = (char)(v & 0xff); v >>= 8; }
}

// ── Reading ──

// Takes the archive's bytes as they come and calls back for each member.
class TarReader {
public:
    std::function<bool(const Member&, uint64_t start)> on_member;   // true: wants the data
    std::function<bool(const char*, size_t)> on_data;               // false: stop
    std::function<bool()> on_member_end;                            // false: stop
    std::function<void(const std::string&)> warn;
    bool ignore_zeros = false;

    std::string err;     // set when feed/finish return false
    bool not_tar = false, ended = false, bad = false;
    uint64_t end_offset = 0;   // where the end-of-archive blocks start (or the data ends)
    uint64_t offset = 0;       // bytes consumed

    bool feed(const char* p, size_t n) {
        while (n && !ended) {
            if (st_ == Header) {
                size_t take = std::min(n, kBlock - hdr_.size());
                hdr_.append(p, take);
                p += take; n -= take; offset += take;
                if (hdr_.size() == kBlock) {
                    std::string h;
                    h.swap(hdr_);
                    if (!header(h.data())) return false;
                }
            } else if (st_ == Data || st_ == Meta) {
                size_t take = (size_t)std::min<uint64_t>(n, left_);
                if (st_ == Meta) meta_.append(p, take);
                else if (want_ && take && !on_data(p, take)) { stopped_ = true; return false; }
                p += take; n -= take; offset += take; left_ -= take;
                if (left_ == 0) {
                    st_ = Pad;
                    if (pad_ == 0 && !end_member()) return false;
                }
            } else {
                size_t take = (size_t)std::min<uint64_t>(n, pad_);
                p += take; n -= take; offset += take; pad_ -= take;
                if (pad_ == 0 && !end_member()) return false;
            }
        }
        if (ended) offset += n;
        return true;
    }

    bool finish() {
        if (ended) return true;
        if ((st_ == Data || st_ == Meta || st_ == Pad) && (left_ || pad_)) {
            err = "Unexpected EOF in archive";
            return false;
        }
        if (!any_ && zeros_ == 0) {
            not_tar = true;
            err = "This does not look like a tar archive";
            return false;
        }
        end_offset = zeros_ ? zero_at_ : offset - hdr_.size();
        return true;
    }

private:
    enum State { Header, Data, Meta, Pad } st_ = Header;
    std::string hdr_, meta_;
    uint64_t left_ = 0, pad_ = 0;
    bool want_ = false, any_ = false, skipping_ = false, stopped_ = false;
    int zeros_ = 0;
    uint64_t zero_at_ = 0, member_start_ = 0;
    bool have_start_ = false;
    char meta_type_ = 0;
    std::string longname_, longlink_;
    std::map<std::string, std::string> pax_, gpax_;
    Member cur_;

    bool end_member() {
        st_ = Header;
        if (meta_type_) {
            char t = meta_type_;
            meta_type_ = 0;
            if (t == 'L') longname_ = field(meta_.data(), meta_.size());
            else if (t == 'K') longlink_ = field(meta_.data(), meta_.size());
            else parse_pax(t == 'g' ? gpax_ : pax_);
            meta_.clear();
            return true;
        }
        have_start_ = false;
        if (want_ && on_member_end && !on_member_end()) { stopped_ = true; return false; }
        return true;
    }

    void parse_pax(std::map<std::string, std::string>& into) {
        size_t i = 0;
        while (i < meta_.size()) {
            size_t sp = meta_.find(' ', i);
            if (sp == std::string::npos) break;
            size_t len = (size_t)strtoull(meta_.c_str() + i, nullptr, 10);
            if (len == 0 || i + len > meta_.size()) break;
            std::string rec = meta_.substr(sp + 1, i + len - sp - 1);
            if (!rec.empty() && rec.back() == '\n') rec.pop_back();
            size_t eq = rec.find('=');
            if (eq != std::string::npos) into[rec.substr(0, eq)] = rec.substr(eq + 1);
            i += len;
        }
    }

    bool header(const char* h) {
        uint64_t block_start = offset - kBlock;
        bool zero = true;
        for (size_t i = 0; i < kBlock; i++)
            if (h[i]) { zero = false; break; }
        if (zero) {
            if (zeros_ == 0) zero_at_ = block_start;
            zeros_++;
            if (ignore_zeros) return true;
            if (zeros_ >= 2) {
                ended = true;
                end_offset = zero_at_;
            }
            return true;
        }
        // Checksum: the sum of the bytes, its own field counted as spaces.
        uint64_t stored = 0;
        parse_num(h + 148, 8, stored);
        long usum = 0, ssum = 0;
        for (size_t i = 0; i < kBlock; i++) {
            unsigned char ch = (unsigned char)((i >= 148 && i < 156) ? ' ' : h[i]);
            usum += ch;
            ssum += (signed char)ch;
        }
        if ((uint64_t)usum != stored && (uint64_t)(int64_t)ssum != stored) {
            if (!any_) {
                not_tar = true;
                err = "This does not look like a tar archive";
                return false;
            }
            if (!skipping_) {
                if (warn) warn("Skipping to next header");
                bad = true;
                skipping_ = true;
            }
            return true;
        }
        if (zeros_ == 1 && !ignore_zeros && warn) warn("A lone zero block at " + std::to_string(zero_at_ / kBlock));
        zeros_ = 0;
        skipping_ = false;
        any_ = true;
        if (!have_start_) { member_start_ = block_start; have_start_ = true; }
        Member m;
        std::string magic(h + 257, 6);
        bool posix = magic == std::string("ustar\0", 6);
        m.name = field(h, 100);
        if (posix && h[345]) m.name = field(h + 345, 155) + "/" + m.name;
        uint64_t v = 0;
        parse_num(h + 100, 8, v); m.mode = (unsigned)(v & 07777);
        parse_num(h + 108, 8, v); m.uid = (unsigned)v;
        parse_num(h + 116, 8, v); m.gid = (unsigned)v;
        parse_num(h + 124, 12, m.size);
        parse_num(h + 136, 12, v); m.mtime = (int64_t)v;
        m.type = h[156] ? h[156] : '0';
        m.link = field(h + 157, 100);
        if (magic.compare(0, 5, "ustar") == 0) {
            m.uname = field(h + 265, 32);
            m.gname = field(h + 297, 32);
            parse_num(h + 329, 8, v); m.devmajor = (unsigned)v;
            parse_num(h + 337, 8, v); m.devminor = (unsigned)v;
        }
        if (m.type == '0' && !m.name.empty() && m.name.back() == '/') m.type = '5';
        if (m.type == 'L' || m.type == 'K' || m.type == 'x' || m.type == 'g' || m.type == 'X') {
            meta_type_ = m.type == 'X' ? 'x' : m.type;
            meta_.clear();
            left_ = m.size;
            pad_ = (kBlock - m.size % kBlock) % kBlock;
            st_ = left_ ? Meta : Pad;
            if (!left_ && !pad_) return end_member();
            return true;
        }
        // What the extended headers said wins.
        if (!longname_.empty()) { m.name = longname_; longname_.clear(); }
        if (!longlink_.empty()) { m.link = longlink_; longlink_.clear(); }
        for (auto* px : {&gpax_, &pax_}) {
            for (auto& kv : *px) {
                if (kv.first == "path") m.name = kv.second;
                else if (kv.first == "linkpath") m.link = kv.second;
                else if (kv.first == "size") m.size = strtoull(kv.second.c_str(), nullptr, 10);
                else if (kv.first == "mtime") m.mtime = (int64_t)strtod(kv.second.c_str(), nullptr);
                else if (kv.first == "uid") m.uid = (unsigned)strtoul(kv.second.c_str(), nullptr, 10);
                else if (kv.first == "gid") m.gid = (unsigned)strtoul(kv.second.c_str(), nullptr, 10);
                else if (kv.first == "uname") m.uname = kv.second;
                else if (kv.first == "gname") m.gname = kv.second;
            }
        }
        pax_.clear();
        uint64_t data = has_data(m.type) ? m.size : 0;
        if (!has_data(m.type)) m.size = m.type == '1' || m.type == '2' || m.type == '5' ? 0 : m.size;
        cur_ = m;
        want_ = on_member(cur_, member_start_);
        if (stopped_) return false;
        left_ = data;
        pad_ = (kBlock - data % kBlock) % kBlock;
        st_ = left_ ? Data : Pad;
        if (!left_ && !pad_) return end_member();
        return true;
    }
};

// ── Writing ──

class TarWriter {
public:
    TarWriter(codec::Sink out, Format f) : out_(std::move(out)), fmt_(f) {}
    uint64_t written = 0;
    std::string err;

    // Writes the extended headers a member needs, then its header. err says
    // why a member can't be stored (the caller skips it).
    bool header(const Member& m) {
        std::string name = m.name, link = m.link;
        std::string prefix;
        if (fmt_ == Format::V7) {
            if (name.size() > 99) { err = "file name is too long (max 99); not dumped"; return false; }
            if (link.size() > 99) { err = "link name is too long (max 99); not dumped"; return false; }
        } else if (fmt_ == Format::Gnu) {
            if (name.size() > 100 && !longlink('L', name)) return false;
            if (link.size() > 100 && !longlink('K', link)) return false;
        } else {
            bool fits = name.size() <= 100 || split(name, prefix);
            std::string full = name;
            if (fits && !prefix.empty()) name = name.substr(prefix.size() + 1);
            if (fmt_ == Format::Ustar) {
                if (!fits) { err = "file name is too long (max 256); not dumped"; return false; }
                if (link.size() > 100) { err = "link name is too long (max 100); not dumped"; return false; }
            } else {
                std::string recs;
                if (!fits) recs += record("path", full);
                if (link.size() > 100) recs += record("linkpath", link);
                if (m.size > 077777777777ull) recs += record("size", std::to_string(m.size));
                if (!recs.empty()) {
                    std::string dir = vfs::dirname(full);
                    if (dir.empty() || dir == "/") dir = ".";
                    std::string base = vfs::basename(full.back() == '/' ? full.substr(0, full.size() - 1) : full);
                    Member x;
                    x.name = (dir + "/PaxHeaders/" + base).substr(0, 100);
                    x.type = 'x';
                    x.size = recs.size();
                    x.mtime = m.mtime;
                    x.mode = 0644;
                    if (!raw(x, x.name, "", "") || !data(recs.data(), recs.size()) || !end_member()) return false;
                }
                if (!fits) { prefix.clear(); name = full.substr(0, 100); }
                if (link.size() > 100) link = link.substr(0, 100);
            }
        }
        if (fmt_ == Format::Gnu) {
            if (name.size() > 100) name = name.substr(0, 100);
            if (link.size() > 100) link = link.substr(0, 100);
        }
        return raw(m, name, link, prefix);
    }

    bool data(const char* p, size_t n) {
        if (!emit(p, n)) return false;
        member_bytes_ += n;
        return true;
    }

    bool end_member() {
        size_t pad = (size_t)((kBlock - member_bytes_ % kBlock) % kBlock);
        member_bytes_ = 0;
        static const char zeros[kBlock] = {0};
        return !pad || emit(zeros, pad);
    }

    // Two zero blocks, then zeros up to a whole record of 20 blocks.
    bool finish() {
        static const char zeros[kBlock] = {0};
        if (!emit(zeros, kBlock) || !emit(zeros, kBlock)) return false;
        while (written % kRecord)
            if (!emit(zeros, kBlock)) return false;
        return true;
    }

    void start_at(uint64_t off) { written = off; }

private:
    codec::Sink out_;
    Format fmt_;
    uint64_t member_bytes_ = 0;

    bool emit(const char* p, size_t n) {
        if (!out_(p, n)) { err = "write error"; return false; }
        written += n;
        return true;
    }

    static std::string record(const std::string& k, const std::string& v) {
        size_t body = k.size() + v.size() + 3;   // ' ', '=', '\n'
        size_t len = body + std::to_string(body).size();
        if (std::to_string(len).size() != std::to_string(body).size()) len++;
        return std::to_string(len) + " " + k + "=" + v + "\n";
    }

    static bool split(const std::string& name, std::string& prefix) {
        size_t n = name.size();
        if (n > 256) return false;
        for (size_t i = n > 101 ? n - 101 : 0; i < n && i <= 155; i++) {
            if (name[i] != '/') continue;
            if (n - i - 1 > 100 || n - i - 1 == 0) continue;
            prefix = name.substr(0, i);
            return true;
        }
        return false;
    }

    bool longlink(char type, const std::string& s) {
        Member x;
        x.type = type;
        x.size = s.size() + 1;
        x.mode = 0644;
        x.uname = x.gname = "root";
        std::string body = s;
        body.push_back('\0');
        return raw(x, "././@LongLink", "", "") && data(body.data(), body.size()) && end_member();
    }

    bool raw(const Member& m, const std::string& name, const std::string& link, const std::string& prefix) {
        char h[kBlock];
        memset(h, 0, sizeof h);
        memcpy(h, name.data(), std::min<size_t>(name.size(), 100));
        put_num(h + 100, 8, m.mode & 07777, false);
        put_num(h + 108, 8, m.uid, true);
        put_num(h + 116, 8, m.gid, true);
        put_num(h + 124, 12, m.size, fmt_ == Format::Gnu);
        put_num(h + 136, 12, (uint64_t)(m.mtime < 0 ? 0 : m.mtime), fmt_ == Format::Gnu);
        h[156] = fmt_ == Format::V7 && m.type == '0' ? '\0' : m.type;
        memcpy(h + 157, link.data(), std::min<size_t>(link.size(), 100));
        if (fmt_ == Format::Gnu) memcpy(h + 257, "ustar  ", 8);
        else if (fmt_ != Format::V7) {
            memcpy(h + 257, "ustar", 6);
            memcpy(h + 263, "00", 2);
        }
        if (fmt_ != Format::V7) {
            memcpy(h + 265, m.uname.data(), std::min<size_t>(m.uname.size(), 32));
            memcpy(h + 297, m.gname.data(), std::min<size_t>(m.gname.size(), 32));
            if (fmt_ != Format::Gnu || m.type == '3' || m.type == '4') {
                put_num(h + 329, 8, m.devmajor, false);
                put_num(h + 337, 8, m.devminor, false);
            }
            if (fmt_ != Format::Gnu) memcpy(h + 345, prefix.data(), std::min<size_t>(prefix.size(), 155));
        }
        memset(h + 148, ' ', 8);
        unsigned sum = 0;
        for (size_t i = 0; i < kBlock; i++) sum += (unsigned char)h[i];
        snprintf(h + 148, 8, "%06o", sum);
        h[155] = ' ';
        return emit(h, kBlock);
    }
};

// ── The command ──

struct Transform {
    Regex re;
    std::string repl;   // as sed writes it: \1 to \9, &, \n
    bool global = false;
    int nth = 0;
};

struct Tar {
    Cmd* c = nullptr;
    char mode = 0;   // c x t r u d D(--delete)
    std::string archive = "-";
    std::vector<std::pair<std::string, std::string>> files;   // (directory from -C, name)
    std::vector<std::string> files_from, exclude_from, excludes;
    std::string cur_dir;   // -C as it applies to the files that follow
    std::string extract_dir, extract_dir_arg = ".";
    codec::Kind comp = codec::Kind::None;
    bool comp_set = false, auto_comp = false;
    int verbose = 0;
    bool to_stdout = false, keep_old = false, skip_old = false, keep_newer = false, touch = false, absolute = false;
    bool no_recursion = false, numeric = false, wildcards = false, anchored = false, icase = false, null_names = false;
    bool full_time = false, utc = false, totals = false, remove_files = false, ignore_zeros = false, overwrite_dirs = true;
    bool show_transformed = false, exclude_vcs = false;
    int strip = 0;
    Format format = Format::Gnu;
    std::string owner, group;
    unsigned owner_id = 1000, group_id = 1000;
    bool owner_set = false, group_set = false;
    bool mtime_set = false, clamp_mtime = false;
    std::vector<std::pair<std::string, std::string>> textual_dates;   // (option, text) for -v
    int64_t mtime = 0;
    bool newer_set = false;
    int64_t newer = 0;
    std::vector<Transform> transforms;
    int level = codec::kDefault;

    int status = 0;
    bool warned_slash = false, warned_dotdot = false;
    size_t ugswidth = 19;
    std::string archive_vpath;
    std::vector<std::string> members;     // operands of x/t/d/--delete
    std::vector<bool> member_found;
    std::vector<std::pair<std::string, int64_t>> dir_times;
    struct Link { std::string target_vpath, link_vpath, display; char type; };
    std::vector<Link> links;
    uint64_t bytes = 0;

    void err(const std::string& m) { live_err(*c, "tar: " + m + "\n"); }
    void error(const std::string& m) {
        err(m);
        status = 2;
    }
    int fatal(const std::string& m) {
        err(m);
        err("Error is not recoverable: exiting now");
        return 2;
    }
    // Where -v goes: stderr when the archive or the data goes to stdout.
    void list_line(const std::string& s) {
        bool to_err = to_stdout || ((mode == 'c' || mode == 'r' || mode == 'u') && archive == "-");
        if (to_err) live_err(*c, s);
        else c->out += s;
    }
};

std::string quote_name(const std::string& s) {
    std::string o;
    for (unsigned char ch : s) {
        if (ch == '\\') o += "\\\\";
        else if (ch == '\n') o += "\\n";
        else if (ch == '\t') o += "\\t";
        else if (ch < 32 || ch == 127) {
            char b[8];
            snprintf(b, sizeof b, "\\%03o", ch);
            o += b;
        } else o.push_back((char)ch);
    }
    return o;
}

std::string mode_string(const Member& m) {
    char t = '-';
    switch (m.type) {
        case '5': case 'D': t = 'd'; break;
        case '2': t = 'l'; break;
        case '1': t = 'h'; break;
        case '3': t = 'c'; break;
        case '4': t = 'b'; break;
        case '6': t = 'p'; break;
        case '7': t = 'C'; break;
        case 'M': t = 'M'; break;
        case 'V': t = 'V'; break;
        case 'S': t = 'S'; break;
    }
    std::string s(1, t);
    unsigned md = m.mode;
    const char* rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++) s.push_back(md & (0400u >> i) ? rwx[i] : '-');
    if (md & 04000) s[3] = s[3] == 'x' ? 's' : 'S';
    if (md & 02000) s[6] = s[6] == 'x' ? 's' : 'S';
    if (md & 01000) s[9] = s[9] == 'x' ? 't' : 'T';
    return s;
}

std::string long_line(Tar& t, const Member& m, const std::string& name) {
    std::string user = (t.numeric || m.uname.empty()) ? std::to_string(m.uid) : m.uname;
    std::string group = (t.numeric || m.gname.empty()) ? std::to_string(m.gid) : m.gname;
    std::string size = (m.type == '3' || m.type == '4') ? std::to_string(m.devmajor) + "," + std::to_string(m.devminor) : std::to_string(m.size);
    size_t pad = user.size() + 1 + group.size() + 1 + size.size();
    if (pad > t.ugswidth) t.ugswidth = pad;
    struct tm tm;
    int off;
    broken_down(m.mtime, t.utc, tm, off);
    char ts[64];
    if (t.full_time) snprintf(ts, sizeof ts, "%04d-%02d-%02d %02d:%02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    else snprintf(ts, sizeof ts, "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min);
    std::string line = mode_string(m) + " " + user + "/" + group + " ";
    line.append(t.ugswidth - pad, ' ');
    line += size + " " + ts + " " + quote_name(name);
    if (m.type == '2') line += " -> " + quote_name(m.link);
    else if (m.type == '1') line += " link to " + quote_name(m.link);
    return line + "\n";
}

// GNU's exclusion: a pattern matches the whole name or any part after a '/'.
bool excluded(const Tar& t, const std::string& name) {
    if (t.excludes.empty() && !t.exclude_vcs) return false;
    std::string n = name;
    while (n.size() > 1 && n.back() == '/') n.pop_back();
    auto match = [&](const std::string& pat) {
        if (fnmatch_case(pat, n, t.icase)) return true;
        if (t.anchored) return false;
        for (size_t i = 0; i < n.size(); i++)
            if (n[i] == '/' && fnmatch_case(pat, n.substr(i + 1), t.icase)) return true;
        return false;
    };
    for (auto& p : t.excludes)
        if (match(p)) return true;
    if (t.exclude_vcs)
        for (const char* p : {".git", ".gitignore", ".gitattributes", ".gitmodules", ".svn", ".hg", ".hgignore", ".bzr", "CVS", ".cvsignore", "_darcs"})
            if (match(p)) return true;
    return false;
}

// sed's replacement with the groups of match m in s.
std::string sed_expand(const std::string& r, const std::string& s, const std::vector<long>& m) {
    auto group = [&](size_t g) {
        if (2 * g + 1 >= m.size() || m[2 * g] < 0) return std::string();
        return s.substr((size_t)m[2 * g], (size_t)(m[2 * g + 1] - m[2 * g]));
    };
    std::string out;
    for (size_t i = 0; i < r.size(); i++) {
        char c = r[i];
        if (c == '\\' && i + 1 < r.size()) {
            char n = r[++i];
            if (isdigit((unsigned char)n)) out += group((size_t)(n - '0'));
            else if (n == 'n') out += '\n';
            else out += n;   // \& \\ and the rest stand for themselves
        } else if (c == '&') {
            out += group(0);
        } else {
            out += c;
        }
    }
    return out;
}

std::string apply_transforms(const Tar& t, const std::string& name) {
    std::string s = name;
    for (auto& tr : t.transforms) {
        std::string out;
        std::vector<long> m;
        size_t pos = 0, last = 0;
        int count = 0;
        bool changed = false;
        while (pos <= s.size() && tr.re.search(s.data(), s.size(), pos, &m)) {
            size_t ms = (size_t)m[0], me = (size_t)m[1];
            count++;
            if (!tr.nth || count >= tr.nth) {
                out += s.substr(last, ms - last);
                out += sed_expand(tr.repl, s, m);
                last = me;
                changed = true;
                if (!tr.global) break;
            }
            pos = me > ms ? me : ms + 1;   // an empty match: on to the next character
        }
        if (changed) s = out + s.substr(last);
    }
    return s;
}

// The name as stored: no leading '/' or '../' (unless -P).
std::string safe_name(Tar& t, const std::string& name, bool) {
    if (t.absolute) return name;
    std::string n = name;
    size_t i = 0;
    std::string removed;
    for (;;) {
        if (i < n.size() && n[i] == '/') {
            while (i < n.size() && n[i] == '/') i++;
            removed = removed.empty() ? "/" : removed;
            continue;
        }
        if (n.compare(i, 3, "../") == 0) {
            i += 3;
            removed = "../";
            continue;
        }
        break;
    }
    if (i) {
        std::string what = removed == "../" ? n.substr(0, i) : "/";
        bool& w = what == "/" ? t.warned_slash : t.warned_dotdot;
        if (!w) {
            w = true;
            t.err(std::string("Removing leading `") + what + "' from member names");
        }
        n = n.substr(i);
    }
    return n;
}

bool has_dotdot(const std::string& n) {
    for (auto& seg : split(n, '/', false))
        if (seg == "..") return true;
    return false;
}

// Member operands: a name, or a folder holding it (or a pattern with --wildcards).
int match_member(Tar& t, const std::string& name) {
    if (t.members.empty()) return -2;
    std::string n = name;
    while (n.size() > 1 && n.back() == '/') n.pop_back();
    for (size_t i = 0; i < t.members.size(); i++) {
        std::string m = t.members[i];
        while (m.size() > 1 && m.back() == '/') m.pop_back();
        if (t.wildcards && m.find_first_of("*?[") != std::string::npos) {
            if (fnmatch_case(m, n, t.icase)) return (int)i;
            for (size_t k = 0; k < n.size(); k++)
                if (n[k] == '/' && fnmatch_case(m, n.substr(0, k), t.icase)) return (int)i;
            continue;
        }
        bool eq = t.icase ? to_lower(n) == to_lower(m) : n == m;
        if (eq) return (int)i;
        if (n.size() > m.size() && n[m.size()] == '/' && (t.icase ? to_lower(n.substr(0, m.size())) == to_lower(m) : n.compare(0, m.size(), m) == 0))
            return (int)i;
    }
    return -1;
}

// Opens the archive for reading and runs it through the reader, detecting
// the compression from its first bytes.
bool read_archive(Tar& t, TarReader& r, std::string& fail) {
    Cmd& c = *t.c;
    FILE* f = nullptr;
    size_t spos = 0;
    if (t.archive != "-") {
        f = fopen(vfs::real(t.archive_vpath).c_str(), "rb");
        if (!f || vfs::is_dir(t.archive_vpath)) {
            if (f) fclose(f);
            fail = t.archive + ": Cannot open: " + (vfs::exists(t.archive_vpath) ? std::string("Is a directory") : "No such file or directory");
            return false;
        }
    }
    std::vector<char> buf(64 * 1024);
    auto rd = [&](char* p, size_t cap) -> size_t {
        if (f) return fread(p, 1, cap, f);
        size_t n = std::min(cap, c.in->size() - spos);
        memcpy(p, c.in->data() + spos, n);
        spos += n;
        return n;
    };
    size_t n = rd(buf.data(), buf.size());
    codec::Kind k = t.comp_set && t.comp != codec::Kind::None ? t.comp : codec::sniff(buf.data(), n);
    if (k == codec::Kind::Lzma && !t.comp_set) {
        // .lzma has no magic: only trust it when asked, or when it isn't tar.
        if (n >= kBlock) {
            uint64_t stored = 0;
            parse_num(buf.data() + 148, 8, stored);
            unsigned sum = 0;
            for (size_t i = 0; i < kBlock; i++) sum += (unsigned char)((i >= 148 && i < 156) ? ' ' : buf[i]);
            if (sum == stored) k = codec::Kind::None;
        }
    }
    if (!codec::available(k)) {
        if (f) fclose(f);
        fail = std::string(codec::name(k)) + " is not built into this build";
        return false;
    }
    bool stopped = false;
    auto dec = codec::decoder(k, [&](const char* p, size_t len) {
        if (!r.feed(p, len)) { stopped = true; return false; }
        return true;
    });
    bool ok = true;
    std::string derr;
    while (n) {
        if (!c.alive()) { ok = false; derr = "interrupted"; break; }
        if (!dec->feed(buf.data(), n)) { ok = false; derr = dec->err; break; }
        if (r.ended && k == codec::Kind::None) break;
        n = rd(buf.data(), buf.size());
    }
    if (ok && !dec->finish()) { ok = false; derr = dec->err; }
    if (f) fclose(f);
    if (stopped || (!ok && !r.err.empty())) {
        fail = r.err;
        return false;
    }
    if (!ok) {
        if (k == codec::Kind::None || derr == "interrupted") {
            fail = derr;
            return false;
        }
        // What the compressor would have said, as GNU tar runs it in a pipe.
        int code = 1;
        switch (k) {
            case codec::Kind::Gzip: live_err(c, "\ngzip: stdin: " + derr + "\n"); break;
            case codec::Kind::Bzip2:
                live_err(c, derr == "not a bzip2 file" ? "bzip2: (stdin) is not a bzip2 file.\n" : "bzip2: (stdin): " + derr + "\n");
                code = 2;
                break;
            case codec::Kind::Xz: case codec::Kind::Lzma: live_err(c, "xz: (stdin): " + derr + "\n"); break;
            case codec::Kind::Zstd: live_err(c, "zstd: /*stdin*\\: " + derr + " \n"); break;
            default: live_err(c, std::string(codec::name(k)) + ": stdin: " + derr + "\n"); break;
        }
        fail = "Child returned status " + std::to_string(code);
        return false;
    }
    if (!r.finish()) {
        fail = r.err;
        return false;
    }
    return true;
}

// ── Extract, list, compare ──

int do_read(Tar& t) {
    Cmd& c = *t.c;
    TarReader r;
    r.ignore_zeros = t.ignore_zeros;
    r.warn = [&](const std::string& m) { t.err(m); if (m.rfind("Skipping", 0) == 0) t.status = 2; };
    std::string dest = t.extract_dir;
    if (t.mode == 'x' && !t.to_stdout && !vfs::is_dir(dest))
        return t.fatal(t.extract_dir_arg + ": Cannot open: No such file or directory");
    FILE* out = nullptr;
    std::string out_vpath, out_display;
    int64_t out_mtime = 0;
    std::string cmp_data;
    uint64_t cmp_pos = 0;
    bool cmp_differs = false;
    FILE* cmp_f = nullptr;
    Member cur;
    std::string cur_name;
    r.on_member = [&](const Member& m, uint64_t) -> bool {
        if (!c.alive()) return false;
        std::string orig = safe_name(t, m.name, false);
        if (t.mode == 'x' && !t.absolute && has_dotdot(orig)) {
            t.error(quote_name(m.name) + ": Member name contains '..'");
            return false;
        }
        if (excluded(t, orig)) return false;
        int mi = match_member(t, orig);
        if (mi == -1) return false;
        if (mi >= 0) t.member_found[(size_t)mi] = true;
        std::string name = orig;
        if (t.mode != 't' || t.show_transformed) {
            if (t.strip) {
                auto parts = split(name, '/', false);
                if ((int)parts.size() <= t.strip) return false;
                bool dir = !name.empty() && name.back() == '/';
                name = join(std::vector<std::string>(parts.begin() + t.strip, parts.end()), "/") + (dir ? "/" : "");
            }
            if (!t.transforms.empty()) name = apply_transforms(t, name);
            if (name.empty()) return false;
        }
        std::string shown = t.show_transformed ? name : orig;
        if (t.mode == 't') {
            t.list_line(t.verbose ? long_line(t, m, shown) : quote_name(shown) + "\n");
            return false;
        }
        if (t.verbose) t.list_line(t.verbose > 1 ? long_line(t, m, shown) : quote_name(shown) + "\n");
        cur = m;
        cur_name = name;
        if (t.mode == 'd') {
            std::string vp = vfs::join(dest, name);
            vfs::Stat st = vfs::stat(vp);
            if (m.type == '5') {
                if (!st.exists) { c.out += quote_name(name) + ": Warning: Cannot stat: No such file or directory\n"; t.status = std::max(t.status, 1); }
                return false;
            }
            if (!has_data(m.type)) return false;
            if (!st.exists || st.is_dir) {
                c.out += quote_name(name) + ": Warning: Cannot stat: No such file or directory\n";
                t.status = std::max(t.status, 1);
                return false;
            }
            if (st.mtime != m.mtime) { c.out += quote_name(name) + ": Mod time differs\n"; t.status = std::max(t.status, 1); }
            if (st.size != m.size) { c.out += quote_name(name) + ": Size differs\n"; t.status = std::max(t.status, 1); return false; }
            cmp_f = fopen(vfs::real(vp).c_str(), "rb");
            cmp_pos = 0;
            cmp_differs = false;
            return cmp_f != nullptr;
        }
        // Extract.
        if (t.to_stdout) return has_data(m.type) && m.type != '5';
        std::string vp = vfs::join(dest, name);
        if (!name.empty() && name.back() == '/') vp = vfs::join(dest, name.substr(0, name.size() - 1));
        std::string why;
        if (!vfs::writable(vp, &why)) { t.error(quote_name(name) + ": Cannot open: " + why); return false; }
        if (m.type == '5') {
            if (!vfs::is_dir(vp)) {
                c.before_write(vp);
                std::string e;
                if (vfs::exists(vp)) vfs::remove_file(vp);
                if (!vfs::mkdirs(vp, &e)) { t.error(quote_name(name) + ": Cannot mkdir: " + e); return false; }
            }
            if (!t.touch) t.dir_times.push_back({vp, m.mtime});
            return false;
        }
        if (m.type == '1' || m.type == '2') {
            std::string target = m.link;
            if (m.type == '1') {
                std::string tn = t.absolute ? target : safe_name(t, target, false);
                if (t.strip) {
                    auto parts = split(tn, '/', false);
                    if ((int)parts.size() <= t.strip) return false;
                    tn = join(std::vector<std::string>(parts.begin() + t.strip, parts.end()), "/");
                }
                t.links.push_back({vfs::join(dest, tn), vp, name, '1'});
            } else {
                t.links.push_back({vfs::normalize(vfs::dirname(vp), target), vp, name, '2'});
            }
            return false;
        }
        if (m.type == '3' || m.type == '4' || m.type == '6') {
            t.error(quote_name(name) + ": Cannot mknod: Operation not permitted");
            return false;
        }
        vfs::Stat st = vfs::stat(vp);
        if (st.exists && !st.is_dir) {
            if (t.skip_old) return false;
            if (t.keep_old) { t.error(quote_name(name) + ": Cannot open: File exists"); return false; }
            if (t.keep_newer && st.mtime >= m.mtime) {
                t.err("Current " + quote_name(name) + " is newer or same age");
                return false;
            }
        }
        if (st.is_dir) { t.error(quote_name(name) + ": Cannot open: Is a directory"); return false; }
        std::string parent = vfs::dirname(vp);
        if (!vfs::is_dir(parent)) {
            std::string e;
            if (!vfs::mkdirs(parent, &e)) { t.error(quote_name(name) + ": Cannot mkdir: " + e); return false; }
        }
        c.before_write(vp);
        out = fopen(vfs::real(vp).c_str(), "wb");
        if (!out) { t.error(quote_name(name) + ": Cannot open: " + vfs::errno_string()); return false; }
        out_vpath = vp;
        out_display = name;
        out_mtime = m.mtime;
        return true;
    };
    r.on_data = [&](const char* p, size_t n) -> bool {
        t.bytes += n;
        if (t.mode == 'd') {
            if (cmp_differs || !cmp_f) return true;
            std::string disk(n, '\0');
            size_t got = fread(&disk[0], 1, n, cmp_f);
            if (got != n || memcmp(disk.data(), p, n) != 0) cmp_differs = true;
            cmp_pos += n;
            return true;
        }
        if (t.to_stdout) {
            if (c.out.size() + n > (512u << 20)) { t.error("output too large for a pipe; extract to files"); return false; }
            c.out.append(p, n);
            return true;
        }
        if (out && fwrite(p, 1, n, out) != n) {
            t.error(quote_name(out_display) + ": Cannot write: " + vfs::errno_string());
            fclose(out);
            out = nullptr;
        }
        return true;
    };
    r.on_member_end = [&]() -> bool {
        if (t.mode == 'd') {
            if (cmp_f) { fclose(cmp_f); cmp_f = nullptr; }
            if (cmp_differs) { c.out += quote_name(cur_name) + ": Contents differ\n"; t.status = std::max(t.status, 1); }
            return true;
        }
        if (out) {
            fclose(out);
            out = nullptr;
            if (!t.touch) vfs::set_mtime(out_vpath, out_mtime);
            vfs::written(out_vpath);
        }
        return true;
    };
    std::string fail;
    bool ok = read_archive(t, r, fail);
    if (out) { fclose(out); vfs::written(out_vpath); }
    if (cmp_f) fclose(cmp_f);
    if (!ok) {
        if (r.not_tar) t.error(fail);
        else if (!fail.empty()) return t.fatal(fail);
    }
    // Links: a copy of what they point to, now that it is there.
    for (auto& l : t.links) {
        vfs::Stat st = vfs::stat(l.target_vpath);
        if (!st.exists) {
            if (l.type == '1') t.error(quote_name(l.display) + ": Cannot hard link to " + quote_name(l.target_vpath) + ": No such file or directory");
            else t.error(quote_name(l.display) + ": Cannot create symlink: the console's file system has no links and the target is missing");
            continue;
        }
        if (l.target_vpath == l.link_vpath) continue;
        c.before_write(l.link_vpath);
        std::string e;
        bool done = st.is_dir ? vfs::copy_tree(l.target_vpath, l.link_vpath, &e) : vfs::copy_file(l.target_vpath, l.link_vpath, &e);
        if (!done) t.error(quote_name(l.display) + ": Cannot create link: " + e);
        else vfs::set_mtime(l.link_vpath, st.mtime);
    }
    // Folder times last: writing into a folder changes its time.
    for (auto it = t.dir_times.rbegin(); it != t.dir_times.rend(); ++it) vfs::set_mtime(it->first, it->second);
    for (size_t i = 0; i < t.members.size(); i++) {
        if (t.member_found[i]) continue;
        if (!t.wildcards && t.members[i].find_first_of("*?[") != std::string::npos) {
            t.err("Pattern matching characters used in file names");
            t.err("Use --wildcards to enable pattern matching, or --no-wildcards to suppress this warning");
        }
        t.error(quote_name(t.members[i]) + ": Not found in archive");
    }
    if (t.totals) t.err("Total bytes read: " + std::to_string(r.offset));
    return 0;
}

// ── Create, append, update ──

struct Creator {
    Tar& t;
    TarWriter& w;
    std::map<std::string, int64_t> existing;   // -u: what the archive holds
    bool update = false;

    // Adds a file or folder (and what it holds) under the name given.
    void add(const std::string& base_dir, const std::string& arg, bool top) {
        Cmd& c = *t.c;
        if (!c.alive() || !w.err.empty()) return;
        std::string vp = vfs::normalize(base_dir, arg);
        std::string name = arg;
        while (name.size() > 1 && name.back() == '/') name.pop_back();
        if (excluded(t, name)) return;
        std::string stored = safe_name(t, name, true);
        vfs::Stat st = vfs::stat(vp);
        if (!st.exists) {
            t.error(quote_name(arg) + ": Cannot stat: No such file or directory");
            return;
        }
        if (vp == t.archive_vpath && t.archive != "-") {
            t.err(quote_name(arg) + ": file is the archive; not dumped");
            return;
        }
        if (!t.transforms.empty()) stored = apply_transforms(t, stored);
        Member m;
        m.mtime = st.mtime;
        if (t.mtime_set && (!t.clamp_mtime || m.mtime > t.mtime)) m.mtime = t.mtime;
        m.uid = t.owner_id;
        m.gid = t.group_id;
        if (!t.numeric) {
            m.uname = t.owner_set ? t.owner : "switch";
            m.gname = t.group_set ? t.group : "switch";
        }
        if (st.is_dir) {
            m.type = '5';
            m.mode = 0755;
            m.name = stored.empty() || stored == "." ? stored + (stored.empty() ? "" : "/") : stored + "/";
            if (stored == ".") m.name = "./";
            bool skip_self = update && existing.count(m.name) && existing[m.name] >= m.mtime;
            if (!m.name.empty() && !skip_self) {
                if (t.verbose) {
                    Member shown = m;
                    shown.mtime = st.mtime;
                    t.list_line(t.verbose > 1 ? long_line(t, shown, m.name) : quote_name(m.name) + "\n");
                }
                if (!w.header(m)) {
                    if (!w.err.empty() && w.err != "write error") { t.error(quote_name(m.name) + ": " + w.err); w.err.clear(); }
                    return;
                }
                w.end_member();
            }
            if (t.no_recursion) return;
            std::vector<vfs::Entry> es;
            vfs::list_dir(vp, es);
            std::sort(es.begin(), es.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
            std::string prefix = arg;
            if (!prefix.empty() && prefix.back() != '/') prefix += "/";
            for (auto& e : es) add(base_dir, prefix + e.name, false);
            if (t.remove_files) {
                std::vector<vfs::Entry> left;
                vfs::list_dir(vp, left);
                if (left.empty()) { c.before_write(vp); vfs::remove_tree(vp); }
            }
            return;
        }
        if (t.newer_set && st.mtime < t.newer) return;
        if (update && existing.count(stored) && existing[stored] >= st.mtime) return;
        m.type = '0';
        m.mode = 0644;
        m.name = stored;
        m.size = st.size;
        FILE* f = fopen(vfs::real(vp).c_str(), "rb");
        if (!f) {
            t.error(quote_name(arg) + ": Cannot open: " + vfs::errno_string());
            return;
        }
        if (t.verbose) {
            Member shown = m;
            shown.mtime = st.mtime;
            t.list_line(t.verbose > 1 ? long_line(t, shown, m.name) : quote_name(m.name) + "\n");
        }
        if (!w.header(m)) {
            fclose(f);
            if (!w.err.empty() && w.err != "write error") { t.error(quote_name(m.name) + ": " + w.err); w.err.clear(); }
            return;
        }
        std::vector<char> buf(64 * 1024);
        uint64_t left = m.size;
        while (left && c.alive()) {
            size_t n = fread(buf.data(), 1, (size_t)std::min<uint64_t>(left, buf.size()), f);
            if (n == 0) break;
            if (!w.data(buf.data(), n)) break;
            left -= n;
            t.bytes += n;
        }
        fclose(f);
        if (left && w.err.empty()) {
            // It got shorter while we read it: the header's size still holds.
            t.err(quote_name(arg) + ": File shrank by " + std::to_string(left) + " bytes; padding with zeros");
            std::string zeros((size_t)std::min<uint64_t>(left, 65536), '\0');
            while (left && w.err.empty()) {
                size_t n = (size_t)std::min<uint64_t>(left, zeros.size());
                w.data(zeros.data(), n);
                left -= n;
            }
            t.status = std::max(t.status, 1);
        }
        w.end_member();
        if (t.remove_files && w.err.empty()) {
            c.before_write(vp);
            vfs::remove_file(vp);
        }
    }
};

codec::Kind kind_for_name(const std::string& n) {
    std::string l = to_lower(n);
    for (auto* s : {".tar.gz", ".tgz", ".taz", ".gz"}) if (ends_with(l, s)) return codec::Kind::Gzip;
    for (auto* s : {".tar.bz2", ".tbz", ".tbz2", ".tb2", ".tz2", ".bz2"}) if (ends_with(l, s)) return codec::Kind::Bzip2;
    for (auto* s : {".tar.xz", ".txz", ".xz"}) if (ends_with(l, s)) return codec::Kind::Xz;
    for (auto* s : {".tar.lzma", ".tlz", ".lzma"}) if (ends_with(l, s)) return codec::Kind::Lzma;
    for (auto* s : {".tar.zst", ".tzst", ".zst"}) if (ends_with(l, s)) return codec::Kind::Zstd;
    return codec::Kind::None;
}

int do_create(Tar& t) {
    Cmd& c = *t.c;
    if (t.files.empty()) {
        t.err("Cowardly refusing to create an empty archive");
        c.err += "Try 'tar --help' or 'tar --usage' for more information.\n";
        return 2;
    }
    if (t.archive == "-" && c.tty) return t.fatal("Refusing to write archive contents to terminal (missing -f option?)");
    codec::Kind k = t.comp;
    if (!t.comp_set && t.auto_comp && t.archive != "-") k = kind_for_name(t.archive);
    if (!codec::available(k)) return t.fatal(std::string(codec::name(k)) + " is not built into this build");
    if (k == codec::Kind::Compress) return t.fatal("compress (.Z) archives can only be read; use -z");
    FILE* f = nullptr;
    if (t.archive != "-") {
        std::string why;
        if (!vfs::writable(t.archive_vpath, &why)) return t.fatal(t.archive + ": Cannot open: " + why);
        if (vfs::is_dir(t.archive_vpath)) return t.fatal(t.archive + ": Cannot open: Is a directory");
        c.before_write(t.archive_vpath);
        f = fopen(vfs::real(t.archive_vpath).c_str(), "wb");
        if (!f) return t.fatal(t.archive + ": Cannot open: " + vfs::errno_string());
    }
    bool too_big = false;
    codec::Sink file_sink = [&](const char* p, size_t n) {
        if (f) return fwrite(p, 1, n, f) == n;
        if (c.out.size() + n > (512u << 20)) { too_big = true; return false; }
        c.out.append(p, n);
        return true;
    };
    auto enc = codec::encoder(k, t.level, file_sink);
    TarWriter w([&](const char* p, size_t n) { return enc->feed(p, n); }, t.format);
    Creator cr{t, w, {}, false};
    for (auto& fa : t.files) {
        if (!w.err.empty()) break;
        cr.add(fa.first, fa.second, true);
    }
    bool ok = w.err.empty() && w.finish() && enc->finish();
    if (f) {
        if (fclose(f) != 0) ok = false;
        vfs::written(t.archive_vpath);
    }
    if (too_big) return t.fatal("archive too large for a pipe; write it to a file with -f");
    if (!ok) return t.fatal(t.archive + ": Cannot write: " + (enc->err.empty() ? vfs::errno_string() : enc->err));
    if (t.totals) t.err("Total bytes written: " + std::to_string(w.written));
    return 0;
}

// -r, -u and --delete work on an uncompressed archive file in place.
int do_modify(Tar& t) {
    Cmd& c = *t.c;
    if (t.archive == "-") return t.fatal("Options '-Aru' are incompatible with '-f -'");
    if (t.mode != 'D' && t.files.empty()) return 0;
    bool exists = vfs::is_file(t.archive_vpath);
    if (!exists && t.mode == 'D') return t.fatal(t.archive + ": Cannot open: No such file or directory");
    if (exists) {
        FILE* probe = fopen(vfs::real(t.archive_vpath).c_str(), "rb");
        char head[8] = {0};
        size_t n = probe ? fread(head, 1, sizeof head, probe) : 0;
        if (probe) fclose(probe);
        codec::Kind k = codec::sniff(head, n);
        if (k != codec::Kind::None && k != codec::Kind::Lzma) return t.fatal("Cannot update compressed archives");
    }
    std::string why;
    if (!vfs::writable(t.archive_vpath, &why)) return t.fatal(t.archive + ": Cannot open: " + why);
    // Read what is there: the members (for -u and --delete) and where it ends.
    struct Range { uint64_t start, end; bool drop; };
    std::vector<Range> ranges;
    std::map<std::string, int64_t> existing;
    uint64_t end = 0;
    if (exists) {
        TarReader r;
        r.warn = [&](const std::string& m) { t.err(m); };
        uint64_t start = 0;
        bool drop = false;
        r.on_member = [&](const Member& m, uint64_t s) {
            start = s;
            existing[m.name] = std::max(existing.count(m.name) ? existing[m.name] : INT64_MIN, m.mtime);
            int mi = t.mode == 'D' ? match_member(t, m.name) : -1;
            drop = mi >= 0;
            if (drop) t.member_found[(size_t)mi] = true;
            return true;
        };
        r.on_data = [](const char*, size_t) { return true; };
        r.on_member_end = [&]() {
            ranges.push_back({start, r.offset, drop});
            return true;
        };
        std::string fail;
        bool ok = read_archive(t, r, fail);
        if (!ok && !r.not_tar) return t.fatal(fail);
        if (!ok && r.not_tar) {
            FILE* probe = fopen(vfs::real(t.archive_vpath).c_str(), "rb");
            bool empty = probe && fgetc(probe) == EOF;
            if (probe) fclose(probe);
            if (!empty) { t.error(fail); return 2; }
        }
        end = r.ended ? r.end_offset : r.end_offset;
    }
    c.before_write(t.archive_vpath);
    if (t.mode == 'D') {
        // Copy the members that stay to a new file, then put it in place.
        std::string tmp = t.archive_vpath + ".nxtar";
        FILE* in = fopen(vfs::real(t.archive_vpath).c_str(), "rb");
        FILE* out = fopen(vfs::real(tmp).c_str(), "wb");
        if (!in || !out) {
            if (in) fclose(in);
            if (out) fclose(out);
            return t.fatal(t.archive + ": Cannot open: " + vfs::errno_string());
        }
        TarWriter w([&](const char* p, size_t n) { return fwrite(p, 1, n, out) == n; }, t.format);
        std::vector<char> buf(64 * 1024);
        for (auto& rg : ranges) {
            if (rg.drop) continue;
            fseeko(in, (off_t)rg.start, SEEK_SET);
            uint64_t left = rg.end - rg.start;
            while (left) {
                size_t n = fread(buf.data(), 1, (size_t)std::min<uint64_t>(left, buf.size()), in);
                if (!n) break;
                w.data(buf.data(), n);
                left -= n;
            }
        }
        w.end_member();
        w.finish();
        fclose(in);
        bool ok = fclose(out) == 0;
        if (!ok || !vfs::rename(tmp, t.archive_vpath)) {
            vfs::remove_file(tmp);
            return t.fatal(t.archive + ": Cannot write: " + vfs::errno_string());
        }
        vfs::written(t.archive_vpath);
        for (size_t i = 0; i < t.members.size(); i++)
            if (!t.member_found[i]) t.error(quote_name(t.members[i]) + ": Not found in archive");
        return 0;
    }
    FILE* f = fopen(vfs::real(t.archive_vpath).c_str(), exists ? "r+b" : "wb");
    if (!f) return t.fatal(t.archive + ": Cannot open: " + vfs::errno_string());
    fseeko(f, (off_t)end, SEEK_SET);
    TarWriter w([&](const char* p, size_t n) { return fwrite(p, 1, n, f) == n; }, t.format);
    w.start_at(end);
    Creator cr{t, w, existing, t.mode == 'u'};
    for (auto& fa : t.files) {
        if (!w.err.empty()) break;
        cr.add(fa.first, fa.second, true);
    }
    bool ok = w.err.empty() && w.finish();
    fflush(f);
    if (ftruncate(fileno(f), (off_t)w.written) != 0) {}
    if (fclose(f) != 0) ok = false;
    vfs::written(t.archive_vpath);
    if (!ok) return t.fatal(t.archive + ": Cannot write: " + vfs::errno_string());
    return 0;
}

bool parse_transform(Tar& t, const std::string& expr, std::string& e) {
    // s/REGEX/REPL/FLAGS, several separated by ';'.
    size_t i = 0;
    while (i < expr.size()) {
        if (expr[i] == ';' || expr[i] == ' ') { i++; continue; }
        if (expr[i] != 's' || i + 1 >= expr.size()) { e = "Invalid transform expression"; return false; }
        char d = expr[i + 1];
        std::string parts[3];
        size_t k = i + 2;
        for (int p = 0; p < 2; p++) {
            while (k < expr.size() && expr[k] != d) {
                if (expr[k] == '\\' && k + 1 < expr.size()) {
                    if (expr[k + 1] == d) { parts[p] += d; k += 2; continue; }
                    parts[p] += expr[k];
                    parts[p] += expr[k + 1];
                    k += 2;
                    continue;
                }
                parts[p] += expr[k++];
            }
            if (k >= expr.size()) { e = "Invalid transform expression"; return false; }
            k++;
        }
        while (k < expr.size() && expr[k] != ';') parts[2] += expr[k++];
        i = k;
        Transform tr;
        bool ext = false, icase = false;
        for (char f : parts[2]) {
            if (f == 'g') tr.global = true;
            else if (f == 'i') icase = true;
            else if (f == 'x') ext = true;
            else if (isdigit((unsigned char)f)) tr.nth = tr.nth * 10 + (f - '0');
        }
        std::string err;
        if (!tr.re.compile(parts[0], (ext ? Regex::kExtended : 0) | (icase ? Regex::kIcase : 0), err)) { e = err; return false; }
        tr.repl = parts[1];
        t.transforms.push_back(std::move(tr));
    }
    return true;
}

}  // namespace

// The options GNU tar takes: old style (tar czf), short (-czf) and long.
int c_tar(Cmd& c) {
    Tar t;
    t.c = &c;
    t.cur_dir = t.extract_dir = c.sh->cwd;
    std::vector<std::string> in(c.args.begin() + 1, c.args.end());
    static const char* kWithArg = "fCTXbHINKLFVgG";
    auto usage_err = [&](const std::string& m) {
        c.err += "tar: " + m + "\nTry 'tar --help' or 'tar --usage' for more information.\n";
        return 2;
    };
    // Old style: the first word is a cluster of letters, their values follow.
    std::vector<std::string> a;
    if (!in.empty() && !in[0].empty() && in[0][0] != '-') {
        size_t next = 1;
        for (char ch : in[0]) {
            a.push_back(std::string("-") + ch);
            if (strchr(kWithArg, ch)) {
                if (next >= in.size()) return usage_err(std::string("option requires an argument -- '") + ch + "'");
                a.push_back(in[next++]);
            }
        }
        a.insert(a.end(), in.begin() + (long)next, in.end());
    } else a = in;
    std::vector<std::string> operands;
    std::vector<std::string> operand_dirs;
    auto set_mode = [&](char m) -> bool {
        if (t.mode && t.mode != m) return false;
        t.mode = m;
        return true;
    };
    auto set_comp = [&](codec::Kind k) {
        t.comp = k;
        t.comp_set = true;
    };
    auto parse_owner = [&](const std::string& v, std::string& name, unsigned& id) {
        std::string n = v, num;
        size_t colon = v.find(':');
        if (colon != std::string::npos) { n = v.substr(0, colon); num = v.substr(colon + 1); }
        if (!n.empty() && n[0] == '+') { num = n.substr(1); n.clear(); }
        else if (!n.empty() && std::all_of(n.begin(), n.end(), ::isdigit) && num.empty()) { num = n; n.clear(); }
        if (!num.empty()) id = (unsigned)strtoul(num.c_str(), nullptr, 10);
        else if (n == "root") id = 0;
        name = !n.empty() ? n : id == 0 ? "root" : id == 1000 ? "switch" : std::to_string(id);
    };
    bool end_opts = false;
    std::string errm;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (end_opts || s.size() < 2 || s[0] != '-') {
            operands.push_back(s);
            operand_dirs.push_back(t.cur_dir);
            continue;
        }
        if (s == "--") { end_opts = true; continue; }
        if (s[1] == '-') {
            std::string k = s.substr(2), v;
            size_t eq = k.find('=');
            bool has_v = eq != std::string::npos;
            if (has_v) { v = k.substr(eq + 1); k = k.substr(0, eq); }
            static const std::vector<std::string> names = {
                "create", "extract", "get", "list", "append", "update", "catenate", "concatenate", "delete", "diff", "compare",
                "file", "directory", "files-from", "exclude-from", "exclude", "verbose", "gzip", "gunzip", "ungzip", "bzip2",
                "xz", "lzma", "zstd", "auto-compress", "use-compress-program", "to-stdout", "keep-old-files", "skip-old-files",
                "keep-newer-files", "overwrite", "overwrite-dir", "touch", "preserve-permissions", "same-permissions", "absolute-names",
                "dereference", "no-recursion", "recursion", "strip-components", "transform", "xform", "owner", "group",
                "numeric-owner", "mtime", "clamp-mtime", "sort", "format", "totals", "null", "no-null", "wildcards", "no-wildcards",
                "anchored", "no-anchored", "ignore-case", "no-ignore-case", "show-transformed-names", "one-file-system",
                "warning", "exclude-vcs", "exclude-vcs-ignores", "exclude-caches", "exclude-caches-all", "no-same-owner",
                "no-same-permissions", "same-owner", "preserve", "atime-preserve", "checkpoint", "checkpoint-action",
                "full-time", "utc", "mode", "newer", "after-date", "newer-mtime", "remove-files", "unlink-first",
                "recursive-unlink", "ignore-zeros", "ignore-failed-read", "help", "usage", "version", "blocking-factor",
                "record-size", "quoting-style", "no-overwrite-dir", "delay-directory-restore", "no-delay-directory-restore",
                "sparse", "hard-dereference", "no-auto-compress", "verify", "label", "level", "acls", "xattrs", "selinux",
                "no-acls", "no-xattrs", "no-selinux", "pax-option", "posix", "old-archive", "portability", "check-links",
                "suffix", "backup", "interactive", "confirmation", "show-omitted-dirs", "index-file", "force-local",
                "no-unquote", "unquote", "occurrence", "seek", "no-seek", "lzip", "lzop", "compress", "uncompress", "exclude-backups",
                "exclude-tag", "exclude-tag-all", "exclude-tag-under", "group-map", "owner-map", "starting-file", "to-command",
                "show-stored-names", "show-defaults", "test-label", "volno-file", "multi-volume", "tape-length", "same-order",
                "preserve-order", "info-script", "new-volume-script", "rmt-command", "rsh-command", "block-number", "restrict"};
            std::vector<std::string> hits;
            for (auto& n : names) {
                if (n == k) { hits = {n}; break; }
                if (n.compare(0, k.size(), k) == 0) hits.push_back(n);
            }
            if (hits.empty()) return usage_err("unrecognized option '" + s + "'");
            if (hits.size() > 1) return usage_err("option '" + s + "' is ambiguous");
            k = hits[0];
            static const std::set<std::string> takes = {
                "file", "directory", "files-from", "exclude-from", "exclude", "use-compress-program", "strip-components",
                "transform", "xform", "owner", "group", "mtime", "sort", "format", "warning", "checkpoint-action", "mode",
                "newer", "after-date", "newer-mtime", "blocking-factor", "record-size", "quoting-style", "label", "pax-option",
                "suffix", "index-file", "occurrence", "exclude-tag", "exclude-tag-all", "exclude-tag-under", "group-map",
                "owner-map", "starting-file", "to-command", "volno-file", "tape-length", "info-script", "new-volume-script",
                "rmt-command", "rsh-command", "level"};
            if (takes.count(k) && !has_v) {
                if (i + 1 >= a.size()) return usage_err("option '--" + k + "' requires an argument");
                v = a[++i];
            }
            if (k == "create") { if (!set_mode('c')) goto two_modes; }
            else if (k == "extract" || k == "get") { if (!set_mode('x')) goto two_modes; }
            else if (k == "list") { if (!set_mode('t')) goto two_modes; }
            else if (k == "append") { if (!set_mode('r')) goto two_modes; }
            else if (k == "update") { if (!set_mode('u')) goto two_modes; }
            else if (k == "delete") { if (!set_mode('D')) goto two_modes; }
            else if (k == "diff" || k == "compare") { if (!set_mode('d')) goto two_modes; }
            else if (k == "catenate" || k == "concatenate") { if (!set_mode('A')) goto two_modes; }
            else if (k == "test-label") return usage_err("--test-label is not supported");
            else if (k == "file") t.archive = v;
            else if (k == "directory") { t.cur_dir = vfs::normalize(t.cur_dir, v); t.extract_dir = t.cur_dir; t.extract_dir_arg = v; }
            else if (k == "files-from") t.files_from.push_back(v + "\n" + t.cur_dir);
            else if (k == "exclude-from") t.exclude_from.push_back(v);
            else if (k == "exclude") t.excludes.push_back(v);
            else if (k == "verbose") t.verbose++;
            else if (k == "gzip" || k == "gunzip" || k == "ungzip") set_comp(codec::Kind::Gzip);
            else if (k == "bzip2") set_comp(codec::Kind::Bzip2);
            else if (k == "xz") set_comp(codec::Kind::Xz);
            else if (k == "lzma") set_comp(codec::Kind::Lzma);
            else if (k == "zstd") set_comp(codec::Kind::Zstd);
            else if (k == "compress" || k == "uncompress") set_comp(codec::Kind::Compress);
            else if (k == "lzip" || k == "lzop") return usage_err("--" + k + " is not supported");
            else if (k == "auto-compress") t.auto_comp = true;
            else if (k == "no-auto-compress") t.auto_comp = false;
            else if (k == "use-compress-program") {
                auto words = split(v, ' ', false);
                std::string prog = words.empty() ? "" : vfs::basename(words[0]);
                if (prog == "gzip" || prog == "pigz") set_comp(codec::Kind::Gzip);
                else if (prog == "bzip2" || prog == "pbzip2" || prog == "lbzip2") set_comp(codec::Kind::Bzip2);
                else if (prog == "xz" || prog == "pixz") set_comp(codec::Kind::Xz);
                else if (prog == "lzma") set_comp(codec::Kind::Lzma);
                else if (prog == "zstd" || prog == "pzstd") set_comp(codec::Kind::Zstd);
                else return usage_err(v + ": tar here can't run other programs; use -z, -j, -J or --zstd");
                for (size_t w = 1; w < words.size(); w++)
                    if (words[w].size() > 1 && words[w][0] == '-' && isdigit((unsigned char)words[w][1])) t.level = atoi(words[w].c_str() + 1);
            }
            else if (k == "to-stdout") t.to_stdout = true;
            else if (k == "keep-old-files") t.keep_old = true;
            else if (k == "skip-old-files") t.skip_old = true;
            else if (k == "keep-newer-files") t.keep_newer = true;
            else if (k == "overwrite" || k == "unlink-first" || k == "recursive-unlink") { t.keep_old = t.skip_old = false; }
            else if (k == "touch") t.touch = true;
            else if (k == "absolute-names") t.absolute = true;
            else if (k == "no-recursion") t.no_recursion = true;
            else if (k == "recursion") t.no_recursion = false;
            else if (k == "strip-components") t.strip = atoi(v.c_str());
            else if (k == "transform" || k == "xform") { if (!parse_transform(t, v, errm)) return usage_err(errm); }
            else if (k == "owner") { parse_owner(v, t.owner, t.owner_id); t.owner_set = true; }
            else if (k == "group") { parse_owner(v, t.group, t.group_id); t.group_set = true; }
            else if (k == "numeric-owner") t.numeric = true;
            else if (k == "mtime") {
                t.mtime_set = true;
                if (!v.empty() && (v[0] == '/' || v[0] == '.')) {
                    vfs::Stat st = vfs::stat(c.path(v));
                    if (!st.exists) return usage_err(v + ": Cannot stat: No such file or directory");
                    t.mtime = st.mtime;
                } else if (!parse_date(v, (int64_t)time(nullptr), false, t.mtime)) return usage_err("Substituting " + v + " for unknown date format");
                else t.textual_dates.push_back({"--mtime", v});
            }
            else if (k == "clamp-mtime") t.clamp_mtime = true;
            else if (k == "newer" || k == "after-date" || k == "newer-mtime") {
                t.newer_set = true;
                if (!v.empty() && (v[0] == '/' || v[0] == '.')) t.newer = vfs::stat(c.path(v)).mtime;
                else if (!parse_date(v, (int64_t)time(nullptr), false, t.newer)) return usage_err("Substituting " + v + " for unknown date format");
                else t.textual_dates.push_back({"--" + k, v});
            }
            else if (k == "sort") { if (v != "name" && v != "none" && v != "inode") return usage_err("invalid argument '" + v + "' for '--sort'"); }
            else if (k == "format" || k == "posix" || k == "old-archive" || k == "portability") {
                std::string f = k == "format" ? v : k == "posix" ? "posix" : "v7";
                if (f == "gnu" || f == "oldgnu") t.format = Format::Gnu;
                else if (f == "ustar") t.format = Format::Ustar;
                else if (f == "pax" || f == "posix") t.format = Format::Pax;
                else if (f == "v7") t.format = Format::V7;
                else return usage_err("Invalid archive format");
            }
            else if (k == "totals") t.totals = true;
            else if (k == "null") t.null_names = true;
            else if (k == "no-null") t.null_names = false;
            else if (k == "wildcards") t.wildcards = true;
            else if (k == "no-wildcards") t.wildcards = false;
            else if (k == "anchored") t.anchored = true;
            else if (k == "no-anchored") t.anchored = false;
            else if (k == "ignore-case") t.icase = true;
            else if (k == "no-ignore-case") t.icase = false;
            else if (k == "show-transformed-names") t.show_transformed = true;
            else if (k == "show-stored-names") t.show_transformed = false;
            else if (k == "exclude-vcs") t.exclude_vcs = true;
            else if (k == "full-time") t.full_time = true;
            else if (k == "utc") t.utc = true;
            else if (k == "remove-files") t.remove_files = true;
            else if (k == "ignore-zeros") t.ignore_zeros = true;
            else if (k == "interactive" || k == "confirmation") return usage_err("--" + k + " can't ask questions here");
            else if (k == "to-command" || k == "info-script" || k == "new-volume-script" || k == "rmt-command" || k == "rsh-command")
                return usage_err("--" + k + ": tar here can't run other programs");
            else if (k == "multi-volume" || k == "tape-length" || k == "volno-file") return usage_err("multi-volume archives are not supported");
            else if (k == "help" || k == "usage") {
                c.out += "Usage: tar [OPTION...] [FILE]...\n"
                         "  tar -cf archive.tar foo bar   # Create archive.tar from files foo and bar.\n"
                         "  tar -tvf archive.tar          # List all files in archive.tar verbosely.\n"
                         "  tar -xf archive.tar           # Extract all files from archive.tar.\n"
                         "Modes: -c -x -t -r -u -d --delete. Compression: -z -j -J --zstd --lzma -a (read: detected).\n"
                         "Common: -f FILE -C DIR -v -O -k -m -P --strip-components=N --exclude=PAT -T FILE -X FILE\n"
                         "        --transform=s/A/B/ --owner --group --numeric-owner --mtime=DATE --format=gnu|ustar|pax|v7\n";
                return 0;
            } else if (k == "version") {
                c.out += "tar (nxsh) works like GNU tar 1.35\n";
                return 0;
            }
            // The rest change nothing on the console (owners, permissions, ACLs, checkpoints, ...).
            continue;
        two_modes:
            return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option");
        }
        for (size_t k = 1; k < s.size(); k++) {
            char ch = s[k];
            std::string v;
            if (strchr(kWithArg, ch)) {
                v = s.substr(k + 1);
                if (v.empty()) {
                    if (i + 1 >= a.size()) return usage_err(std::string("option requires an argument -- '") + ch + "'");
                    v = a[++i];
                }
                k = s.size();
            }
            switch (ch) {
                case 'c': if (!set_mode('c')) return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option"); break;
                case 'x': if (!set_mode('x')) return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option"); break;
                case 't': if (!set_mode('t')) return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option"); break;
                case 'r': if (!set_mode('r')) return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option"); break;
                case 'u': if (!set_mode('u')) return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option"); break;
                case 'd': if (!set_mode('d')) return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option"); break;
                case 'A': if (!set_mode('A')) return usage_err("You may not specify more than one '-Acdtrux', '--delete' or  '--test-label' option"); break;
                case 'f': t.archive = v; break;
                case 'C': t.cur_dir = vfs::normalize(t.cur_dir, v); t.extract_dir = t.cur_dir; t.extract_dir_arg = v; break;
                case 'T': t.files_from.push_back(v + "\n" + t.cur_dir); break;
                case 'X': t.exclude_from.push_back(v); break;
                case 'v': t.verbose++; break;
                case 'z': set_comp(codec::Kind::Gzip); break;
                case 'j': set_comp(codec::Kind::Bzip2); break;
                case 'J': set_comp(codec::Kind::Xz); break;
                case 'Z': set_comp(codec::Kind::Compress); break;
                case 'a': t.auto_comp = true; break;
                case 'O': t.to_stdout = true; break;
                case 'k': t.keep_old = true; break;
                case 'm': t.touch = true; break;
                case 'P': t.absolute = true; break;
                case 'i': t.ignore_zeros = true; break;
                case 'H':
                    if (v == "gnu" || v == "oldgnu") t.format = Format::Gnu;
                    else if (v == "ustar") t.format = Format::Ustar;
                    else if (v == "pax" || v == "posix") t.format = Format::Pax;
                    else if (v == "v7") t.format = Format::V7;
                    else return usage_err("Invalid archive format");
                    break;
                case 'I': {
                    std::string prog = vfs::basename(split(v, ' ', false).empty() ? v : split(v, ' ', false)[0]);
                    if (prog == "gzip" || prog == "pigz") set_comp(codec::Kind::Gzip);
                    else if (prog == "bzip2" || prog == "pbzip2" || prog == "lbzip2") set_comp(codec::Kind::Bzip2);
                    else if (prog == "xz" || prog == "pixz") set_comp(codec::Kind::Xz);
                    else if (prog == "zstd" || prog == "pzstd") set_comp(codec::Kind::Zstd);
                    else return usage_err(v + ": tar here can't run other programs; use -z, -j, -J or --zstd");
                    for (auto& w : split(v, ' ', false))
                        if (w.size() > 1 && w[0] == '-' && isdigit((unsigned char)w[1])) t.level = atoi(w.c_str() + 1);
                    break;
                }
                case 'N':
                    t.newer_set = true;
                    if (!parse_date(v, (int64_t)time(nullptr), false, t.newer)) t.newer = vfs::stat(c.path(v)).mtime;
                    break;
                case 'w': return usage_err("-w can't ask questions here");
                case 'M': case 'L': case 'F': case 'V': case 'g': case 'G': case 'K':
                    return usage_err(std::string("-") + ch + " (multi-volume, labels, incremental) is not supported");
                case 'b': case 'B': case 'h': case 'p': case 'o': case 's': case 'S': case 'U': case 'W': case 'l': case 'R':
                    break;   // nothing to do on the console's file system
                default:
                    return usage_err(std::string("invalid option -- '") + ch + "'");
            }
        }
    }
    if (!t.mode) return usage_err("You must specify one of the '-Acdtrux', '--delete' or '--test-label' options");
    if (t.verbose)
        for (auto& td : t.textual_dates) {
            int64_t when = 0;
            parse_date(td.second, (int64_t)time(nullptr), false, when);
            std::string canon = format_date("%Y-%m-%d %H:%M:%S", when, 0, false);
            if (canon != td.second) t.err("Option " + td.first + ": Treating date '" + td.second + "' as " + canon);
        }
    if (t.mode == 'A') return t.fatal("-A is not supported: extract both archives and create a new one");
    // Lists of names and patterns from files.
    for (auto& ff : t.files_from) {
        size_t nl = ff.find('\n');
        std::string file = ff.substr(0, nl), dir = ff.substr(nl + 1);
        std::string data;
        if (file == "-") data = *c.in;
        else if (!vfs::read_file(c.path(file), data)) return t.fatal(file + ": Cannot open: No such file or directory");
        std::vector<std::string> names;
        split_records(data, t.null_names ? '\0' : '\n', names);
        for (auto& n : names) {
            if (!t.null_names && !n.empty() && n.back() == '\r') n.pop_back();
            if (n.empty()) continue;
            if (t.mode == 'c' || t.mode == 'r' || t.mode == 'u') t.files.push_back({dir, n});
            else t.members.push_back(n);
        }
    }
    for (auto& xf : t.exclude_from) {
        std::string data;
        if (!vfs::read_file(c.path(xf), data)) return t.fatal(xf + ": Cannot open: No such file or directory");
        std::vector<std::string> pats;
        split_records(data, t.null_names ? '\0' : '\n', pats);
        for (auto& p : pats)
            if (!p.empty()) t.excludes.push_back(p);
    }
    for (size_t i = 0; i < operands.size(); i++) {
        if (t.mode == 'c' || t.mode == 'r' || t.mode == 'u') t.files.push_back({operand_dirs[i], operands[i]});
        else t.members.push_back(operands[i]);
    }
    t.member_found.assign(t.members.size(), false);
    if (t.archive != "-") t.archive_vpath = c.path(t.archive);
    else if ((t.mode == 'x' || t.mode == 't' || t.mode == 'd') && !c.has_in && c.tty)
        return t.fatal("Refusing to read archive contents from terminal (missing -f option?)");
    int r = 0;
    switch (t.mode) {
        case 'c': r = do_create(t); break;
        case 'x': case 't': case 'd': r = do_read(t); break;
        default: r = do_modify(t); break;
    }
    if (r) return r;
    if (t.status == 2) t.err("Exiting with failure status due to previous errors");
    return t.status;
}
}  // namespace oc::nxsh
