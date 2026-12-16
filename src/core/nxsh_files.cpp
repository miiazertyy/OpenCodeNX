// nxsh_files.cpp — file commands of nxsh (Phase 6.1b): find with the whole
// expression language (-o, !, parentheses, -exec, -printf, -prune, -delete),
// xargs, ls, stat, touch, dd and mktemp, as GNU findutils and coreutils
// behave. The SD card is FAT32 or exFAT: one user, no links, files 0644 and
// folders 0755.
#include <fnmatch.h>

#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "../platform/platform.hpp"
#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_regex.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh {
namespace {

const char* kUser = "switch";
const int kUid = 1000;

// A stable inode-like number for a path (FAT has none).
uint64_t fake_inode(const std::string& vp) {
    uint64_t h = 1469598103934665603ull;
    for (char ch : vp) { h ^= (unsigned char)ch; h *= 1099511628211ull; }
    return (h % 9000000) + 1000000;
}
std::string perm_string(bool dir) { return dir ? "drwxr-xr-x" : "-rw-r--r--"; }
uint64_t blocks_1k(uint64_t size, bool dir) { return dir ? 4 : (size + 4095) / 4096 * 4; }

std::string ls_time(int64_t t, int64_t now) {
    // Within six months: "Dec  7 10:00"; older or in the future: "Dec  7  2025".
    bool recent = t <= now + 3600 && now - t < 15778476;
    return format_date(recent ? "%b %e %H:%M" : "%b %e  %Y", t, 0, false);
}

std::string human_size(uint64_t n) {
    // GNU ls -h: 1023, 1.0K, 9.9K, 10K, 1.5M (rounded up).
    if (n < 1024) return std::to_string(n);
    const char* u = "KMGTPE";
    double x = (double)n;
    int k = -1;
    while (x >= 1024 && k < 5) { x /= 1024; k++; }
    char buf[32];
    if (x < 10) {
        double r = std::ceil(x * 10) / 10;
        if (r >= 10) snprintf(buf, sizeof buf, "%.0f%c", r, u[k]);
        else snprintf(buf, sizeof buf, "%.1f%c", r, u[k]);
    } else {
        snprintf(buf, sizeof buf, "%.0f%c", std::ceil(x), u[k]);
    }
    return buf;
}

// ─── ls ──────────────────────────────────────────────────────────────────────

struct LsItem {
    std::string name;    // as shown
    std::string vpath;
    vfs::Entry e;
};

int c_ls(Cmd& c) {
    bool all = false, almost = false, lng = false, one = false, cols = false, across = false, dirs_only = false, classify = false;
    bool slash = false, human = false, by_size = false, by_time = false, rev = false, rec = false, inode = false, numeric = false;
    bool no_owner = false, no_group = false, unsorted = false, by_ext = false, by_version = false, comma = false, quote = false;
    bool full_time = false, dirs_first = false, show_blocks = false, si = false;
    std::vector<std::string> ops;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-" || a.empty() || a[0] != '-') { ops.push_back(a); continue; }
        if (a == "--") { for (i++; i < c.args.size(); i++) ops.push_back(c.args[i]); break; }
        if (a[1] == '-') {
            std::string l = a.substr(2);
            if (l == "all") all = true;
            else if (l == "almost-all") almost = true;
            else if (l == "directory") dirs_only = true;
            else if (l == "classify" || l == "classify=auto" || l == "classify=always" || l == "file-type") classify = true;
            else if (l == "human-readable") human = true;
            else if (l == "si") human = si = true;
            else if (l == "reverse") rev = true;
            else if (l == "recursive") rec = true;
            else if (l == "inode") inode = true;
            else if (l == "numeric-uid-gid") { numeric = true; lng = true; }
            else if (l == "full-time") { full_time = true; lng = true; }
            else if (l == "group-directories-first") dirs_first = true;
            else if (l == "quote-name") quote = true;
            else if (l == "size") show_blocks = true;
            else if (starts_with(l, "sort=")) {
                std::string v = l.substr(5);
                if (v == "size") by_size = true; else if (v == "time") by_time = true; else if (v == "none") unsorted = true;
                else if (v == "extension") by_ext = true; else if (v == "version") by_version = true;
            } else if (starts_with(l, "color") || starts_with(l, "time-style") || starts_with(l, "indicator-style") || l == "show-control-chars" ||
                       starts_with(l, "hide") || starts_with(l, "ignore") || starts_with(l, "quoting-style") || starts_with(l, "width") ||
                       l == "literal" || starts_with(l, "block-size") || l == "dereference") {
            } else return c.fail("unrecognized option '" + a + "'", 2);
            continue;
        }
        for (size_t k = 1; k < a.size(); k++) {
            switch (a[k]) {
                case 'a': all = true; break;
                case 'A': almost = true; break;
                case 'l': lng = true; break;
                case '1': one = true; cols = across = comma = false; break;
                case 'C': cols = true; one = false; break;
                case 'x': across = true; one = false; break;
                case 'm': comma = true; break;
                case 'd': dirs_only = true; break;
                case 'F': classify = true; break;
                case 'p': slash = true; break;
                case 'h': human = true; break;
                case 'S': by_size = true; break;
                case 't': by_time = true; break;
                case 'r': rev = true; break;
                case 'R': rec = true; break;
                case 'i': inode = true; break;
                case 'n': numeric = lng = true; break;
                case 'g': no_owner = lng = true; break;
                case 'o': no_group = lng = true; break;
                case 'G': no_group = true; break;
                case 'U': case 'f': unsorted = true; if (a[k] == 'f') all = true; break;
                case 'X': by_ext = true; break;
                case 'v': by_version = true; break;
                case 'Q': quote = true; break;
                case 's': show_blocks = true; break;
                case 'k': case 'L': case 'H': case 'N': case 'b': case 'q': case 'c': case 'u': case 'B': case 'T': case 'w': case 'I': break;
                default: return c.fail(std::string("invalid option -- '") + a[k] + "'", 2);
            }
        }
    }
    (void)si;
    bool tty = c.tty && c.sh->opt.terminal && !one && !lng && !comma;
    if (!cols && !across && !comma && !lng && !one && tty) cols = true;
    int width = 80;
    std::string cw = c.sh->get("COLUMNS");
    if (!cw.empty() && atoi(cw.c_str()) > 0) width = atoi(cw.c_str());
    int64_t now = now_ms() / 1000;
    int status = 0;

    auto sorter = [&](std::vector<LsItem>& v) {
        if (!unsorted) {
            std::stable_sort(v.begin(), v.end(), [&](const LsItem& x, const LsItem& y) {
                if (dirs_first && x.e.is_dir != y.e.is_dir) return x.e.is_dir;
                if (by_size && x.e.size != y.e.size) return x.e.size > y.e.size;
                if (by_time && x.e.mtime != y.e.mtime) return x.e.mtime > y.e.mtime;
                if (by_ext) {
                    std::string ex = vfs::extension(x.name), ey = vfs::extension(y.name);
                    if (ex != ey) return ex < ey;
                }
                if (by_version) {
                    // Numbers inside names compare as numbers.
                    size_t i = 0, j = 0;
                    const std::string &a = x.name, &b = y.name;
                    while (i < a.size() && j < b.size()) {
                        if (isdigit((unsigned char)a[i]) && isdigit((unsigned char)b[j])) {
                            size_t i2 = i, j2 = j;
                            while (i2 < a.size() && isdigit((unsigned char)a[i2])) i2++;
                            while (j2 < b.size() && isdigit((unsigned char)b[j2])) j2++;
                            unsigned long long na = strtoull(a.substr(i, i2 - i).c_str(), nullptr, 10), nb = strtoull(b.substr(j, j2 - j).c_str(), nullptr, 10);
                            if (na != nb) return na < nb;
                            i = i2; j = j2;
                        } else {
                            if (a[i] != b[j]) return (unsigned char)a[i] < (unsigned char)b[j];
                            i++; j++;
                        }
                    }
                    return a.size() - i < b.size() - j;
                }
                return x.name < y.name;
            });
        }
        if (rev && !unsorted) std::reverse(v.begin(), v.end());
    };
    auto decorate = [&](const LsItem& it) {
        std::string n = quote ? "\"" + it.name + "\"" : it.name;
        if ((classify || slash) && it.e.is_dir) n += "/";
        return n;
    };
    auto print_list = [&](std::vector<LsItem>& items, bool total_line) {
        if (lng) {
            uint64_t total = 0;
            size_t wl = 1, wu = 1, wg = 1, ws = 1, wi = 1, wb = 1;
            std::vector<std::vector<std::string>> rows;
            for (auto& it : items) {
                total += blocks_1k(it.e.size, it.e.is_dir);
                std::string size = human ? human_size(it.e.is_dir ? 4096 : it.e.size) : std::to_string(it.e.is_dir ? 4096 : it.e.size);
                std::string user = numeric ? std::to_string(kUid) : kUser;
                std::string tm = full_time ? format_date("%Y-%m-%d %H:%M:%S.000000000 %z", it.e.mtime, 0, false) : ls_time(it.e.mtime, now);
                std::string blocks = human ? human_size(blocks_1k(it.e.size, it.e.is_dir) * 1024) : std::to_string(blocks_1k(it.e.size, it.e.is_dir));
                rows.push_back({std::to_string(fake_inode(it.vpath)), blocks, perm_string(it.e.is_dir), it.e.is_dir ? "2" : "1", user, user, size, tm, decorate(it)});
                wi = std::max(wi, rows.back()[0].size());
                wb = std::max(wb, rows.back()[1].size());
                wl = std::max(wl, rows.back()[3].size());
                wu = std::max(wu, user.size());
                wg = std::max(wg, user.size());
                ws = std::max(ws, size.size());
            }
            if (total_line) c.out += "total " + (human ? human_size(total * 1024) : std::to_string(total)) + "\n";
            for (auto& r : rows) {
                std::string line;
                if (inode) line += std::string(wi - r[0].size(), ' ') + r[0] + " ";
                if (show_blocks) line += std::string(wb - r[1].size(), ' ') + r[1] + " ";
                line += r[2] + " " + std::string(wl - r[3].size(), ' ') + r[3] + " ";
                if (!no_owner) line += r[4] + std::string(wu - r[4].size(), ' ') + " ";
                if (!no_group) line += r[5] + std::string(wg - r[5].size(), ' ') + " ";
                line += std::string(ws - r[6].size(), ' ') + r[6] + " " + r[7] + " " + r[8];
                c.out += line + "\n";
                if (!c.alive()) return;
            }
            return;
        }
        std::vector<std::string> names;
        for (auto& it : items) {
            std::string n = decorate(it);
            if (show_blocks) n = std::to_string(blocks_1k(it.e.size, it.e.is_dir)) + " " + n;
            if (inode) n = std::to_string(fake_inode(it.vpath)) + " " + n;
            names.push_back(n);
        }
        if (show_blocks && total_line) {
            uint64_t total = 0;
            for (auto& it : items) total += blocks_1k(it.e.size, it.e.is_dir);
            c.out += "total " + std::to_string(total) + "\n";
        }
        if (comma) {
            std::string line;
            for (size_t k = 0; k < names.size(); k++) {
                std::string piece = names[k] + (k + 1 < names.size() ? "," : "");
                if (!line.empty() && (int)(line.size() + 1 + piece.size()) > width) { c.out += line + "\n"; line.clear(); }
                line += (line.empty() ? "" : " ") + piece;
            }
            if (!line.empty()) c.out += line + "\n";
            return;
        }
        if (!cols && !across) {
            for (auto& n : names) c.out += n + "\n";
            return;
        }
        if (names.empty()) return;
        // The fewest rows whose columns fit the width (two spaces between).
        size_t n = names.size(), rows = n;
        std::vector<size_t> best;
        for (size_t r = 1; r <= n; r++) {
            size_t ncols = (n + r - 1) / r;
            std::vector<size_t> w(ncols, 0);
            for (size_t k = 0; k < n; k++) {
                size_t col = across ? k % ncols : k / r;
                w[col] = std::max(w[col], (size_t)utf8_width(names[k]));
            }
            size_t total = 0;
            for (size_t k = 0; k < ncols; k++) total += w[k] + (k + 1 < ncols ? 2 : 0);
            if ((int)total <= width || r == n) { rows = r; best = w; break; }
        }
        size_t ncols = best.size();
        for (size_t r = 0; r < rows; r++) {
            std::string line;
            for (size_t col = 0; col < ncols; col++) {
                size_t k = across ? r * ncols + col : col * rows + r;
                if (k >= n) break;
                size_t next = across ? k + 1 : k + rows;
                line += names[k];
                bool last = col + 1 >= ncols || next >= n || (across && (r * ncols + col + 1) >= n);
                if (!last) line += std::string(best[col] - (size_t)utf8_width(names[k]) + 2, ' ');
            }
            c.out += line + "\n";
        }
    };

    if (ops.empty()) ops.push_back(".");
    std::vector<LsItem> files, dirs;
    for (auto& op : ops) {
        std::string p = c.path(op);
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) { c.err += "ls: cannot access '" + op + "': No such file or directory\n"; status = 2; continue; }
        LsItem it{op, p, {}};
        it.e.name = op;
        it.e.is_dir = st.is_dir;
        it.e.size = st.size;
        it.e.mtime = st.mtime;
        (st.is_dir && !dirs_only ? dirs : files).push_back(it);
    }
    sorter(files);
    print_list(files, false);
    sorter(dirs);
    bool headers = ops.size() > 1 || rec;
    bool first = files.empty();
    std::function<void(const LsItem&)> list_dir = [&](const LsItem& d) {
        std::vector<vfs::Entry> es;
        std::string e;
        if (!first) c.out += "\n";
        first = false;
        if (!vfs::list_dir(d.vpath, es, &e)) { c.err += "ls: cannot open directory '" + d.name + "': " + e + "\n"; status = 2; return; }
        std::vector<LsItem> items;
        if (all) {
            vfs::Entry dot{".", true, 0, d.e.mtime}, dotdot{"..", true, 0, d.e.mtime};
            items.push_back({".", d.vpath, dot});
            items.push_back({"..", vfs::dirname(d.vpath), dotdot});
        }
        for (auto& en : es) {
            if (!all && !almost && !en.name.empty() && en.name[0] == '.') continue;
            items.push_back({en.name, vfs::join(d.vpath, en.name), en});
        }
        sorter(items);
        if (headers) c.out += d.name + ":\n";
        print_list(items, true);
        if (rec) {
            for (auto& it : items) {
                if (!it.e.is_dir || it.name == "." || it.name == "..") continue;
                if (!c.alive() || c.out.size() > (64u << 20)) return;
                LsItem sub = it;
                sub.name = d.name == "/" ? "/" + it.name : d.name + "/" + it.name;
                list_dir(sub);
            }
        }
    };
    for (auto& d : dirs) list_dir(d);
    return status;
}

// ─── stat ────────────────────────────────────────────────────────────────────

std::string stat_time(int64_t t) { return format_date("%Y-%m-%d %H:%M:%S.000000000 %z", t, 0, false); }

// One %-directive of stat -c, with printf flags, width and precision.
std::string stat_format(const std::string& fmt, const std::string& name, const std::string& vp, const vfs::Stat& st, bool fs, bool printf_mode) {
    std::string out;
    uint64_t total = 0, freeb = 0;
    if (fs) vfs::disk_space(vp, total, freeb);
    for (size_t i = 0; i < fmt.size(); i++) {
        char ch = fmt[i];
        if (printf_mode && ch == '\\' && i + 1 < fmt.size()) {
            char n = fmt[++i];
            switch (n) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case '\\': out += '\\'; break;
                case '"': out += '"'; break;
                case 'a': out += '\a'; break;
                case 'r': out += '\r'; break;
                case '0': out += '\0'; break;
                default: out += '\\'; out += n;
            }
            continue;
        }
        if (ch != '%' || i + 1 >= fmt.size()) { out += ch; continue; }
        size_t j = i + 1;
        std::string spec = "%";
        while (j < fmt.size() && strchr("-+ #0'", fmt[j])) spec += fmt[j++];
        while (j < fmt.size() && (isdigit((unsigned char)fmt[j]) || fmt[j] == '.')) spec += fmt[j++];
        if (j < fmt.size() && (fmt[j] == 'H' || fmt[j] == 'L')) j++;   // %Hd %Ld: major and minor
        if (j >= fmt.size()) { out += fmt.substr(i); break; }
        char d = fmt[j];
        i = j;
        bool isnum = true;
        long long n = 0;
        std::string s;
        if (fs) {
            switch (d) {
                case 'n': s = name; isnum = false; break;
                case 'i': n = 0; break;
                case 'l': n = 255; break;
                case 't': s = "1c"; isnum = false; break;   // vfat
                case 'T': s = "vfat"; isnum = false; break;
                case 's': case 'S': n = 32768; break;
                case 'b': n = (long long)(total / 32768); break;
                case 'f': case 'a': n = (long long)(freeb / 32768); break;
                case 'c': case 'd': n = 0; break;
                case '%': s = "%"; isnum = false; break;
                default: s = std::string("?"); isnum = false;
            }
        } else {
            switch (d) {
                case 'a': s = st.is_dir ? "755" : "644"; isnum = false; break;
                case 'A': s = perm_string(st.is_dir); isnum = false; break;
                case 'b': n = (long long)(blocks_1k(st.size, st.is_dir) * 2); break;
                case 'B': n = 512; break;
                case 'C': s = "?"; isnum = false; break;
                case 'd': case 'D': case 't': case 'T': n = 0; break;
                case 'f': s = st.is_dir ? "41ed" : "81a4"; isnum = false; break;
                case 'F': s = st.is_dir ? "directory" : st.size ? "regular file" : "regular empty file"; isnum = false; break;
                case 'g': case 'u': n = kUid; break;
                case 'G': case 'U': s = kUser; isnum = false; break;
                case 'h': n = st.is_dir ? 2 : 1; break;
                case 'i': n = (long long)fake_inode(vp); break;
                case 'm': s = "/"; isnum = false; break;
                case 'n': s = name; isnum = false; break;
                case 'N': s = "'" + name + "'"; isnum = false; break;
                case 'o': n = 4096; break;
                case 's': n = (long long)(st.is_dir ? 4096 : st.size); break;
                case 'w': s = "-"; isnum = false; break;
                case 'W': n = 0; break;
                case 'x': case 'y': case 'z': s = stat_time(st.mtime); isnum = false; break;
                case 'X': case 'Y': case 'Z': n = st.mtime; break;
                case '%': s = "%"; isnum = false; break;
                default: s = std::string("?"); isnum = false;
            }
        }
        char buf[512];
        if (isnum) snprintf(buf, sizeof buf, (spec + "lld").c_str(), n);
        else snprintf(buf, sizeof buf, (spec + "s").c_str(), s.c_str());
        out += buf;
    }
    return out;
}

int c_stat(Cmd& c) {
    std::string fmt;
    bool has_fmt = false, printf_mode = false, fs = false, terse = false;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        if ((a == "-c" || a == "--format") && i + 1 < c.args.size()) { fmt = c.args[++i]; has_fmt = true; }
        else if (starts_with(a, "--format=")) { fmt = a.substr(9); has_fmt = true; }
        else if (starts_with(a, "-c") && a.size() > 2) { fmt = a.substr(2); has_fmt = true; }
        else if (a == "--printf" && i + 1 < c.args.size()) { fmt = c.args[++i]; has_fmt = printf_mode = true; }
        else if (starts_with(a, "--printf=")) { fmt = a.substr(9); has_fmt = printf_mode = true; }
        else if (a == "-f" || a == "--file-system") fs = true;
        else if (a == "-t" || a == "--terse") terse = true;
        else if (a == "-L" || a == "--dereference" || a == "--cached=never") {}
        else return c.fail("invalid option -- '" + a.substr(1) + "'");
    }
    if (files.empty()) return c.fail("missing operand");
    int status = 0;
    for (auto& f : files) {
        std::string p = c.path(f);
        vfs::Stat st = vfs::stat(p);
        if (!st.exists) { c.err += "stat: cannot statx '" + f + "': No such file or directory\n"; status = 1; continue; }
        if (has_fmt) {
            c.out += stat_format(fmt, f, p, st, fs, printf_mode);
            if (!printf_mode) c.out += "\n";
            continue;
        }
        if (terse) {
            c.out += stat_format(fs ? "%n %i %l %t %s %S %b %f %a %c %d" : "%n %s %b %f %u %g %D %i %h %t %T %X %Y %Z %W %o", f, p, st, fs, false) + "\n";
            continue;
        }
        if (fs) {
            c.out += stat_format("  File: \"%n\"\n    ID: %-8i Namelen: %-7l Type: %T\nBlock size: %-10s Fundamental block size: %S\n"
                                 "Blocks: Total: %-10b Free: %-10f Available: %a\nInodes: Total: %-10c Free: %d\n", f, p, st, true, false);
            continue;
        }
        std::string shown = f.find(' ') != std::string::npos ? "'" + f + "'" : f;
        c.out += "  File: " + shown + "\n" +
                 stat_format("  Size: %-10s\tBlocks: %-10b IO Block: %-6o %F\nDevice: 0,0\tInode: %-11i Links: %h\n"
                             "Access: (0%a/%A)  Uid: (%5u/%8U)   Gid: (%5g/%8G)\nAccess: %x\nModify: %y\nChange: %z\n Birth: %w\n", f, p, st, false, false);
    }
    return status;
}

// ─── touch ───────────────────────────────────────────────────────────────────

// touch -t [[CC]YY]MMDDhhmm[.ss]
bool parse_stamp(const std::string& s, int64_t& out) {
    std::string main = s, secs = "00";
    size_t dot = s.find('.');
    if (dot != std::string::npos) { main = s.substr(0, dot); secs = s.substr(dot + 1); }
    for (char ch : main + secs) if (!isdigit((unsigned char)ch)) return false;
    if (secs.size() != 2 || (main.size() != 8 && main.size() != 10 && main.size() != 12)) return false;
    struct tm now_tm;
    int off;
    broken_down(now_ms() / 1000, false, now_tm, off);
    int year = now_tm.tm_year + 1900;
    size_t k = 0;
    if (main.size() == 12) { year = atoi(main.substr(0, 4).c_str()); k = 4; }
    else if (main.size() == 10) { int yy = atoi(main.substr(0, 2).c_str()); year = yy < 69 ? 2000 + yy : 1900 + yy; k = 2; }
    char buf[64];
    snprintf(buf, sizeof buf, "%04d-%s-%s %s:%s:%s", year, main.substr(k, 2).c_str(), main.substr(k + 2, 2).c_str(), main.substr(k + 4, 2).c_str(),
             main.substr(k + 6, 2).c_str(), secs.c_str());
    return parse_date(buf, now_ms() / 1000, false, out);
}

int c_touch(Cmd& c) {
    bool no_create = false, has_time = false;
    int64_t when = now_ms() / 1000;
    std::vector<std::string> files;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a == "-" || a.empty() || a[0] != '-') { files.push_back(a); continue; }
        auto take = [&](const std::string& opt, std::string& v) {
            if (a == opt && i + 1 < c.args.size()) { v = c.args[++i]; return true; }
            if (opt.size() > 2 && starts_with(a, opt + "=")) { v = a.substr(opt.size() + 1); return true; }
            if (opt.size() == 2 && starts_with(a, opt) && a.size() > 2) { v = a.substr(2); return true; }
            return false;
        };
        std::string v;
        if (take("-d", v) || take("--date", v)) {
            if (!parse_date(v, now_ms() / 1000, false, when)) return c.fail("invalid date format '" + v + "'");
            has_time = true;
        } else if (take("-t", v)) {
            if (!parse_stamp(v, when)) return c.fail("invalid date format '" + v + "'");
            has_time = true;
        } else if (take("-r", v) || take("--reference", v)) {
            vfs::Stat st = vfs::stat(c.path(v));
            if (!st.exists) return c.fail("failed to get attributes of '" + v + "': No such file or directory");
            when = st.mtime;
            has_time = true;
        } else if (a == "-c" || a == "--no-create") no_create = true;
        else if (a == "-a" || a == "-m" || a == "-h" || a == "--no-dereference" || starts_with(a, "--time=")) {}
        else {
            bool ok = true;
            for (size_t k = 1; k < a.size(); k++) if (!strchr("acmh", a[k])) ok = false; else if (a[k] == 'c') no_create = true;
            if (!ok) return c.fail("invalid option -- '" + a.substr(1) + "'");
        }
    }
    if (files.empty()) return c.fail("missing file operand");
    int status = 0;
    for (auto& f : files) {
        std::string p = c.path(f);
        bool existed = vfs::exists(p);
        if (!existed) {
            if (no_create) continue;
            c.before_write(p);
            std::string e;
            if (!vfs::write_file(p, "", false, &e)) { c.err += "touch: cannot touch '" + f + "': " + e + "\n"; status = 1; continue; }
            if (!has_time) continue;
        } else {
            c.before_write(p);
        }
        std::string e;
        if (!vfs::set_mtime(p, when, &e)) {
            if (!has_time && vfs::is_file(p)) {
                // No utimes() here: writing the file again moves its time to now.
                std::string d;
                if (vfs::read_file(p, d) && vfs::write_file(p, d, false)) continue;
            }
            if (!(existed == false && !has_time)) { c.err += "touch: setting times of '" + f + "': " + e + "\n"; status = 1; }
        }
    }
    return status;
}

// ─── dd ──────────────────────────────────────────────────────────────────────

bool dd_number(const std::string& s, uint64_t& out) {
    // N, Nc, Nw, Nb, NkB, NK, NKiB, NMB, NM, ... and AxB products.
    size_t x = s.find('x');
    if (x != std::string::npos) {
        uint64_t a, b;
        if (!dd_number(s.substr(0, x), a) || !dd_number(s.substr(x + 1), b)) return false;
        out = a * b;
        return true;
    }
    char* end;
    uint64_t v = strtoull(s.c_str(), &end, 10);
    if (end == s.c_str()) return false;
    std::string u = end;
    static const std::map<std::string, uint64_t> mult = {
        {"", 1}, {"c", 1}, {"w", 2}, {"b", 512}, {"kB", 1000}, {"K", 1024}, {"k", 1024}, {"KiB", 1024}, {"MB", 1000000},
        {"M", 1u << 20}, {"MiB", 1u << 20}, {"GB", 1000000000ull}, {"G", 1ull << 30}, {"GiB", 1ull << 30}, {"TB", 1000000000000ull},
        {"T", 1ull << 40}, {"TiB", 1ull << 40}};
    auto it = mult.find(u);
    if (it == mult.end()) return false;
    out = v * it->second;
    return true;
}

std::string si_size(double v, bool iec) {
    const char* u[] = {"B", "kB", "MB", "GB", "TB", "PB"};
    const char* ui[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    double base = iec ? 1024 : 1000;
    int k = 0;
    while (v >= base && k < 5) { v /= base; k++; }
    char buf[32];
    snprintf(buf, sizeof buf, v < 10 && k ? "%.1f %s" : "%.0f %s", v, iec ? ui[k] : u[k]);
    return buf;
}

int c_dd(Cmd& c) {
    std::string inf, outf;
    uint64_t ibs = 512, obs = 512, count = UINT64_MAX, skip = 0, seek = 0;
    bool notrunc = false, sync = false, ucase = false, lcase = false, noerror = false, swab = false, excl = false, nocreat = false;
    bool skip_bytes = false, count_bytes = false, seek_bytes = false, append = false, fullblock = false;
    std::string status;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        size_t eq = a.find('=');
        if (eq == std::string::npos) return c.fail("unrecognized operand '" + a + "'");
        std::string k = a.substr(0, eq), v = a.substr(eq + 1);
        uint64_t n = 0;
        auto num = [&]() -> bool {
            if (!dd_number(v, n)) { c.fail("invalid number: '" + v + "'"); return false; }
            return true;
        };
        if (k == "if") inf = v;
        else if (k == "of") outf = v;
        else if (k == "bs") { if (!num() || !n) return 1; ibs = obs = n; }
        else if (k == "ibs") { if (!num() || !n) return 1; ibs = n; }
        else if (k == "obs") { if (!num() || !n) return 1; obs = n; }
        else if (k == "count") { if (!num()) return 1; count = n; }
        else if (k == "skip" || k == "iseek") { if (!num()) return 1; skip = n; }
        else if (k == "seek" || k == "oseek") { if (!num()) return 1; seek = n; }
        else if (k == "status") status = v;
        else if (k == "conv" || k == "iflag" || k == "oflag") {
            for (auto& f : split(v, ',', false)) {
                if (f == "notrunc") notrunc = true;
                else if (f == "sync") sync = true;
                else if (f == "ucase") ucase = true;
                else if (f == "lcase") lcase = true;
                else if (f == "noerror") noerror = true;
                else if (f == "swab") swab = true;
                else if (f == "excl") excl = true;
                else if (f == "nocreat") nocreat = true;
                else if (f == "skip_bytes") skip_bytes = true;
                else if (f == "count_bytes") count_bytes = true;
                else if (f == "seek_bytes") seek_bytes = true;
                else if (f == "append") append = true;
                else if (f == "fullblock") fullblock = true;
                else if (f == "fsync" || f == "fdatasync" || f == "direct" || f == "dsync" || f == "sync" || f == "nonblock" || f == "noatime" ||
                         f == "nocache" || f == "binary" || f == "text") {}
                else return c.fail("invalid " + k + ": '" + f + "'");
            }
        } else return c.fail("unrecognized operand '" + a + "'");
    }
    (void)noerror;
    (void)fullblock;
    // Input.
    enum { STDIN, ZERO, RANDOM, NUL, FILEIN } src = STDIN;
    FILE* in = nullptr;
    size_t in_pos = 0;
    if (!inf.empty()) {
        if (inf == "/dev/zero") src = ZERO;
        else if (inf == "/dev/urandom" || inf == "/dev/random") src = RANDOM;
        else if (inf == "/dev/null") src = NUL;
        else if (inf == "/dev/stdin" || inf == "-") src = STDIN;
        else {
            std::string p = c.path(inf);
            vfs::Stat st = vfs::stat(p);
            if (!st.exists) return c.fail("failed to open '" + inf + "': No such file or directory");
            if (st.is_dir) return c.fail("failed to open '" + inf + "': Is a directory");
            in = fopen(vfs::real(p).c_str(), "rb");
            if (!in) return c.fail("failed to open '" + inf + "': " + vfs::errno_string());
            src = FILEIN;
        }
    }
    uint64_t skip_b = skip_bytes ? skip : skip * ibs;
    if (src == FILEIN && skip_b) fseeko(in, (off_t)skip_b, SEEK_SET);
    else if (src == STDIN) in_pos = (size_t)std::min<uint64_t>(skip_b, c.in->size());
    // Output.
    enum { STDOUT, DISCARD, FILEOUT } dst = STDOUT;
    FILE* out = nullptr;
    std::string out_vpath;
    uint64_t seek_b = seek_bytes ? seek : seek * obs;
    if (!outf.empty() && outf != "/dev/stdout" && outf != "-") {
        if (outf == "/dev/null") dst = DISCARD;
        else {
            out_vpath = c.path(outf);
            std::string why;
            if (!vfs::writable(out_vpath, &why)) { if (in) fclose(in); return c.fail("failed to open '" + outf + "': " + why); }
            c.before_write(out_vpath);
            bool exists = vfs::exists(out_vpath);
            if (exists && excl) { if (in) fclose(in); return c.fail("failed to open '" + outf + "': File exists"); }
            if (!exists && nocreat) { if (in) fclose(in); return c.fail("failed to open '" + outf + "': No such file or directory"); }
            std::string rp = vfs::real(out_vpath);
            if (append) out = fopen(rp.c_str(), "ab");
            else if (exists && (notrunc || seek_b)) out = fopen(rp.c_str(), "r+b");
            else out = fopen(rp.c_str(), "wb");
            if (!out) { if (in) fclose(in); return c.fail("failed to open '" + outf + "': " + vfs::errno_string()); }
            if (seek_b && !append) {
                fseeko(out, 0, SEEK_END);
                off_t end = ftello(out);
                if ((uint64_t)end < seek_b) {
                    std::string zeros(65536, '\0');
                    for (uint64_t left = seek_b - (uint64_t)end; left;) {
                        size_t n = (size_t)std::min<uint64_t>(left, zeros.size());
                        fwrite(zeros.data(), 1, n, out);
                        left -= n;
                    }
                }
                fseeko(out, (off_t)seek_b, SEEK_SET);
            }
            dst = FILEOUT;
        }
    }
    int64_t t0 = now_us();
    uint64_t full_in = 0, part_in = 0, full_out = 0, part_out = 0, bytes = 0, total_in = 0;
    std::string block, pending;
    bool fail = false;
    auto flush_out = [&](bool final) {
        while (pending.size() >= obs || (final && !pending.empty())) {
            size_t n = (size_t)std::min<uint64_t>(obs, pending.size());
            if (dst == STDOUT) c.out.append(pending, 0, n);
            else if (dst == FILEOUT && fwrite(pending.data(), 1, n, out) != n) { c.fail("error writing '" + outf + "': " + vfs::errno_string()); fail = true; }
            if (n == obs) full_out++; else part_out++;
            bytes += n;
            pending.erase(0, n);
            if (fail) return;
        }
    };
    while (!fail && c.alive()) {
        uint64_t want = ibs;
        if (count != UINT64_MAX) {
            if (count_bytes) { if (total_in >= count) break; want = std::min<uint64_t>(ibs, count - total_in); }
            else if (full_in + part_in >= count) break;
        }
        block.resize((size_t)want);
        size_t got = 0;
        switch (src) {
            case ZERO: memset(&block[0], 0, (size_t)want); got = (size_t)want; break;
            case RANDOM: platform::random_bytes(&block[0], (size_t)want); got = (size_t)want; break;
            case NUL: got = 0; break;
            case STDIN: got = (size_t)std::min<uint64_t>(want, c.in->size() - in_pos); memcpy(&block[0], c.in->data() + in_pos, got); in_pos += got; break;
            case FILEIN: got = fread(&block[0], 1, (size_t)want, in); break;
        }
        if (got == 0) break;
        block.resize(got);
        total_in += got;
        if (got == ibs) full_in++; else part_in++;
        if (sync && got < ibs) block.resize((size_t)ibs, '\0');
        if (swab) for (size_t k = 0; k + 1 < block.size(); k += 2) std::swap(block[k], block[k + 1]);
        if (ucase) for (auto& ch : block) ch = (char)toupper((unsigned char)ch);
        if (lcase) for (auto& ch : block) ch = (char)tolower((unsigned char)ch);
        pending += block;
        flush_out(false);
        if (dst == STDOUT && c.out.size() > (256u << 20)) break;
        if (src == ZERO || src == RANDOM) {
            if (count == UINT64_MAX && dst != FILEOUT) { if (bytes > (64u << 20)) break; }
        }
    }
    flush_out(true);
    if (in) fclose(in);
    if (out) {
        if (!notrunc && !append && seek_b) {
            fflush(out);
            off_t pos = ftello(out);
            if (ftruncate(fileno(out), pos) != 0) {}
        }
        fclose(out);
        vfs::written(out_vpath);
    }
    if (status != "none") {
        char buf[256];
        snprintf(buf, sizeof buf, "%llu+%llu records in\n%llu+%llu records out\n", (unsigned long long)full_in, (unsigned long long)part_in,
                 (unsigned long long)full_out, (unsigned long long)part_out);
        c.err += buf;
        if (status != "noxfer") {
            double secs = std::max(1e-6, (double)(now_us() - t0) / 1e6);
            std::string sizes;
            if (bytes >= 1000) sizes = " (" + si_size((double)bytes, false) + (bytes >= 1024 ? ", " + si_size((double)bytes, true) : "") + ")";
            snprintf(buf, sizeof buf, "%llu bytes%s copied, %g s, %s/s\n", (unsigned long long)bytes, sizes.c_str(), secs, si_size((double)bytes / secs, false).c_str());
            c.err += buf;
        }
    }
    return fail ? 1 : 0;
}

// ─── mktemp ──────────────────────────────────────────────────────────────────

int c_mktemp(Cmd& c) {
    bool dir = false, dry = false, quiet = false, use_tmp = false;
    std::string tmpdir, templ, suffix;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a.empty() || a[0] != '-') { if (!templ.empty()) return c.fail("too many templates"); templ = a; continue; }
        if (a == "-p" && i + 1 < c.args.size()) { tmpdir = c.args[++i]; use_tmp = true; }
        else if (starts_with(a, "--tmpdir")) { use_tmp = true; if (a.size() > 9) tmpdir = a.substr(9); }
        else if (starts_with(a, "-p") && a.size() > 2) { tmpdir = a.substr(2); use_tmp = true; }
        else if (starts_with(a, "--suffix=")) suffix = a.substr(9);
        else if (a == "--directory") dir = true;
        else if (a == "--dry-run") dry = true;
        else if (a == "--quiet") quiet = true;
        else {
            for (size_t k = 1; k < a.size(); k++) {
                if (a[k] == 'd') dir = true;
                else if (a[k] == 'u') dry = true;
                else if (a[k] == 'q') quiet = true;
                else if (a[k] == 't') use_tmp = true;
                else return c.fail(std::string("invalid option -- '") + a[k] + "'");
            }
        }
    }
    if (templ.empty()) { templ = "tmp.XXXXXXXXXX"; use_tmp = true; }
    size_t xs = 0;
    while (xs < templ.size() && templ[templ.size() - 1 - xs] == 'X') xs++;
    if (xs < 3) {
        if (quiet) return 1;
        return c.fail("too few X's in template '" + templ + "'");
    }
    std::string base;
    if (use_tmp && templ.find('/') == std::string::npos) {
        if (tmpdir.empty()) tmpdir = c.sh->get("TMPDIR");
        if (tmpdir.empty()) tmpdir = vfs::join(vfs::home(), "tmp");
        base = tmpdir;
    }
    static const char* chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    for (int attempt = 0; attempt < 100; attempt++) {
        std::string name = templ;
        for (size_t k = 0; k < xs; k++) name[name.size() - 1 - k] = chars[random_u64() % 62];
        name += suffix;
        std::string shown = base.empty() ? name : (base.back() == '/' ? base + name : base + "/" + name);
        std::string p = c.path(shown);
        if (vfs::exists(p)) continue;
        if (!dry) {
            c.before_write(p);
            std::string e;
            vfs::mkdirs(vfs::dirname(p), &e);
            bool ok = dir ? vfs::mkdirs(p, &e) : vfs::write_file(p, "", false, &e);
            if (!ok) {
                if (quiet) return 1;
                return c.fail("failed to create " + std::string(dir ? "directory" : "file") + " via template '" + shown + "': " + e);
            }
        }
        c.out += shown + "\n";
        return 0;
    }
    return c.fail("failed to create a unique name from '" + templ + "'");
}

// ─── find ────────────────────────────────────────────────────────────────────

struct FindItem {
    std::string label;   // as printed
    std::string vpath;
    std::string root;    // the starting point it was found under
    vfs::Entry e;
    int depth = 0;
};

// An Emacs regular expression (find's default type) as ERE: \( \) \| group
// and alternate, while ( ) | { } are plain characters.
static std::string emacs_to_ere(const std::string& p) {
    std::string out;
    for (size_t i = 0; i < p.size(); i++) {
        char c = p[i];
        if (c == '[') {   // a bracket expression goes over as it is
            size_t j = i + 1;
            if (j < p.size() && p[j] == '^') j++;
            if (j < p.size() && p[j] == ']') j++;
            while (j < p.size() && p[j] != ']') {
                if (p[j] == '[' && j + 1 < p.size() && strchr(":.=", p[j + 1])) {
                    size_t e = p.find(std::string(1, p[j + 1]) + "]", j + 2);
                    if (e != std::string::npos) {
                        j = e + 2;
                        continue;
                    }
                }
                j++;
            }
            if (j >= p.size()) {   // unmatched: the compiler says so
                out += p.substr(i);
                break;
            }
            out += p.substr(i, j + 1 - i);
            i = j;
        } else if (c == '\\' && i + 1 < p.size()) {
            char n = p[++i];
            if (n == '(' || n == ')' || n == '|') out += n;
            else {
                out += '\\';
                out += n;
            }
        } else if (strchr("()|{}", c)) {
            out += '\\';
            out += c;
        } else {
            out += c;
        }
    }
    return out;
}

struct FNode {
    enum Kind { And, Or, Not, Comma, Prim } kind;
    std::unique_ptr<FNode> l, r;
    std::string op;
    std::vector<std::string> args;   // the primary's arguments (or the command of -exec)
    bool plus = false;               // -exec ... {} +
    Regex re;
    int64_t num = 0;
    char cmp = '=';
    std::vector<std::string> batch;  // -exec ... + collects paths
    std::string batch_dir;
};

struct Finder {
    Cmd& c;
    int maxdepth = -1, mindepth = 0;
    bool depth_first = false;
    std::string regextype = "emacs";   // for the -regex primaries after -regextype
    bool quit = false;
    bool prune = false;    // set by -prune for the current item
    int status = 0;
    int64_t now = now_ms() / 1000;
    std::map<std::string, std::string> files_out;   // -fprint FILE
    explicit Finder(Cmd& cmd) : c(cmd) {}

    std::vector<std::string> tok;
    size_t pos = 0;
    std::string err;

    static bool is_action(const std::string& op) {
        static const char* acts[] = {"-print", "-print0", "-printf", "-fprint", "-fprint0", "-fprintf", "-ls", "-fls", "-delete",
                                     "-exec", "-execdir", "-ok", "-okdir", "-quit"};
        for (auto* a : acts) if (op == a) return true;
        return false;
    }
    bool has_action(const FNode* n) const {
        if (!n) return false;
        if (n->kind == FNode::Prim) return is_action(n->op);
        return has_action(n->l.get()) || has_action(n->r.get());
    }

    std::unique_ptr<FNode> prim(const std::string& op) {
        auto n = std::make_unique<FNode>();
        n->kind = FNode::Prim;
        n->op = op;
        return n;
    }
    std::unique_ptr<FNode> join2(FNode::Kind k, std::unique_ptr<FNode> a, std::unique_ptr<FNode> b) {
        auto n = std::make_unique<FNode>();
        n->kind = k;
        n->l = std::move(a);
        n->r = std::move(b);
        return n;
    }

    // expr: comma-separated or-lists.
    std::unique_ptr<FNode> parse_comma() {
        auto l = parse_or();
        while (l && pos < tok.size() && tok[pos] == ",") {
            pos++;
            auto r = parse_or();
            if (!r) return nullptr;
            l = join2(FNode::Comma, std::move(l), std::move(r));
        }
        return l;
    }
    std::unique_ptr<FNode> parse_or() {
        auto l = parse_and();
        while (l && pos < tok.size() && (tok[pos] == "-o" || tok[pos] == "-or")) {
            pos++;
            auto r = parse_and();
            if (!r) { if (err.empty()) err = "invalid expression; you have used a binary operator '-o' with nothing after it."; return nullptr; }
            l = join2(FNode::Or, std::move(l), std::move(r));
        }
        return l;
    }
    std::unique_ptr<FNode> parse_and() {
        auto l = parse_not();
        while (l && pos < tok.size() && tok[pos] != "-o" && tok[pos] != "-or" && tok[pos] != ")" && tok[pos] != ",") {
            if (tok[pos] == "-a" || tok[pos] == "-and") pos++;
            auto r = parse_not();
            if (!r) { if (err.empty()) err = "invalid expression; you have used a binary operator '-a' with nothing after it."; return nullptr; }
            l = join2(FNode::And, std::move(l), std::move(r));
        }
        return l;
    }
    std::unique_ptr<FNode> parse_not() {
        if (pos >= tok.size()) return nullptr;
        if (tok[pos] == "!" || tok[pos] == "-not") {
            pos++;
            auto x = parse_not();
            if (!x) { if (err.empty()) err = "invalid expression; '!' needs something after it."; return nullptr; }
            auto n = std::make_unique<FNode>();
            n->kind = FNode::Not;
            n->l = std::move(x);
            return n;
        }
        if (tok[pos] == "(") {
            pos++;
            auto x = parse_comma();
            if (!x) { if (err.empty()) err = "invalid expression; empty parentheses are not allowed."; return nullptr; }
            if (pos >= tok.size() || tok[pos] != ")") { err = "invalid expression; I was expecting to find a ')' somewhere but did not see one."; return nullptr; }
            pos++;
            return x;
        }
        return parse_primary();
    }

    bool numarg(FNode& n, const std::string& a) {
        std::string v = a;
        n.cmp = '=';
        if (!v.empty() && (v[0] == '+' || v[0] == '-')) { n.cmp = v[0]; v = v.substr(1); }
        if (v.empty() || !isdigit((unsigned char)v[0])) return false;
        n.num = atoll(v.c_str());
        return true;
    }

    std::unique_ptr<FNode> parse_primary() {
        const std::string op = tok[pos++];
        auto need = [&](std::string& v) -> bool {
            if (pos >= tok.size()) { err = "missing argument to '" + op + "'"; return false; }
            v = tok[pos++];
            return true;
        };
        std::string v;
        // Options: always true.
        if (op == "-maxdepth" || op == "-mindepth") {
            if (!need(v)) return nullptr;
            if (v.empty() || !isdigit((unsigned char)v[0])) { err = "Expected a positive decimal integer argument to " + op + ", but got '" + v + "'"; return nullptr; }
            (op == "-maxdepth" ? maxdepth : mindepth) = atoi(v.c_str());
            return prim("-true");
        }
        if (op == "-depth" || op == "-d") { depth_first = true; return prim("-true"); }
        if (op == "-xdev" || op == "-mount" || op == "-follow" || op == "-noleaf" || op == "-ignore_readdir_race" || op == "-noignore_readdir_race" ||
            op == "-daystart" || op == "-nowarn" || op == "-warn")
            return prim("-true");
        if (op == "-regextype") {
            if (!need(v)) return nullptr;
            static const char* const kTypes[] = {"findutils-default", "ed", "emacs", "gnu-awk", "grep", "posix-awk", "awk",
                                                 "posix-basic", "posix-egrep", "egrep", "posix-extended", "posix-minimal-basic", "sed"};
            bool known = false;
            std::string all;
            for (const char* t : kTypes) {
                known = known || v == t;
                all += std::string(all.empty() ? "" : ", ") + "'" + t + "'";
            }
            if (!known) { err = "Unknown regular expression type '" + v + "'; valid types are " + all + "."; return nullptr; }
            regextype = v;
            return prim("-true");
        }
        auto n = prim(op);
        if (op == "-name" || op == "-iname" || op == "-path" || op == "-ipath" || op == "-wholename" || op == "-iwholename" || op == "-lname" ||
            op == "-ilname" || op == "-type" || op == "-xtype" || op == "-newer" || op == "-anewer" || op == "-cnewer" || op == "-user" ||
            op == "-group" || op == "-perm" || op == "-samefile" || op == "-fprint" || op == "-fprint0" || op == "-fls" || op == "-printf" ||
            op == "-context") {
            if (!need(v)) return nullptr;
            n->args.push_back(v);
            if (op == "-type" || op == "-xtype") {
                for (auto& t : split(v, ',', false))
                    if (t.size() != 1 || !strchr("bcdpflsD", t[0])) { err = "Unknown argument to " + op + ": " + v; return nullptr; }
            }
            if (op == "-newer" || op == "-anewer" || op == "-cnewer") {
                vfs::Stat st = vfs::stat(c.path(v));
                if (!st.exists) { err = "'" + v + "': No such file or directory"; return nullptr; }
                n->num = st.mtime;
            }
            return n;
        }
        if (op == "-fprintf") {
            if (!need(v)) return nullptr;
            n->args.push_back(v);
            if (!need(v)) return nullptr;
            n->args.push_back(v);
            return n;
        }
        if (op == "-regex" || op == "-iregex") {
            if (!need(v)) return nullptr;
            n->args.push_back(v);
            // GNU find's types: emacs (the default) is read as ERE with \( \) \|
            // for groups; the sed and ed family as BRE; the rest as ERE.
            const std::string& t = regextype;
            bool basic = t == "ed" || t == "sed" || t == "grep" || t == "posix-basic" || t == "posix-minimal-basic";
            bool emacs = t == "emacs" || t == "findutils-default";
            int fl = (basic ? 0 : Regex::kExtended) | (op == "-iregex" ? Regex::kIcase : 0) | (t == "grep" ? Regex::kGrep : 0);
            std::string rerr;
            if (!n->re.compile(emacs ? emacs_to_ere(v) : v, fl, rerr)) {
                err = "failed to compile regular expression '" + v + "': " + rerr;
                return nullptr;
            }
            return n;
        }
        if (starts_with(op, "-newer") && op.size() == 8) {
            // -newerXY: X is a, c or m (here all the same time); Y is a, c, m (a file) or t (a date).
            if (!need(v)) return nullptr;
            int64_t t;
            if (op[7] == 't') {
                if (!parse_date(v, now, false, t)) { err = "I cannot figure out how to interpret '" + v + "' as a date or time"; return nullptr; }
            } else {
                vfs::Stat st = vfs::stat(c.path(v));
                if (!st.exists) { err = "'" + v + "': No such file or directory"; return nullptr; }
                t = st.mtime;
            }
            n->op = "-newer";
            n->num = t;
            return n;
        }
        if (op == "-size" || op == "-mtime" || op == "-mmin" || op == "-atime" || op == "-amin" || op == "-ctime" || op == "-cmin" ||
            op == "-links" || op == "-inum" || op == "-uid" || op == "-gid" || op == "-used") {
            if (!need(v)) return nullptr;
            n->args.push_back(v);
            std::string num = v;
            if (op == "-size" && !num.empty() && strchr("bcwkMG", num.back())) num.pop_back();
            if (!numarg(*n, num)) { err = "invalid argument '" + v + "' to '" + op + "'"; return nullptr; }
            return n;
        }
        if (op == "-exec" || op == "-execdir" || op == "-ok" || op == "-okdir") {
            while (pos < tok.size() && tok[pos] != ";" && !(tok[pos] == "+" && !n->args.empty() && n->args.back() == "{}")) n->args.push_back(tok[pos++]);
            if (pos >= tok.size()) { err = "missing argument to '" + op + "'"; return nullptr; }
            n->plus = tok[pos] == "+";
            pos++;
            if (n->args.empty()) { err = "invalid argument to '" + op + "'"; return nullptr; }
            if (op == "-ok" || op == "-okdir") { err = op + " asks before each command and nobody can answer here; use -exec"; return nullptr; }
            return n;
        }
        static const char* plain[] = {"-print", "-print0", "-ls", "-delete", "-prune", "-quit", "-true", "-false", "-empty", "-readable",
                                      "-writable", "-executable", "-nouser", "-nogroup"};
        for (auto* p : plain) if (op == p) return n;
        if (!op.empty() && op[0] == '-') err = "unknown predicate `" + op + "'";
        else err = "paths must precede expression: `" + op + "'";
        return nullptr;
    }

    static std::string escapes(const std::string& f) {
        std::string o;
        for (size_t i = 0; i < f.size(); i++) {
            if (f[i] == '\\' && i + 1 < f.size()) {
                char n = f[++i];
                switch (n) {
                    case 'n': o += '\n'; break;
                    case 't': o += '\t'; break;
                    case '0': o += '\0'; break;
                    case '\\': o += '\\'; break;
                    case 'a': o += '\a'; break;
                    case 'r': o += '\r'; break;
                    case 'c': return o;
                    default: o += '\\'; o += n;
                }
            } else {
                o += f[i];
            }
        }
        return o;
    }

    std::string printf_item(const std::string& fmt, const FindItem& it) {
        std::string f = escapes(fmt), o;
        for (size_t i = 0; i < f.size(); i++) {
            if (f[i] != '%' || i + 1 >= f.size()) { o += f[i]; continue; }
            size_t j = i + 1;
            std::string spec = "%";
            while (j < f.size() && strchr("-+ #0", f[j])) spec += f[j++];
            while (j < f.size() && (isdigit((unsigned char)f[j]) || f[j] == '.')) spec += f[j++];
            if (j >= f.size()) break;
            char d = f[j];
            i = j;
            std::string s;
            if (d == 'T' || d == 'A' || d == 'C') {
                if (i + 1 >= f.size()) break;
                char k = f[++i];
                if (k == '@') s = std::to_string(it.e.mtime) + ".0000000000";
                else if (k == '+') s = format_date("%Y-%m-%d+%H:%M:%S.0000000000", it.e.mtime, 0, false);
                else s = format_date(std::string("%") + k, it.e.mtime, 0, false);
            } else {
                switch (d) {
                    case 'p': s = it.label; break;
                    case 'f': s = it.depth == 0 ? it.label : it.e.name; break;
                    case 'h': { size_t sl = it.label.rfind('/'); s = sl == std::string::npos ? "." : sl == 0 ? "/" : it.label.substr(0, sl); break; }
                    case 'P': s = it.depth == 0 ? "" : it.label.substr(it.root.size() + (it.root.back() == '/' ? 0 : 1)); break;
                    case 'H': s = it.root; break;
                    case 's': s = std::to_string(it.e.is_dir ? 4096 : it.e.size); break;
                    case 'k': s = std::to_string(blocks_1k(it.e.size, it.e.is_dir)); break;
                    case 'b': s = std::to_string(blocks_1k(it.e.size, it.e.is_dir) * 2); break;
                    case 'd': s = std::to_string(it.depth); break;
                    case 'm': s = it.e.is_dir ? "755" : "644"; break;
                    case 'M': s = perm_string(it.e.is_dir); break;
                    case 'y': case 'Y': s = it.e.is_dir ? "d" : "f"; break;
                    case 'u': case 'g': s = kUser; break;
                    case 'U': case 'G': s = std::to_string(kUid); break;
                    case 'n': s = it.e.is_dir ? "2" : "1"; break;
                    case 'i': s = std::to_string(fake_inode(it.vpath)); break;
                    case 't': case 'a': case 'c': s = format_date("%a %b %e %H:%M:%S.0000000000 %Y", it.e.mtime, 0, false); break;
                    case 'l': s = ""; break;
                    case 'F': s = "vfat"; break;
                    case '%': s = "%"; break;
                    default: s = std::string("%") + d;
                }
            }
            char buf[1024];
            snprintf(buf, sizeof buf, (spec + "s").c_str(), s.c_str());
            o += buf;
        }
        return o;
    }

    std::string ls_line(const FindItem& it) {
        char buf[1024];
        snprintf(buf, sizeof buf, "%9llu %6llu %s %3d %-8s %-8s %8llu %s %s\n", (unsigned long long)fake_inode(it.vpath),
                 (unsigned long long)blocks_1k(it.e.size, it.e.is_dir), perm_string(it.e.is_dir).c_str(), it.e.is_dir ? 2 : 1, kUser, kUser,
                 (unsigned long long)(it.e.is_dir ? 4096 : it.e.size), ls_time(it.e.mtime, now).c_str(), it.label.c_str());
        return buf;
    }

    std::vector<std::string> exec_argv(const FNode& n, const std::string& path) {
        std::vector<std::string> argv;
        for (auto& a : n.args) argv.push_back(replace_all(a, "{}", path));
        return argv;
    }
    int run_cmd(const std::vector<std::string>& argv, const std::string& dir) {
        std::string saved = c.sh->cwd;
        if (!dir.empty()) c.sh->cwd = dir;
        int st = c.sh->run_argv(argv, nullptr, false, live_out(c));
        c.sh->cwd = saved;
        return st;
    }
    void flush_batch(FNode& n) {
        if (n.batch.empty()) return;
        std::vector<std::string> argv(n.args.begin(), n.args.end() - 1);   // without the final {}
        argv.insert(argv.end(), n.batch.begin(), n.batch.end());
        if (run_cmd(argv, n.batch_dir) != 0) status = 1;
        n.batch.clear();
    }
    void flush_all(FNode* n) {
        if (!n) return;
        if (n->kind == FNode::Prim && (n->op == "-exec" || n->op == "-execdir") && n->plus) flush_batch(*n);
        flush_all(n->l.get());
        flush_all(n->r.get());
    }

    bool cmp_num(const FNode& n, int64_t v) const { return n.cmp == '+' ? v > n.num : n.cmp == '-' ? v < n.num : v == n.num; }

    bool eval(FNode* n, FindItem& it) {
        switch (n->kind) {
            case FNode::And: return eval(n->l.get(), it) && !quit && eval(n->r.get(), it);
            case FNode::Or: return eval(n->l.get(), it) || (!quit && eval(n->r.get(), it));
            case FNode::Not: return !eval(n->l.get(), it);
            case FNode::Comma: eval(n->l.get(), it); return eval(n->r.get(), it);
            case FNode::Prim: break;
        }
        const std::string& op = n->op;
        const std::string a = n->args.empty() ? "" : n->args[0];
        const std::string& name = it.depth == 0 ? vfs::basename(it.label.size() > 1 && it.label.back() == '/' ? it.label.substr(0, it.label.size() - 1) : it.label) : it.e.name;
        if (op == "-true") return true;
        if (op == "-false") return false;
        if (op == "-name") return fnmatch(a.c_str(), name.empty() ? it.label.c_str() : name.c_str(), 0) == 0;
        if (op == "-iname") return fnmatch(to_lower(a).c_str(), to_lower(name.empty() ? it.label : name).c_str(), 0) == 0;
        if (op == "-path" || op == "-wholename") return fnmatch(a.c_str(), it.label.c_str(), 0) == 0;
        if (op == "-ipath" || op == "-iwholename") return fnmatch(to_lower(a).c_str(), to_lower(it.label).c_str(), 0) == 0;
        if (op == "-regex" || op == "-iregex") return n->re.match_at(it.label.data(), it.label.size(), 0) == (long)it.label.size();
        if (op == "-lname" || op == "-ilname") return false;
        if (op == "-type" || op == "-xtype") {
            for (auto& t : split(a, ',', false)) if ((t == "d" && it.e.is_dir) || (t == "f" && !it.e.is_dir)) return true;
            return false;
        }
        if (op == "-size") {
            char unit = n->args[0].back();
            uint64_t u = unit == 'c' ? 1 : unit == 'w' ? 2 : unit == 'k' ? 1024 : unit == 'M' ? 1u << 20 : unit == 'G' ? 1u << 30 : 512;
            uint64_t sz = it.e.is_dir ? 4096 : it.e.size;
            return cmp_num(*n, (int64_t)((sz + u - 1) / u));
        }
        if (op == "-mtime" || op == "-atime" || op == "-ctime") return cmp_num(*n, (now - it.e.mtime) / 86400);
        if (op == "-mmin" || op == "-amin" || op == "-cmin") return cmp_num(*n, (now - it.e.mtime + 59) / 60);
        if (op == "-used") return cmp_num(*n, 0);
        if (op == "-newer" || op == "-anewer" || op == "-cnewer") return it.e.mtime > n->num;
        if (op == "-empty") {
            if (it.e.is_dir) { std::vector<vfs::Entry> es; vfs::list_dir(it.vpath, es); return es.empty(); }
            return it.e.size == 0;
        }
        if (op == "-readable" || op == "-writable") return op == "-readable" || vfs::writable(it.vpath);
        if (op == "-executable") return it.e.is_dir;
        if (op == "-nouser" || op == "-nogroup") return false;
        if (op == "-user" || op == "-group") return a == kUser || a == std::to_string(kUid);
        if (op == "-uid" || op == "-gid") return cmp_num(*n, kUid);
        if (op == "-links") return cmp_num(*n, it.e.is_dir ? 2 : 1);
        if (op == "-inum") return cmp_num(*n, (int64_t)fake_inode(it.vpath));
        if (op == "-samefile") return c.path(a) == it.vpath;
        if (op == "-context") return true;
        if (op == "-perm") {
            unsigned mode = it.e.is_dir ? 0755 : 0644;
            std::string m = a;
            char kind = 0;
            if (!m.empty() && (m[0] == '-' || m[0] == '/')) { kind = m[0]; m = m.substr(1); }
            if (m.empty() || !isdigit((unsigned char)m[0])) return false;
            unsigned want = (unsigned)strtoul(m.c_str(), nullptr, 8);
            if (kind == '-') return (mode & want) == want;
            if (kind == '/') return want == 0 || (mode & want) != 0;
            return mode == want;
        }
        // Actions.
        if (op == "-print") { c.out += it.label + "\n"; return true; }
        if (op == "-print0") { c.out += it.label; c.out += '\0'; return true; }
        if (op == "-printf") { c.out += printf_item(a, it); return true; }
        if (op == "-fprint") { files_out[a] += it.label + "\n"; return true; }
        if (op == "-fprint0") { files_out[a] += it.label + std::string(1, '\0'); return true; }
        if (op == "-fprintf") { files_out[a] += printf_item(n->args[1], it); return true; }
        if (op == "-ls") { c.out += ls_line(it); return true; }
        if (op == "-fls") { files_out[a] += ls_line(it); return true; }
        if (op == "-prune") { prune = true; return true; }
        if (op == "-quit") { quit = true; return true; }
        if (op == "-delete") {
            if (it.label == "." || (it.depth == 0 && it.vpath == "/")) return true;
            c.before_write(it.vpath);
            std::string e;
            bool ok;
            if (it.e.is_dir) {
                std::vector<vfs::Entry> es;
                vfs::list_dir(it.vpath, es);
                if (!es.empty()) { c.err += "find: cannot delete '" + it.label + "': Directory not empty\n"; status = 1; return false; }
                ok = vfs::remove_tree(it.vpath, &e);
            } else {
                ok = vfs::remove_file(it.vpath, &e);
            }
            if (!ok) { c.err += "find: cannot delete '" + it.label + "': " + e + "\n"; status = 1; return false; }
            return true;
        }
        if (op == "-exec" || op == "-execdir") {
            bool dir = op == "-execdir";
            std::string arg = dir ? "./" + it.e.name : it.label;
            if (dir && it.depth == 0) arg = it.label;
            std::string wd = dir ? vfs::dirname(it.vpath) : "";
            if (n->plus) {
                if (dir && n->batch_dir != wd) { flush_batch(*n); n->batch_dir = wd; }
                n->batch.push_back(arg);
                if (n->batch.size() >= 4096) flush_batch(*n);
                return true;
            }
            return run_cmd(exec_argv(*n, arg), wd) == 0;
        }
        return false;
    }

    void visit(FNode* root, FindItem& it) {
        if (quit || !c.alive()) return;
        bool descend = it.e.is_dir && (maxdepth < 0 || it.depth < maxdepth);
        prune = false;
        if (!depth_first && it.depth >= mindepth) eval(root, it);
        if (prune) descend = false;
        if (descend && !quit) {
            std::vector<vfs::Entry> es;
            std::string e;
            if (!vfs::list_dir(it.vpath, es, &e)) {
                c.err += "find: '" + it.label + "': " + e + "\n";
                status = 1;
            } else {
                for (auto& en : es) {
                    if (quit || !c.alive() || c.out.size() > (64u << 20)) break;
                    FindItem ch;
                    ch.label = it.label.back() == '/' ? it.label + en.name : it.label + "/" + en.name;
                    ch.vpath = vfs::join(it.vpath, en.name);
                    ch.root = it.root;
                    ch.e = en;
                    ch.depth = it.depth + 1;
                    visit(root, ch);
                }
            }
        }
        if (depth_first && it.depth >= mindepth && !quit) eval(root, it);
    }
};

int c_find(Cmd& c) {
    Finder f(c);
    std::vector<std::string> roots;
    size_t i = 1;
    while (i < c.args.size() && (c.args[i] == "-L" || c.args[i] == "-H" || c.args[i] == "-P")) i++;
    while (i < c.args.size()) {
        const std::string& a = c.args[i];
        if (!a.empty() && (a[0] == '-' || a == "(" || a == "!" || a == ")" || a == ",") && a != "-") break;
        roots.push_back(a);
        i++;
    }
    if (roots.empty()) roots.push_back(".");
    f.tok.assign(c.args.begin() + (long)i, c.args.end());
    std::unique_ptr<FNode> expr;
    if (!f.tok.empty()) {
        expr = f.parse_comma();
        if (!expr || f.pos < f.tok.size()) {
            if (f.err.empty()) f.err = f.pos < f.tok.size() ? (f.tok[f.pos] == ")" ? "invalid expression; you have too many ')'" : "paths must precede expression: `" + f.tok[f.pos] + "'") : "invalid expression";
            return c.fail(f.err);
        }
    }
    bool deletes = false;
    std::function<void(FNode*)> scan = [&](FNode* n) {
        if (!n) return;
        if (n->kind == FNode::Prim && n->op == "-delete") deletes = true;
        scan(n->l.get());
        scan(n->r.get());
    };
    scan(expr.get());
    if (deletes) f.depth_first = true;
    if (!expr) expr = f.prim("-print");
    else if (!f.has_action(expr.get())) expr = f.join2(FNode::And, std::move(expr), f.prim("-print"));
    for (auto& r : roots) {
        if (f.quit) break;
        std::string rp = c.path(r);
        vfs::Stat st = vfs::stat(rp);
        if (!st.exists) { c.err += "find: '" + r + "': No such file or directory\n"; f.status = 1; continue; }
        FindItem it;
        it.label = r;
        it.vpath = rp;
        it.root = r;
        it.e.name = vfs::basename(rp);
        it.e.is_dir = st.is_dir;
        it.e.size = st.size;
        it.e.mtime = st.mtime;
        f.visit(expr.get(), it);
    }
    f.flush_all(expr.get());
    for (auto& kv : f.files_out) c.write_file(c.path(kv.first), kv.second, false);
    return f.status;
}

// ─── xargs ───────────────────────────────────────────────────────────────────

int c_xargs(Cmd& c) {
    size_t i = 1;
    bool null_sep = false, no_empty = false, trace = false, has_delim = false;
    char delim = '\n';
    std::string repl, eof_str, arg_file;
    long max_args = 0, max_lines = 0;
    size_t max_chars = 128 * 1024;
    auto take = [&](const std::string& a, const char* sh, const char* lg, std::string& v) -> bool {
        std::string s(sh);
        if (a == s && i + 1 < c.args.size()) { v = c.args[++i]; return true; }
        if (s.size() == 2 && starts_with(a, s) && a.size() > 2) { v = a.substr(2); return true; }
        if (lg) {
            std::string l = std::string("--") + lg;
            if (a == l && i + 1 < c.args.size()) { v = c.args[++i]; return true; }
            if (starts_with(a, l + "=")) { v = a.substr(l.size() + 1); return true; }
        }
        return false;
    };
    for (; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (a.size() < 2 || a[0] != '-') break;
        if (a == "--") { i++; break; }
        std::string v;
        if (take(a, "-I", "replace", v)) { repl = v; max_lines = 1; continue; }
        if (a == "-i" || starts_with(a, "-i")) { repl = a.size() > 2 ? a.substr(2) : "{}"; max_lines = 1; continue; }
        if (take(a, "-n", "max-args", v)) { max_args = atol(v.c_str()); continue; }
        if (take(a, "-L", "max-lines", v)) { max_lines = atol(v.c_str()); continue; }
        if (a == "-l" || starts_with(a, "-l")) { max_lines = a.size() > 2 ? atol(a.c_str() + 2) : 1; continue; }
        if (take(a, "-d", "delimiter", v)) {
            std::string d = unescape(v);
            if (v == "\\n") d = "\n";
            delim = d.empty() ? '\0' : d[0];
            has_delim = true;
            continue;
        }
        if (take(a, "-E", "eof", v)) { eof_str = v; continue; }
        if (take(a, "-a", "arg-file", v)) { arg_file = v; continue; }
        if (take(a, "-s", "max-chars", v)) { max_chars = (size_t)std::max(1L, atol(v.c_str())); continue; }
        if (take(a, "-P", "max-procs", v)) continue;   // one at a time here
        if (a == "-0" || a == "--null") { null_sep = true; continue; }
        if (a == "-r" || a == "--no-run-if-empty") { no_empty = true; continue; }
        if (a == "-t" || a == "--verbose") { trace = true; continue; }
        if (a == "-x" || a == "--exit" || a == "--open-tty" || a == "-o") continue;
        if (a == "-p" || a == "--interactive") return c.fail("-p asks before each command and nobody can answer here");
        // Combined flags such as -0r or -rt.
        bool ok = true;
        for (size_t k = 1; k < a.size(); k++) {
            if (a[k] == '0') null_sep = true;
            else if (a[k] == 'r') no_empty = true;
            else if (a[k] == 't') trace = true;
            else if (a[k] == 'x') {}
            else ok = false;
        }
        if (!ok) return c.fail("invalid option -- '" + a.substr(1) + "'", 1);
    }
    std::vector<std::string> base(c.args.begin() + (long)i, c.args.end());
    if (base.empty()) base.push_back("echo");
    std::string input;
    if (!arg_file.empty()) { if (!c.read_input(arg_file, input)) return 1; }
    else input = *c.in;
    // Items, and the line each one ended (for -L).
    std::vector<std::string> items;
    std::vector<size_t> line_of;
    if (null_sep || has_delim) {
        char sep = null_sep ? '\0' : delim;
        split_records(input, sep, items);
        if (!null_sep && delim == '\n') {}
        line_of.resize(items.size());
        for (size_t k = 0; k < items.size(); k++) line_of[k] = k;
    } else {
        std::string cur;
        bool have = false;
        char q = 0;
        size_t line = 0;
        bool line_mode = !repl.empty();
        for (size_t k = 0; k < input.size(); k++) {
            char ch = input[k];
            if (q) {
                if (ch == q) q = 0;
                else if (ch == '\n') return c.fail(std::string("unmatched ") + (q == '\'' ? "single" : "double") + " quote; by default quotes are special to xargs unless you use the -0 option");
                else cur += ch;
                continue;
            }
            if (ch == '\\' && k + 1 < input.size()) { cur += input[++k]; have = true; continue; }
            if (ch == '\'' || ch == '"') { q = ch; have = true; continue; }
            bool blank = ch == ' ' || ch == '\t';
            if (ch == '\n' || (blank && !line_mode)) {
                if (blank && line_mode) { if (have) cur += ch; continue; }
                if (have) {
                    if (!eof_str.empty() && cur == eof_str) { have = false; cur.clear(); goto done; }
                    items.push_back(line_mode ? trim(cur) : cur);
                    line_of.push_back(line);
                    cur.clear();
                    have = false;
                }
                // -L: a line ending in a blank continues on the next.
                if (ch == '\n') { bool cont = k > 0 && (input[k - 1] == ' ' || input[k - 1] == '\t'); if (!cont) line++; }
                continue;
            }
            if (blank && line_mode && !have) continue;
            cur += ch;
            have = true;
        }
        if (q) return c.fail(std::string("unmatched ") + (q == '\'' ? "single" : "double") + " quote; by default quotes are special to xargs unless you use the -0 option");
        if (have && !(!eof_str.empty() && cur == eof_str)) { items.push_back(repl.empty() ? cur : trim(cur)); line_of.push_back(line); }
    done:;
    }
    int status = 0;
    auto run = [&](const std::vector<std::string>& argv) -> int {
        if (trace) {
            std::string t;
            for (size_t k = 0; k < argv.size(); k++) t += (k ? " " : "") + argv[k];
            live_err(c, t + "\n");
        }
        int st = c.sh->run_argv(argv, nullptr, false, live_out(c));
        if (st == 255) { c.err += "xargs: " + argv[0] + ": exited with status 255; aborting\n"; return 124; }
        if (st == 126 || st == 127) return st;
        if (st != 0) status = 123;
        return 0;
    };
    if (!repl.empty()) {
        for (auto& it : items) {
            if (!c.alive()) break;
            std::vector<std::string> argv;
            for (auto& b : base) argv.push_back(replace_all(b, repl, it));
            int r = run(argv);
            if (r) return r;
        }
        return status;
    }
    if (items.empty()) {
        if (no_empty) return 0;
        int r = run(base);
        return r ? r : status;
    }
    size_t k = 0;
    while (k < items.size() && c.alive()) {
        std::vector<std::string> argv = base;
        size_t chars = 0;
        for (auto& b : base) chars += b.size() + 1;
        size_t start = k;
        while (k < items.size()) {
            if (max_args > 0 && (long)(k - start) >= max_args) break;
            if (max_lines > 0 && line_of[k] - line_of[start] >= (size_t)max_lines) break;
            if (chars + items[k].size() + 1 > max_chars) {
                if (k == start) return c.fail("argument line too long");
                break;
            }
            chars += items[k].size() + 1;
            argv.push_back(items[k++]);
        }
        int r = run(argv);
        if (r) return r;
    }
    return status;
}

}  // namespace

void file_builtins(std::map<std::string, Builtin>& m) {
    m["ls"] = c_ls;
    m["dir"] = c_ls;
    m["vdir"] = [](Cmd& c) { c.args.insert(c.args.begin() + 1, "-l"); return c_ls(c); };
    m["stat"] = c_stat;
    m["touch"] = c_touch;
    m["dd"] = c_dd;
    m["mktemp"] = c_mktemp;
    m["find"] = c_find;
    m["xargs"] = c_xargs;
}

void file_help(std::map<std::string, std::string>& h) {
    h["ls"] = "ls [-laAdFhRrStiX1Cmp] [--full-time] [PATH...]   list folders (GNU format)";
    h["stat"] = "stat [-c FMT | --printf FMT] [-f] [-t] PATH...   file details (%n %s %y %Y %F %a ...)";
    h["touch"] = "touch [-c] [-d DATE | -t STAMP | -r FILE] FILE...   create files or set their time";
    h["dd"] = "dd if=F of=F bs=N count=N skip=N seek=N conv=notrunc,sync,ucase status=none   copy blocks";
    h["mktemp"] = "mktemp [-d] [-u] [-p DIR] [-t] [TEMPLATE]   make a unique temporary file or folder";
    h["find"] = "find [PATH...] [EXPR]   -name -iname -path -regex -type -size -mtime -mmin -newer -empty -perm\n"
                "      -maxdepth -mindepth ! -o -a ( ) -prune -print -print0 -printf -ls -delete -exec CMD {} ; -exec CMD {} + -execdir -quit";
    h["xargs"] = "xargs [-0] [-d C] [-I R] [-n N] [-L N] [-r] [-t] [-a FILE] [CMD...]   build commands from input";
}

}  // namespace oc::nxsh
