// nxsh_git_log.cpp — git log, show, diff, blame, grep, shortlog, rev-list,
// reflog, describe and format-patch, with git 2.43's formats: dates, pretty
// formats and placeholders, decorations, and diffs as patches, --stat (git's
// widths and scaling), --name-status, --numstat and summaries.
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <strings.h>
#include <vector>

#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "nxsh_regex.hpp"
#include "util.hpp"
#include "vfs.hpp"

#pragma GCC diagnostic ignored "-Wmissing-field-initializers"

namespace oc::nxsh::git {

namespace {

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

// Civil date of a count of seconds (UTC), and the weekday (0 = Sunday).
void civil(int64_t t, int& y, int& mo, int& d, int& h, int& mi, int& s, int& wday) {
    int64_t days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
    int64_t rem = t - days * 86400;
    h = (int)(rem / 3600);
    mi = (int)(rem % 3600 / 60);
    s = (int)(rem % 60);
    wday = (int)((days % 7 + 11) % 7);   // 1970-01-01 was a Thursday
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t yy = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    d = (int)(doy - (153 * mp + 2) / 5 + 1);
    mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    y = (int)(yy + (mo <= 2 ? 1 : 0));
}

const char* kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

std::string tz_text(int off, bool colon) {
    char b[16];
    int a = off < 0 ? -off : off;
    snprintf(b, sizeof b, colon ? "%c%02d:%02d" : "%c%02d%02d", off < 0 ? '-' : '+', a / 60, a % 60);
    return b;
}

std::string relative(int64_t t) {
    int64_t now = (int64_t)time(nullptr);
    if (now < t) return "in the future";
    int64_t diff = now - t;
    auto q = [](int64_t n, const char* one, const char* many) {
        return std::to_string(n) + " " + (n == 1 ? one : many) + " ago";
    };
    if (diff < 90) return q(diff, "second", "seconds");
    diff = (diff + 30) / 60;
    if (diff < 90) return q(diff, "minute", "minutes");
    diff = (diff + 30) / 60;
    if (diff < 36) return q(diff, "hour", "hours");
    diff = (diff + 12) / 24;
    if (diff < 14) return q(diff, "day", "days");
    if (diff < 70) return q((diff + 3) / 7, "week", "weeks");
    if (diff < 365) return q((diff + 15) / 30, "month", "months");
    if (diff < 1825) {
        int64_t total = (diff * 12 * 2 + 365) / (365 * 2);
        int64_t years = total / 12, months = total % 12;
        if (months)
            return std::to_string(years) + (years == 1 ? " year, " : " years, ") + std::to_string(months) +
                   (months == 1 ? " month ago" : " months ago");
        return q(years, "year", "years");
    }
    return q((diff + 183) / 365, "year", "years");
}

// The subject (first paragraph, lines joined) and the body of a message.
void split_message(const std::string& msg, std::string& subject, std::string& body) {
    std::vector<std::string> lines = split(msg, '\n');
    size_t i = 0;
    while (i < lines.size() && trim(lines[i]).empty()) i++;
    subject.clear();
    for (; i < lines.size() && !trim(lines[i]).empty(); i++) {
        if (!subject.empty()) subject += " ";
        subject += trim_right(lines[i]);
    }
    while (i < lines.size() && trim(lines[i]).empty()) i++;
    body.clear();
    size_t end = lines.size();
    while (end > i && trim(lines[end - 1]).empty()) end--;
    for (; i < end; i++) body += lines[i] + "\n";
}

std::string pprint_rename(const std::string& a, const std::string& b) {
    size_t la = a.size(), lb = b.size();
    size_t pfx = 0;
    for (size_t i = 0; i < la && i < lb && a[i] == b[i]; i++)
        if (a[i] == '/') pfx = i + 1;
    // Common suffix, starting from a slash.
    size_t sfx = 0;
    long ia = (long)la - 1, ib = (long)lb - 1;
    long adj = pfx ? 1 : 0;
    while (ia >= (long)pfx - adj && ib >= (long)pfx - adj && a[ia] == b[ib]) {
        if (a[ia] == '/') sfx = la - ia;
        ia--;
        ib--;
    }
    long amid = (long)la - (long)pfx - (long)sfx, bmid = (long)lb - (long)pfx - (long)sfx;
    if (amid < 0) amid = 0;
    if (bmid < 0) bmid = 0;
    std::string out;
    if (pfx + sfx) out += a.substr(0, pfx) + "{";
    out += a.substr(pfx, amid) + " => " + b.substr(pfx, bmid);
    if (pfx + sfx) out += "}" + a.substr(la - sfx);
    return out;
}

size_t utf8_width(const std::string& s) {
    size_t n = 0;
    for (unsigned char ch : s)
        if ((ch & 0xc0) != 0x80) n++;
    return n;
}

}   // namespace

// ── dates ──

std::string Git::date(const git_time& t, const std::string& mode_in) const {
    std::string mode = mode_in;
    bool local = false;
    if (mode.size() > 6 && mode.compare(mode.size() - 6, 6, "-local") == 0) {
        local = true;
        mode = mode.substr(0, mode.size() - 6);
    }
    int off = t.offset;
    if (local || mode == "local") {
        struct tm tmv;
        int lo = 0;
        broken_down((int64_t)t.time, false, tmv, lo);
        off = lo / 60;
    }
    int y, mo, d, h, mi, s, wd;
    civil((int64_t)t.time + (int64_t)off * 60, y, mo, d, h, mi, s, wd);
    char b[128];
    if (mode == "relative") return relative((int64_t)t.time);
    if (mode == "raw") return std::to_string((long long)t.time) + " " + tz_text(t.offset, false);
    if (mode == "unix") return std::to_string((long long)t.time);
    if (mode == "short") {
        snprintf(b, sizeof b, "%04d-%02d-%02d", y, mo, d);
        return b;
    }
    if (mode == "iso" || mode == "iso8601") {
        snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d:%02d %s", y, mo, d, h, mi, s, tz_text(off, false).c_str());
        return b;
    }
    if (mode == "iso-strict" || mode == "iso8601-strict") {
        if (off == 0)
            snprintf(b, sizeof b, "%04d-%02d-%02dT%02d:%02d:%02dZ", y, mo, d, h, mi, s);
        else
            snprintf(b, sizeof b, "%04d-%02d-%02dT%02d:%02d:%02d%s", y, mo, d, h, mi, s, tz_text(off, true).c_str());
        return b;
    }
    if (mode == "rfc" || mode == "rfc2822") {
        snprintf(b, sizeof b, "%s, %d %s %04d %02d:%02d:%02d %s", kDays[wd], d, kMonths[mo - 1], y, h, mi, s,
                 tz_text(off, false).c_str());
        return b;
    }
    if (starts(mode, "format:")) {
        std::string f = mode.substr(7), z = tz_text(off, false), out;
        // %z and %Z are the commit's zone; the rest as strftime on its clock.
        for (size_t i = 0; i < f.size(); i++) {
            if (f[i] == '%' && i + 1 < f.size() && (f[i + 1] == 'z' || f[i + 1] == 'Z')) {
                out += f[i + 1] == 'z' ? z : "";
                i++;
            } else if (f[i] == '%' && i + 1 < f.size() && f[i + 1] == '%') {
                out += "%%";
                i++;
            } else {
                out += f[i];
            }
        }
        return format_date(out, (int64_t)t.time + (int64_t)off * 60, 0, true);
    }
    if (mode == "local") {
        snprintf(b, sizeof b, "%s %s %d %02d:%02d:%02d %04d", kDays[wd], kMonths[mo - 1], d, h, mi, s, y);
        return b;
    }
    if (mode == "human") {
        int64_t now = (int64_t)time(nullptr);
        if (now - (int64_t)t.time < 12 * 3600 && now >= (int64_t)t.time) return relative((int64_t)t.time);
    }
    snprintf(b, sizeof b, "%s %s %d %02d:%02d:%02d %04d %s", kDays[wd], kMonths[mo - 1], d, h, mi, s, y,
             tz_text(off, false).c_str());
    return b;
}

// ── diffs ──

void Git::diff_options(git_diff_options& o, const LogOpts& lo) const {
    o.context_lines = (uint32_t)lo.context;
    o.interhunk_lines = 0;
    o.flags |= lo.ws;
    if (lo.binary) o.flags |= GIT_DIFF_SHOW_BINARY;
    o.id_abbrev = lo.full_index ? 40 : 7;
    o.old_prefix = lo.src_prefix.c_str();
    o.new_prefix = lo.dst_prefix.c_str();
    // git diff leaves untracked files in submodules out, unless told otherwise.
    static const git_submodule_ignore_t levels[] = {GIT_SUBMODULE_IGNORE_NONE, GIT_SUBMODULE_IGNORE_UNTRACKED,
                                                    GIT_SUBMODULE_IGNORE_DIRTY, GIT_SUBMODULE_IGNORE_ALL};
    o.ignore_submodules = lo.ignore_sub >= 0 && lo.ignore_sub <= 3 ? levels[lo.ignore_sub] : GIT_SUBMODULE_IGNORE_UNTRACKED;
}

// A submodule whose commit stayed the same (only its files changed).
static bool same_commit_gitlink(const git_diff_delta* dl) {
    return ((dl->old_file.mode & 0170000) == 0160000 || (dl->new_file.mode & 0170000) == 0160000) &&
           git_oid_equal(&dl->old_file.id, &dl->new_file.id);
}

git_diff* Git::diff_trees(git_tree* a, git_tree* b, const LogOpts& lo, bool renames) {
    git_diff_options o = GIT_DIFF_OPTIONS_INIT;
    diff_options(o, lo);
    Specs sp;
    sp.v = lo.paths;
    if (!sp.empty()) o.pathspec = sp.arr();
    git_diff* d = nullptr;
    if (git_diff_tree_to_tree(&d, repo, a, b, &o) < 0) return nullptr;
    if (renames && lo.find_renames) {
        git_diff_find_options fo = GIT_DIFF_FIND_OPTIONS_INIT;
        fo.flags = GIT_DIFF_FIND_RENAMES;
        git_diff_find_similar(d, &fo);
    }
    return d;
}

// Deltas in git's order: by path (the new one for renames).
// The --diff-filter of the diff being printed: uppercase letters keep only
// those changes, lowercase ones leave them out.
static std::string g_diff_filter;

static bool filter_keeps(char st) {
    if (g_diff_filter.empty()) return true;
    bool any_upper = false, in = false;
    for (char f : g_diff_filter) {
        if (f >= 'A' && f <= 'Z') {
            any_upper = true;
            if (f == st) in = true;
        } else if (f >= 'a' && f <= 'z' && f - 'a' + 'A' == st) {
            return false;
        }
    }
    return !any_upper || in;
}

static std::vector<size_t> delta_order(git_diff* d) {
    size_t n = git_diff_num_deltas(d);
    std::vector<size_t> idx;
    for (size_t i = 0; i < n; i++) {
        const git_diff_delta* dl = git_diff_get_delta(d, i);
        if (dl->status != GIT_DELTA_CONFLICTED && filter_keeps(git_diff_status_char(dl->status))) idx.push_back(i);
    }
    std::stable_sort(idx.begin(), idx.end(), [&](size_t x, size_t y) {
        const git_diff_delta* a = git_diff_get_delta(d, x);
        const git_diff_delta* b = git_diff_get_delta(d, y);
        const char* pa = a->new_file.path ? a->new_file.path : a->old_file.path;
        const char* pb = b->new_file.path ? b->new_file.path : b->old_file.path;
        return strcmp(pa, pb) < 0;
    });
    return idx;
}

void Git::stats(git_diff* d, std::vector<FileStat>& out) {
    out.clear();
    for (size_t i : delta_order(d)) {
        const git_diff_delta* dl = git_diff_get_delta(d, i);
        FileStat f;
        f.old_path = dl->old_file.path ? dl->old_file.path : "";
        f.new_path = dl->new_file.path ? dl->new_file.path : f.old_path;
        f.status = git_diff_status_char(dl->status);
        f.old_mode = dl->old_file.mode;
        f.new_mode = dl->new_file.mode;
        f.similarity = dl->similarity;
        G<git_patch> p;
        if (git_patch_from_diff(p.out(), d, i) == 0 && p) {
            const git_diff_delta* pd = git_patch_get_delta(p.get());
            f.binary = pd->flags & GIT_DIFF_FLAG_BINARY;
            size_t ctx = 0, add = 0, del = 0;
            git_patch_line_stats(&ctx, &add, &del, p.get());
            if (same_commit_gitlink(dl)) add = del = 0;
            f.added = add;
            f.deleted = del;
            f.old_size = pd->old_file.size;
            f.new_size = pd->new_file.size;
        }
        if (f.binary) {
            auto blob_size = [&](const git_oid* id, uint64_t& sz) {
                if (git_oid_is_zero(id)) return;
                G<git_blob> b;
                if (git_blob_lookup(b.out(), repo, id) == 0) sz = git_blob_rawsize(b.get());
            };
            blob_size(&dl->old_file.id, f.old_size);
            blob_size(&dl->new_file.id, f.new_size);
            if (dl->status == GIT_DELTA_ADDED) f.old_size = 0;
            if (dl->status == GIT_DELTA_DELETED) f.new_size = 0;
        }
        out.push_back(f);
    }
}

static std::string stat_name(const Git& g, const FileStat& f) {
    if (f.status == 'R' || f.status == 'C') return pprint_rename(f.old_path, f.new_path);
    return g.quote(f.new_path.empty() ? f.old_path : f.new_path);
}

std::string Git::stat_text(const std::vector<FileStat>& fs, int width) const {
    if (fs.empty()) return "";
    size_t max_len = 0, max_change = 0;
    int bin_width = 0;
    bool has_bin = false;
    std::vector<std::string> names;
    for (auto& f : fs) {
        std::string n = stat_name(*this, f);
        names.push_back(n);
        max_len = std::max(max_len, utf8_width(n));
        if (f.status == 'U') {
            bin_width = std::max(bin_width, 8);   // "Unmerged"
            continue;
        }
        if (f.binary) {
            has_bin = true;
            std::string b = "Bin " + std::to_string(f.old_size) + " -> " + std::to_string(f.new_size) + " bytes";
            bin_width = std::max(bin_width, (int)b.size());
            continue;
        }
        max_change = std::max(max_change, f.added + f.deleted);
    }
    int number_width = (int)std::to_string(max_change).size();
    if (has_bin && number_width < 3) number_width = 3;
    if (width < 16 + 6 + number_width) width = 16 + 6 + number_width;
    int graph_width = (int)max_change + 4 > bin_width ? (int)max_change : bin_width - 4;
    int name_width = (int)max_len;
    if (name_width + number_width + 6 + graph_width > width) {
        if (graph_width > width * 3 / 8 - number_width - 6) {
            graph_width = width * 3 / 8 - number_width - 6;
            if (graph_width < 6) graph_width = 6;
        }
        if (name_width > width - number_width - 6 - graph_width)
            name_width = width - number_width - 6 - graph_width;
        else
            graph_width = width - number_width - 6 - name_width;
    }
    auto scale = [&](size_t it) -> size_t {
        if (!it) return 0;
        return 1 + (it * (size_t)(graph_width - 1) / max_change);
    };
    std::string out;
    size_t files = 0, ins = 0, dels = 0;
    for (size_t i = 0; i < fs.size(); i++) {
        const FileStat& f = fs[i];
        std::string name = names[i], pre;
        int len = name_width;
        if ((int)utf8_width(name) > name_width) {
            pre = "...";
            len -= 3;
            if (len < 0) len = 0;
            while ((int)utf8_width(name) > len) {
                size_t k = 1;
                while (k < name.size() && ((unsigned char)name[k] & 0xc0) == 0x80) k++;
                name.erase(0, k);
            }
            size_t sl = name.find('/');
            if (sl != std::string::npos) name = name.substr(sl);
        }
        int pad = len - (int)utf8_width(name);
        if (pad < 0) pad = 0;
        files++;
        if (f.status == 'U') {
            out += " " + pre + name + std::string(pad, ' ') + " | Unmerged\n";
            continue;
        }
        if (f.binary) {
            out += " " + pre + name + std::string(pad, ' ') + " | ";
            char nb[16];
            snprintf(nb, sizeof nb, "%*s", number_width, "Bin");
            out += nb;
            if (f.old_size || f.new_size) {
                if (color)
                    out += " \033[31m" + std::to_string(f.old_size) + "\033[m -> \033[32m" + std::to_string(f.new_size) + "\033[m bytes";
                else
                    out += " " + std::to_string(f.old_size) + " -> " + std::to_string(f.new_size) + " bytes";
            }
            out += "\n";
            continue;
        }
        ins += f.added;
        dels += f.deleted;
        size_t add = f.added, del = f.deleted;
        if ((size_t)graph_width <= max_change) {
            size_t total = scale(add + del);
            if (total < 2 && add && del) total = 2;
            if (add < del) {
                add = scale(add);
                del = total - add;
            } else {
                del = scale(del);
                add = total - del;
            }
        }
        char nb[32];
        snprintf(nb, sizeof nb, "%*zu", number_width, f.added + f.deleted);
        out += " " + pre + name + std::string(pad, ' ') + " | " + nb + (f.added + f.deleted ? " " : "");
        if (color) {
            if (add) out += "\033[32m" + std::string(add, '+') + "\033[m";
            if (del) out += "\033[31m" + std::string(del, '-') + "\033[m";
            out += "\n";
        } else {
            out += std::string(add, '+') + std::string(del, '-') + "\n";
        }
    }
    (void)files;
    return out + shortstat_text(fs);
}

std::string Git::shortstat_text(const std::vector<FileStat>& fs) const {
    size_t files = 0, ins = 0, dels = 0;
    for (auto& f : fs) {
        if (f.status == 'U') continue;
        files++;
        if (f.binary) continue;
        ins += f.added;
        dels += f.deleted;
    }
    if (!files) return " 0 files changed\n";
    std::string s = " " + std::to_string(files) + (files == 1 ? " file changed" : " files changed");
    if (ins || dels == 0) s += ", " + std::to_string(ins) + (ins == 1 ? " insertion(+)" : " insertions(+)");
    if (dels || ins == 0) s += ", " + std::to_string(dels) + (dels == 1 ? " deletion(-)" : " deletions(-)");
    return s + "\n";
}

std::string Git::summary_text(const std::vector<FileStat>& fs) const {
    std::string out;
    char m1[16], m2[16];
    for (auto& f : fs) {
        snprintf(m1, sizeof m1, "%06o", f.old_mode);
        snprintf(m2, sizeof m2, "%06o", f.new_mode);
        if (f.status == 'A') out += std::string(" create mode ") + m2 + " " + quote(f.new_path) + "\n";
        else if (f.status == 'D') out += std::string(" delete mode ") + m1 + " " + quote(f.old_path) + "\n";
        else if (f.status == 'R' || f.status == 'C') {
            out += std::string(f.status == 'R' ? " rename " : " copy ") + pprint_rename(f.old_path, f.new_path) + " (" +
                   std::to_string(f.similarity) + "%)\n";
            if (f.old_mode != f.new_mode) out += std::string(" mode change ") + m1 + " => " + m2 + " " + quote(f.new_path) + "\n";
        } else if (f.old_mode != f.new_mode && f.old_mode && f.new_mode)
            out += std::string(" mode change ") + m1 + " => " + m2 + " " + quote(f.new_path) + "\n";
    }
    return out;
}

std::string Git::name_status_text(const std::vector<FileStat>& fs, bool status) const {
    std::string out;
    for (auto& f : fs) {
        if (!status) {
            out += quote(f.new_path.empty() ? f.old_path : f.new_path) + "\n";
            continue;
        }
        if (f.status == 'R' || f.status == 'C') {
            char sim[8];
            snprintf(sim, sizeof sim, "%03d", f.similarity);
            out += std::string(1, f.status) + sim + "\t" + quote(f.old_path) + "\t" + quote(f.new_path) + "\n";
        } else {
            out += std::string(1, f.status) + "\t" + quote(f.status == 'D' ? f.old_path : f.new_path) + "\n";
        }
    }
    return out;
}

std::string Git::numstat_text(const std::vector<FileStat>& fs) const {
    std::string out;
    for (auto& f : fs) {
        std::string n = (f.status == 'R' || f.status == 'C') ? pprint_rename(f.old_path, f.new_path) : quote(f.new_path);
        if (f.status == 'U') out += "0\t0\t" + n + "\n";
        else if (f.binary) out += "-\t-\t" + n + "\n";
        else out += std::to_string(f.added) + "\t" + std::to_string(f.deleted) + "\t" + n + "\n";
    }
    return out;
}

std::string Git::raw_text(git_diff* d, int ab, const std::vector<UnmergedPath>* um) const {
    std::string out;
    size_t ui = 0;
    auto unmerged_upto = [&](const char* path) {
        for (; um && ui < um->size() && (!path || (*um)[ui].path <= path); ui++) {
            const UnmergedPath& u = (*um)[ui];
            char m[64];
            snprintf(m, sizeof m, ":%06o %06o ", u.old_mode, u.new_mode);
            std::string o = git_oid_is_zero(&u.old_id) ? std::string(ab, '0') : abbrev(&u.old_id, ab);
            std::string nn = git_oid_is_zero(&u.new_id) ? std::string(ab, '0') : abbrev(&u.new_id, ab);
            out += m + o + " " + nn + " U\t" + quote(u.path) + "\n";
        }
    };
    for (size_t i : delta_order(d)) {
        const git_diff_delta* dl = git_diff_get_delta(d, i);
        unmerged_upto(dl->new_file.path ? dl->new_file.path : dl->old_file.path);
        char m[64];
        snprintf(m, sizeof m, ":%06o %06o ", dl->old_file.mode, dl->new_file.mode);
        out += m;
        git_oid nid = dl->new_file.id;
        if (raw_worktree == 1) memset(&nid, 0, sizeof nid);
        else if (raw_worktree == 2) {
            const git_index_entry* ie = raw_index && dl->new_file.path ? git_index_get_bypath(raw_index, dl->new_file.path, 0) : nullptr;
            if (!ie || !git_oid_equal(&ie->id, &nid)) memset(&nid, 0, sizeof nid);
        }
        std::string o = hex(&dl->old_file.id), n = hex(&nid);
        if (ab < 40) {
            o = git_oid_is_zero(&dl->old_file.id) ? std::string(ab, '0') : abbrev(&dl->old_file.id, ab);
            n = git_oid_is_zero(&nid) ? std::string(ab, '0') : abbrev(&nid, ab);
        }
        char st = git_diff_status_char(dl->status);
        out += o + " " + n + " " + st;
        if (st == 'R' || st == 'C') {
            char sim[8];
            snprintf(sim, sizeof sim, "%03d", dl->similarity);
            out += std::string(sim) + "\t" + quote(dl->old_file.path) + "\t" + quote(dl->new_file.path) + "\n";
        } else {
            out += "\t" + quote(st == 'D' ? dl->old_file.path : dl->new_file.path) + "\n";
        }
    }
    unmerged_upto(nullptr);
    return out;
}

static int print_line(const git_diff_delta*, const git_diff_hunk*, const git_diff_line* l, void* payload) {
    std::string& s = *(std::string*)payload;
    switch (l->origin) {
    case GIT_DIFF_LINE_CONTEXT:
    case GIT_DIFF_LINE_ADDITION:
    case GIT_DIFF_LINE_DELETION:
        s += (char)l->origin;
        s.append(l->content, l->content_len);
        break;
    case GIT_DIFF_LINE_CONTEXT_EOFNL:
    case GIT_DIFF_LINE_ADD_EOFNL:
    case GIT_DIFF_LINE_DEL_EOFNL: {
        std::string c(l->content, l->content_len);
        if (!c.empty() && c[0] == '\n' && !s.empty() && s.back() == '\n') c.erase(0, 1);
        s += c;
        break;
    }
    case GIT_DIFF_LINE_FILE_HDR: {
        // git puts a tab after a "---"/"+++" name that has a space in it.
        std::string h(l->content, l->content_len);
        size_t p = 0;
        while (p < h.size()) {
            size_t nl = h.find('\n', p);
            size_t e = nl == std::string::npos ? h.size() : nl;
            std::string ln = h.substr(p, e - p);
            s += ln;
            if ((starts(ln, "--- ") || starts(ln, "+++ ")) && ln.find(' ', 4) != std::string::npos) s += "\t";
            if (nl != std::string::npos) s += "\n";
            p = e + 1;
        }
        break;
    }
    default:
        s.append(l->content, l->content_len);
    }
    return 0;
}

// ── colored patches ──

namespace {

bool ws_blank(const char* p, size_t n) {
    for (size_t i = 0; i < n; i++)
        if (!isspace((unsigned char)p[i])) return false;
    return true;
}

// git's count of blank lines at the end of a file (it never counts the
// first line).
int trailing_blank(const std::string& t) {
    if (t.empty()) return 0;
    long ptr = (long)t.size() - 1;
    if (t[ptr] == '\n') ptr--;
    int cnt = 0;
    while (0 < ptr) {
        long eol = ptr;
        while (eol >= 0 && t[eol] != '\n') eol--;
        if (!ws_blank(t.data() + eol + 1, (size_t)(ptr - eol))) break;
        cnt++;
        ptr = eol - 1;
    }
    return cnt;
}

int count_lines(const std::string& t) {
    if (t.empty()) return 0;
    int n = 0;
    for (char ch : t) n += ch == '\n';
    return t.back() == '\n' ? n : n + 1;
}

const char* const kMeta = "\033[1m";
const char* const kFrag = "\033[36m";
const char* const kOld = "\033[31m";
const char* const kNew = "\033[32m";
const char* const kWs = "\033[41m";
const char* const kReset = "\033[m";

// An added line's text with git's whitespace errors (blank at end of line,
// spaces before a tab in the indent) on a red background.
void ws_emit(std::string& o, const std::string& line) {
    size_t len = line.size();
    bool nl = len && line[len - 1] == '\n';
    if (nl) len--;
    size_t trail = len;
    while (trail > 0 && isspace((unsigned char)line[trail - 1])) trail--;
    size_t written = 0, i = 0;
    for (; i < trail; i++) {
        if (line[i] == ' ') continue;
        if (line[i] != '\t') break;
        if (written < i) {
            o += kWs;
            o.append(line, written, i - written);
            o += kReset;
            o += '\t';
        } else {
            o.append(line, written, i - written + 1);
        }
        written = i + 1;
    }
    if (trail > written) {
        o += kNew;
        o.append(line, written, trail - written);
        o += kReset;
    }
    if (trail != len) {
        o += kWs;
        o.append(line, trail, len - trail);
        o += kReset;
    }
    if (nl) o += '\n';
}

}   // namespace

// One file's patch in git's colors. pre/post give the two sides' contents,
// asked for only when an added blank line could be a blank line at the end
// of the file.
static std::string color_patch(const std::string& p, const std::function<bool(std::string&, std::string&)>& sides) {
    std::string o;
    bool in_hunk = false, sides_done = false;
    long eof_pre = 0, eof_post = 0, lno_pre = 0, lno_post = 0;
    size_t pos = 0;
    static const char* meta_words[] = {"diff --git ", "old mode ", "new mode ", "deleted file mode ", "new file mode ",
                                       "similarity index ", "dissimilarity index ", "rename from ", "rename to ",
                                       "copy from ", "copy to ", "index ", "--- ", "+++ "};
    while (pos < p.size()) {
        size_t nl = p.find('\n', pos);
        size_t end = nl == std::string::npos ? p.size() : nl + 1;
        std::string line = p.substr(pos, end - pos);
        pos = end;
        std::string body = line;
        bool has_nl = !body.empty() && body.back() == '\n';
        if (has_nl) body.pop_back();
        if (starts(line, "diff --git ")) in_hunk = false;
        if (starts(line, "@@")) {
            in_hunk = true;
            size_t close = body.find("@@", 2);
            if (close == std::string::npos) {
                o += line;
                continue;
            }
            // Where the hunk starts on each side, as git counts.
            size_t m = body.find('-'), pl = body.find('+', m == std::string::npos ? 0 : m);
            lno_pre = m == std::string::npos ? 0 : strtol(body.c_str() + m + 1, nullptr, 10);
            lno_post = pl == std::string::npos ? 0 : strtol(body.c_str() + pl + 1, nullptr, 10);
            close += 2;
            o += kFrag + body.substr(0, close) + kReset;
            size_t f = close;
            while (f < body.size() && (body[f] == ' ' || body[f] == '\t')) f++;
            if (f != close) o += body.substr(close, f - close) + kReset;
            if (f < body.size()) o += body.substr(f) + kReset;
            if (has_nl) o += "\n";
            continue;
        }
        if (!in_hunk) {
            bool meta = false;
            for (const char* w : meta_words) meta = meta || starts(line, w);
            if (!meta) {
                o += line;
                continue;
            }
            // The tab after a name with spaces in "--- a/x y" is outside.
            std::string tail;
            if ((starts(body, "--- ") || starts(body, "+++ ")) && !body.empty() && body.back() == '\t') {
                body.pop_back();
                tail = "\t";
            }
            o += kMeta + body + kReset + tail + (has_nl ? "\n" : "");
            continue;
        }
        char c0 = line.empty() ? 0 : line[0];
        std::string text = line.substr(c0 ? 1 : 0);
        if (c0 == '+') {
            lno_post++;
            bool blank_eof = false;
            if (ws_blank(text.data(), text.size())) {
                if (!sides_done) {
                    sides_done = true;
                    std::string a, b;
                    if (sides(a, b)) {
                        int l1 = trailing_blank(a), l2 = trailing_blank(b);
                        if (l2 > l1) {
                            eof_pre = count_lines(a) - l1 + 1;
                            eof_post = count_lines(b) - l2 + 1;
                        }
                    }
                }
                blank_eof = eof_pre && eof_post && eof_pre <= lno_pre && eof_post <= lno_post;
            }
            if (blank_eof) {
                std::string t = text;
                bool tn = !t.empty() && t.back() == '\n';
                if (tn) t.pop_back();
                o += std::string(kWs) + "+" + t + kReset + (tn ? "\n" : "");
            } else {
                o += std::string(kNew) + "+" + kReset;
                ws_emit(o, text);
            }
        } else if (c0 == '-' || c0 == ' ' || c0 == '\\') {
            if (c0 == '-') lno_pre++;
            if (c0 == ' ') lno_pre++, lno_post++;
            std::string t = text;
            bool tn = !t.empty() && t.back() == '\n';
            if (tn) t.pop_back();
            o += (c0 == '-' ? std::string(kOld) : std::string()) + c0 + t + kReset + (tn ? "\n" : "");
        } else {
            o += line;
        }
    }
    return o;
}

// A file's contents for a side of a diff: the blob, else the work tree's.
static bool side_text(Git& g, const git_diff_file& f, std::string& out) {
    out.clear();
    if (!(f.flags & GIT_DIFF_FLAG_EXISTS) && git_oid_is_zero(&f.id)) return true;
    G<git_blob> b;
    if (!git_oid_is_zero(&f.id) && git_blob_lookup(b.out(), g.repo, &f.id) == 0) {
        out.assign((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
        return true;
    }
    if (g.workdir.empty() || !f.path) return false;
    return vfs::read_file((g.workdir == "/" ? "" : g.workdir) + "/" + f.path, out);
}

std::string Git::patch_text(git_diff* d, const std::vector<UnmergedPath>* um, const LogOpts* lo) {
    // --submodule=log|diff, or diff.submodule: submodules as their commits or diffs.
    int sub_fmt = 0;
    if (lo) {
        sub_fmt = lo->submodule;
        if (sub_fmt < 0) {
            std::string v = cfg_str("diff.submodule", "short");
            sub_fmt = v == "log" ? 1 : v == "diff" ? 2 : 0;
        }
    }
    std::string out;
    size_t ui = 0;
    auto unmerged_upto = [&](const char* path) {
        for (; um && ui < um->size() && (!path || (*um)[ui].path <= path); ui++)
            out += "* Unmerged path " + (*um)[ui].path + "\n";
    };
    for (size_t i : delta_order(d)) {
        const git_diff_delta* dl = git_diff_get_delta(d, i);
        unmerged_upto(dl->new_file.path ? dl->new_file.path : dl->old_file.path);
        if (sub_fmt > 0 && (dl->old_file.mode == GIT_FILEMODE_COMMIT || dl->new_file.mode == GIT_FILEMODE_COMMIT) &&
            (dl->old_file.mode == GIT_FILEMODE_COMMIT || dl->old_file.mode == 0 || dl->status == GIT_DELTA_ADDED) &&
            (dl->new_file.mode == GIT_FILEMODE_COMMIT || dl->new_file.mode == 0 || dl->status == GIT_DELTA_DELETED)) {
            LogOpts so = *lo;
            so.submodule = sub_fmt;
            out += submodule_diff_text(*this, dl, so, color);
            continue;
        }
        G<git_patch> p;
        if (git_patch_from_diff(p.out(), d, i) < 0 || !p) continue;
        bool drop_index = same_commit_gitlink(dl);
        if (!color && !drop_index) {
            git_patch_print(p.get(), print_line, &out);
            continue;
        }
        std::string one;
        git_patch_print(p.get(), print_line, &one);
        if (drop_index) {
            // git prints no index line when the submodule's commit is the same.
            size_t ip = one.find("\nindex ");
            size_t hp = one.find("\n--- ");
            if (ip != std::string::npos && (hp == std::string::npos || ip < hp)) {
                size_t e = one.find('\n', ip + 1);
                one.erase(ip, e - ip);
            }
            // Nor file lines when nothing changed (a moved submodule).
            if (git_patch_num_hunks(p.get()) == 0) {
                size_t fp = one.find("\n--- ");
                size_t pp = fp == std::string::npos ? fp : one.find("\n+++ ", fp + 1);
                if (pp != std::string::npos) {
                    size_t e = one.find('\n', pp + 1);
                    one.erase(fp, (e == std::string::npos ? one.size() : e) - fp);
                }
            }
            if (!color) {
                out += one;
                continue;
            }
        }
        out += color_patch(one, [&](std::string& a, std::string& b) {
            return side_text(*this, dl->old_file, a) && side_text(*this, dl->new_file, b);
        });
    }
    unmerged_upto(nullptr);
    return out;
}

std::string Git::diff_output(git_diff* d, const LogOpts& lo, const std::vector<UnmergedPath>* um_in) {
    std::string out;
    struct FilterScope {
        explicit FilterScope(const std::string& f) { g_diff_filter = f; }
        ~FilterScope() { g_diff_filter.clear(); }
    } scope(lo.diff_filter);
    std::vector<UnmergedPath> um_kept;
    const std::vector<UnmergedPath>* um = um_in;
    if (um_in && !filter_keeps('U')) um = &um_kept;
    std::vector<FileStat> fs;
    bool need_stats = lo.stat || lo.shortstat || lo.numstat || lo.summary || lo.name_only || lo.name_status;
    if (need_stats) stats(d, fs);
    if (need_stats && um && !um->empty()) {
        // Unmerged entries in path order, each before the path's own change.
        std::vector<FileStat> m;
        size_t i = 0;
        for (auto& u : *um) {
            while (i < fs.size() && (fs[i].new_path.empty() ? fs[i].old_path : fs[i].new_path) < u.path) m.push_back(fs[i++]);
            FileStat f;
            f.status = 'U';
            f.old_path = f.new_path = u.path;
            f.old_mode = u.old_mode;
            f.new_mode = u.new_mode;
            m.push_back(f);
        }
        while (i < fs.size()) m.push_back(fs[i++]);
        fs = m;
    }
    if (lo.raw) out += raw_text(d, lo.abbrev_commit || true ? 7 : 40, um);
    if (lo.name_only) out += name_status_text(fs, false);
    if (lo.name_status) out += name_status_text(fs, true);
    if (lo.numstat) out += numstat_text(fs);
    if (lo.stat) out += stat_text(fs);
    else if (lo.shortstat) out += shortstat_text(fs);
    if (lo.summary) out += summary_text(fs);
    if (lo.patch) {
        std::string p = patch_text(d, um, &lo);
        if (!out.empty() && !p.empty() && (lo.stat || lo.shortstat || lo.numstat || lo.summary)) out += "\n";
        out += p;
    }
    return out;
}

// ── decorations ──

std::map<std::string, std::vector<std::string>> Git::decorations(int full) {
    std::map<std::string, std::vector<std::string>> m;
    std::vector<std::pair<std::string, std::string>> refs;   // name, commit
    G<git_reference_iterator> it;
    git_reference_iterator_new(it.out(), repo);
    git_reference* r;
    while (it && git_reference_next(&r, it.get()) == 0) {
        std::string n = git_reference_name(r);
        G<git_object> o;
        if (git_reference_peel(o.out(), r, GIT_OBJECT_COMMIT) == 0) refs.push_back({n, hex(git_object_id(o.get()))});
        git_reference_free(r);
    }
    // git's decoration filter: patterns get "refs/" in front (but HEAD),
    // lose a trailing "/", and match as globs, or else as a prefix that
    // ends at a "/".
    struct Pat {
        std::string s;
        bool glob;
    };
    auto norm = [](const std::string& p) {
        Pat r;
        r.s = (starts(p, "refs/") || p == "HEAD" ? "" : "refs/") + p;
        if (!r.s.empty() && r.s.back() == '/') r.s.pop_back();
        r.glob = p.find_first_of("*?[\\") != std::string::npos;
        return r;
    };
    auto match = [](const Pat& p, const std::string& n) {
        if (p.glob) return fnmatch_case(p.s, n, false, 0);
        return n.compare(0, p.s.size(), p.s) == 0 && (n.size() == p.s.size() || n[p.s.size()] == '/');
    };
    std::vector<Pat> inc, exc, cfg_exc;
    for (auto& p : decor_include) inc.push_back(norm(p));
    for (auto& p : decor_exclude) exc.push_back(norm(p));
    for (auto& p : cfg_multi("log.excludeDecoration")) cfg_exc.push_back(norm(p));
    bool use_default = !decor_clear && cfg_str("log.initialDecorationSet") != "all";
    if (use_default && inc.empty() && exc.empty() && cfg_exc.empty())
        for (const char* d : {"HEAD", "refs/heads/", "refs/tags/", "refs/remotes/", "refs/stash", "refs/replace/"})
            inc.push_back(norm(d));
    auto wanted = [&](const std::string& n) {
        for (auto& p : exc)
            if (match(p, n)) return false;
        if (!inc.empty()) {
            for (auto& p : inc)
                if (match(p, n)) return true;
            return false;
        }
        for (auto& p : cfg_exc)
            if (match(p, n)) return false;
        return true;
    };
    refs.erase(std::remove_if(refs.begin(), refs.end(), [&](const std::pair<std::string, std::string>& r) {
                   return !wanted(r.first) || starts(r.first, "refs/replace/");
               }), refs.end());
    std::sort(refs.begin(), refs.end());
    std::reverse(refs.begin(), refs.end());
    std::string headref;
    G<git_reference> h;
    bool detached = false;
    if (git_reference_lookup(h.out(), repo, "HEAD") == 0) {
        if (git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC) headref = git_reference_symbolic_target(h.get());
        else detached = true;
    }
    G<git_object> ho(wanted("HEAD") ? rev("HEAD", GIT_OBJECT_COMMIT) : nullptr);
    std::string head_id = ho ? hex(git_object_id(ho.get())) : "";
    auto shortname = [&](const std::string& n) -> std::string {
        if (full == 2) return starts(n, "refs/tags/") ? "tag: " + n : n;
        if (starts(n, "refs/heads/")) return n.substr(11);
        if (starts(n, "refs/remotes/")) return n.substr(13);
        if (starts(n, "refs/tags/")) return "tag: " + n.substr(10);
        return n;
    };
    // Each name starts with its kind, for the colors: H HEAD, P "HEAD ->
    // branch", L branch, R remote-tracking, T tag, S stash, O other.
    auto kind = [](const std::string& n) {
        return starts(n, "refs/heads/") ? 'L' : starts(n, "refs/remotes/") ? 'R' : starts(n, "refs/tags/") ? 'T'
               : n == "refs/stash" ? 'S' : 'O';
    };
    if (!head_id.empty()) {
        if (detached) m[head_id].push_back("HHEAD");
        else if (!headref.empty()) {
            bool at = false;
            for (auto& p : refs)
                if (p.first == headref && p.second == head_id) at = true;
            m[head_id].push_back(at ? "PHEAD -> " + shortname(headref) : "HHEAD");
        }
    }
    for (auto& p : refs) {
        if (p.first == headref && p.second == head_id && !detached) continue;
        if (p.first == "refs/stash" && full != 2) {
            m[p.second].push_back("Srefs/stash");
            continue;
        }
        m[p.second].push_back(kind(p.first) + shortname(p.first));
    }
    return m;
}

std::string Git::decoration(const git_oid* id, int full, bool paren, int use_color) {
    bool colored = use_color < 0 ? color : use_color != 0;
    if (!decor_loaded) {
        decor_cache = decorations(full);
        decor_loaded = true;
    }
    auto it = decor_cache.find(hex(id));
    if (it == decor_cache.end()) return "";
    std::string s;
    if (!colored) {
        for (auto& n : it->second) s += (s.empty() ? "" : ", ") + n.substr(1);
        return paren ? " (" + s + ")" : s;
    }
    // git's colors: the punctuation as the commit line, each name by kind.
    const char* commit_c = "\033[33m";
    const char* reset = "\033[m";
    auto kind_color = [](char k) {
        switch (k) {
        case 'L': return "\033[1;32m";
        case 'R': return "\033[1;31m";
        case 'T': return "\033[1;33m";
        case 'S': return "\033[1;35m";
        case 'H': case 'P': return "\033[1;36m";
        }
        return "\033[m";
    };
    const char* prefix = paren ? " (" : "";
    for (auto& n : it->second) {
        s += std::string(commit_c) + prefix + reset + kind_color(n[0]);
        std::string name = n.substr(1);
        if (n[0] == 'P') {
            s += "HEAD" + std::string(reset) + commit_c + " -> " + reset + kind_color('L') + name.substr(8);
        } else if (n[0] == 'T' && starts(name, "tag: ")) {
            s += "tag: " + std::string(reset) + kind_color('T') + name.substr(5);
        } else {
            s += name;
        }
        s += reset;
        prefix = ", ";
    }
    return s + commit_c + (paren ? ")" : "") + reset;
}

// ── commits ──

// A color as git's config and %C(...) take it: [reset] [fg [bg]] [attr]...,
// into its escape sequence. False when a word is not one.
bool parse_color_spec(const std::string& spec, std::string& out) {
    struct Col {
        int type = 0;   // 0 none, 1 normal, 2 ansi, 3 256, 4 rgb
        int v = 0, r = 0, g = 0, b = 0;
    };
    auto ieq = [](const std::string& a, const char* b) { return strcasecmp(a.c_str(), b) == 0; };
    auto color_word = [&](const std::string& w, Col& c) -> bool {
        static const char* names[] = {"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white"};
        if (ieq(w, "normal")) { c.type = 1; return true; }
        if (w.size() == 7 && w[0] == '#' && w.find_first_not_of("0123456789abcdefABCDEF", 1) == std::string::npos) {
            c.type = 4;
            c.r = (int)strtol(w.substr(1, 2).c_str(), nullptr, 16);
            c.g = (int)strtol(w.substr(3, 2).c_str(), nullptr, 16);
            c.b = (int)strtol(w.substr(5, 2).c_str(), nullptr, 16);
            return true;
        }
        for (int i = 0; i < 8; i++)
            if (ieq(w, names[i])) { c.type = 2; c.v = 30 + i; return true; }
        if (w.size() > 6 && strncasecmp(w.c_str(), "bright", 6) == 0)
            for (int i = 0; i < 8; i++)
                if (ieq(w.substr(6), names[i])) { c.type = 2; c.v = 90 + i; return true; }
        if (ieq(w, "default")) { c.type = 2; c.v = 39; return true; }
        char* end = nullptr;
        long n = strtol(w.c_str(), &end, 10);
        if (!w.empty() && end && !*end) {
            if (n == -1) { c.type = 0; return true; }
            if (n < 0 || n > 255) return false;
            if (n < 8) { c.type = 2; c.v = 30 + (int)n; }
            else if (n < 16) { c.type = 2; c.v = 90 + (int)n - 8; }
            else { c.type = 3; c.v = (int)n; }
            return true;
        }
        return false;
    };
    auto attr_word = [](std::string w) -> int {
        static const struct { const char* n; int v, neg; } attrs[] = {
            {"bold", 1, 22}, {"dim", 2, 22}, {"italic", 3, 23}, {"ul", 4, 24},
            {"blink", 5, 25}, {"reverse", 7, 27}, {"strike", 9, 29}};
        bool neg = false;
        if (starts(w, "no")) {
            w = w.substr(2);
            if (starts(w, "-")) w = w.substr(1);
            neg = true;
        }
        for (auto& a : attrs)
            if (w == a.n) return neg ? a.neg : a.v;
        return -1;
    };
    bool reset = false, fg_set = false, bg_set = false;
    unsigned attr = 0;
    Col fg, bg;
    std::vector<std::string> words;
    for (size_t i = 0; i < spec.size();) {
        while (i < spec.size() && isspace((unsigned char)spec[i])) i++;
        size_t j = i;
        while (j < spec.size() && !isspace((unsigned char)spec[j])) j++;
        if (j > i) words.push_back(spec.substr(i, j - i));
        i = j;
    }
    for (const std::string& w : words) {
        if (ieq(w, "reset")) { reset = true; continue; }
        Col c;
        if (color_word(w, c)) {
            if (!fg_set) { fg = c; fg_set = c.type != 0; continue; }
            if (!bg_set) { bg = c; bg_set = c.type != 0; continue; }
            return false;
        }
        int a = attr_word(w);
        if (a < 0) return false;
        attr |= 1u << a;
    }
    out.clear();
    if (!reset && !attr && !fg_set && !bg_set) return true;
    auto put = [](const Col& c, bool back) -> std::string {
        int off = back ? 10 : 0;
        switch (c.type) {
        case 2: return std::to_string(c.v + off);
        case 3: return std::to_string(38 + off) + ";5;" + std::to_string(c.v);
        case 4: return std::to_string(38 + off) + ";2;" + std::to_string(c.r) + ";" + std::to_string(c.g) + ";" + std::to_string(c.b);
        }
        return "";
    };
    out = "\033[";
    int sep = reset ? 1 : 0;
    for (int i = 0; attr; i++) {
        if (!(attr & (1u << i))) continue;
        attr &= ~(1u << i);
        if (sep++) out += ";";
        out += std::to_string(i);
    }
    if (fg_set) {
        if (sep++) out += ";";
        out += put(fg, false);
    }
    if (bg_set) {
        if (sep++) out += ";";
        out += put(bg, true);
    }
    out += "m";
    return true;
}

std::string Git::format_commit(git_commit* cm, const LogOpts& lo, const std::string& fmt) {
    const git_oid* id = git_commit_id(cm);
    const git_signature* au = git_commit_author(cm);
    const git_signature* co = git_commit_committer(cm);
    std::string msg = git_commit_message_raw(cm) ? git_commit_message_raw(cm) : "";
    std::string subject, body;
    split_message(msg, subject, body);
    std::string out;
    // Padding for the next placeholder: %<(N), %>(N), %><(N).
    int pad_w = 0;
    char pad_kind = 0;
    std::string trunc;
    bool auto_color = false;   // after %C(auto)
    auto person = [&](const git_signature* s, char what) -> std::string {
        switch (what) {
        case 'n': case 'N': return s->name;
        case 'e': case 'E': return s->email;
        case 'l': case 'L': {
            std::string e = s->email;
            size_t at = e.find('@');
            return at == std::string::npos ? e : e.substr(0, at);
        }
        case 'd': return date(s->when, lo.date);
        case 'D': return date(s->when, "rfc");
        case 'r': return date(s->when, "relative");
        case 't': return date(s->when, "unix");
        case 'i': return date(s->when, "iso");
        case 'I': return date(s->when, "iso-strict");
        case 's': return date(s->when, "short");
        case 'h': return date(s->when, "human");
        }
        return "";
    };
    for (size_t i = 0; i < fmt.size(); i++) {
        if (fmt[i] != '%' || i + 1 >= fmt.size()) {
            out += fmt[i];
            continue;
        }
        size_t start = i;
        i++;
        char mod = 0;
        if (fmt[i] == '+' || fmt[i] == '-' || fmt[i] == ' ') {
            mod = fmt[i];
            i++;
            if (i >= fmt.size()) break;
        }
        std::string v;
        bool known = true;
        char ch = fmt[i];
        switch (ch) {
        case '%': v = "%"; break;
        case 'n': v = "\n"; break;
        case 'H': v = auto_color ? "\033[33m" + hex(id) + "\033[m" : hex(id); break;
        case 'h': v = auto_color ? "\033[33m" + abbrev(id, lo.abbrev) + "\033[m" : abbrev(id, lo.abbrev); break;
        case 'T': v = hex(git_commit_tree_id(cm)); break;
        case 't': v = abbrev(git_commit_tree_id(cm), lo.abbrev); break;
        case 'P':
        case 'p':
            for (unsigned k = 0; k < git_commit_parentcount(cm); k++) {
                if (k) v += " ";
                v += ch == 'P' ? hex(git_commit_parent_id(cm, k)) : abbrev(git_commit_parent_id(cm, k), lo.abbrev);
            }
            break;
        case 'a':
        case 'c':
            if (i + 1 < fmt.size()) {
                v = person(ch == 'a' ? au : co, fmt[++i]);
            }
            break;
        case 's': v = subject; break;
        case 'f': {
            for (char x : subject) {
                if (isalnum((unsigned char)x) || x == '.' || x == '_') v += x;
                else if (v.empty() || v.back() != '-') v += '-';
            }
            while (!v.empty() && (v.back() == '-' || v.back() == '.')) v.pop_back();
            while (!v.empty() && (v[0] == '-' || v[0] == '.')) v.erase(0, 1);
            break;
        }
        case 'b': v = body; break;
        case 'B': {
            v = msg;
            while (!v.empty() && v.back() == '\n') v.pop_back();
            v += "\n";
            break;
        }
        case 'd': v = decoration(id, lo.decorate == 2 ? 2 : 1, true, auto_color); break;
        case 'D': v = decoration(id, lo.decorate == 2 ? 2 : 1, false, auto_color); break;
        case 'N':
            if (lo.show_notes) v = notes_display(*this, id, lo, true);
            else known = false;
            break;
        case 'e': case 'm': case 'G': break;
        case 'x':
            if (i + 2 < fmt.size() + 1 && i + 2 <= fmt.size()) {
                std::string hx = fmt.substr(i + 1, 2);
                v = std::string(1, (char)strtol(hx.c_str(), nullptr, 16));
                i += 2;
            }
            break;
        case 'C': {
            // %C(auto), %C(...), %Cred %Cgreen %Cblue %Creset; any other %C
            // is printed as it is.
            if (fmt.compare(i + 1, 6, "(auto)") == 0) {
                auto_color = color;
                if (auto_color && !out.empty()) v = "\033[m";
                i += 6;
                break;
            }
            if (i + 1 < fmt.size() && fmt[i + 1] == '(') {
                size_t close = fmt.find(')', i);
                if (close == std::string::npos) { known = false; break; }
                std::string spec = fmt.substr(i + 2, close - i - 2);
                i = close;
                bool want = color;
                if (starts(spec, "auto,")) spec = spec.substr(5);
                else if (starts(spec, "always,")) spec = spec.substr(7), want = true;
                auto_color = false;
                if (!want) break;
                if (!parse_color_spec(spec, v)) {
                    if (format_die.empty()) {
                        c.err += "error: invalid color value: " + spec + "\n";
                        format_die = "unable to parse --pretty format";
                    }
                    return "";
                }
                break;
            }
            static const std::pair<const char*, const char*> named[] = {
                {"red", "\033[31m"}, {"green", "\033[32m"}, {"blue", "\033[34m"}, {"reset", "\033[m"}};
            bool got = false;
            for (auto& nm : named)
                if (fmt.compare(i + 1, strlen(nm.first), nm.first) == 0) {
                    i += strlen(nm.first);
                    if (color) v = nm.second;
                    got = true;
                    break;
                }
            if (!got) known = false;
            else auto_color = false;
            break;
        }
        case 'g': {
            // The reflog entry: empty unless walking a reflog.
            char w = i + 1 < fmt.size() ? fmt[i + 1] : 0;
            if (w == 'd') v = rl_sel;
            else if (w == 'D') v = rl_full;
            else if (w == 's') v = rl_msg;
            else if (w == 'n' || w == 'N') v = rl_who ? rl_who->name : "";
            else if (w == 'e' || w == 'E') v = rl_who ? rl_who->email : "";
            else {
                known = false;
                break;
            }
            i++;
            break;
        }
        case '<':
        case '>':
            if (i + 1 < fmt.size()) {
                char kind = ch;
                if (ch == '>' && fmt[i + 1] == '<') {
                    kind = 'c';
                    i++;
                } else if (ch == '>' && fmt[i + 1] == '>') {
                    i++;
                }
                if (i + 1 < fmt.size() && fmt[i + 1] == '(') {
                    size_t close = fmt.find(')', i);
                    std::string spec = fmt.substr(i + 2, close - i - 2);
                    i = close;
                    std::vector<std::string> parts = split(spec, ',');
                    pad_w = atoi(parts.empty() ? "0" : parts[0].c_str());
                    trunc = parts.size() > 1 ? parts[1] : "";
                    pad_kind = kind;
                }
            }
            continue;
        case 'w':
            if (i + 1 < fmt.size() && fmt[i + 1] == '(') {
                size_t close = fmt.find(')', i);
                i = close == std::string::npos ? fmt.size() : close;
            }
            continue;
        default: known = false;
        }
        if (!known) {
            out += fmt.substr(start, i - start + 1);
            continue;
        }
        if (pad_kind) {
            size_t w = utf8_width(v);
            if ((int)w > pad_w && !trunc.empty() && pad_w > 2) {
                if (trunc == "trunc") v = v.substr(0, pad_w - 2) + "..";
                else if (trunc == "ltrunc") v = ".." + v.substr(v.size() - (pad_w - 2));
                else if (trunc == "mtrunc") v = v.substr(0, (pad_w - 2) / 2) + ".." + v.substr(v.size() - (pad_w - 2 - (pad_w - 2) / 2));
                w = utf8_width(v);
            }
            if ((int)w < pad_w) {
                size_t fill = pad_w - w;
                if (pad_kind == '<') v += std::string(fill, ' ');
                else if (pad_kind == '>') v = std::string(fill, ' ') + v;
                else v = std::string(fill / 2, ' ') + v + std::string(fill - fill / 2, ' ');
            }
            pad_kind = 0;
        }
        if (mod == '+' && !v.empty()) v = "\n" + v;
        else if (mod == ' ' && !v.empty()) v = " " + v;
        else if (mod == '-' && v.empty()) {
            while (!out.empty() && out.back() == '\n') out.pop_back();
        }
        out += v;
    }
    return out;
}

static std::string indent_message(const std::string& msg) {
    std::vector<std::string> lines = split(msg, '\n');
    while (!lines.empty() && trim(lines.back()).empty()) lines.pop_back();
    size_t i = 0;
    while (i < lines.size() && trim(lines[i]).empty()) i++;
    std::string out;
    for (; i < lines.size(); i++) out += "    " + trim_right(lines[i]) + "\n";
    return out;
}

std::string Git::pretty_commit(git_commit* cm, const LogOpts& lo) {
    const git_oid* id = git_commit_id(cm);
    std::string idt = lo.abbrev_commit ? abbrev(id, lo.abbrev) : hex(id);
    std::string decor = lo.decorate ? decoration(id, lo.decorate) : "";
    const git_signature* au = git_commit_author(cm);
    const git_signature* co = git_commit_committer(cm);
    std::string msg = git_commit_message_raw(cm) ? git_commit_message_raw(cm) : "";
    std::string subject, body;
    split_message(msg, subject, body);
    const std::string& p = lo.pretty;
    // git's header line: the hash (and --parents) in the commit color, then
    // --source's ref after a tab, then the decorations.
    auto header = [&](const char* word) {
        std::string h = color ? "\033[33m" : "";
        h += word + idt;
        if (lo.show_parents)
            for (auto& pid : cur_parents) h += " " + (lo.abbrev_commit ? abbrev(&pid, lo.abbrev) : hex(&pid));
        if (color) h += "\033[m";
        if (lo.show_source && !cur_source.empty()) h += "\t" + cur_source;
        return h + decor;
    };
    // The notes: after the message (for oneline, before its newline), after
    // a "---" in an email; not in a format of the user's own.
    std::string notes = lo.show_notes && p != "reference" && p != "format" ? notes_display(*this, id, lo, false) : "";
    if (p == "oneline") return header("") + " " + subject + notes + "\n";
    if (p == "reference") {
        // A user format, "%C(auto)%h (%s, %ad)", with short dates unless --date.
        LogOpts r = lo;
        if (!lo.date_given) r.date = "short";
        return format_commit(cm, r, "%C(auto)%h (%s, %ad)") + "\n";
    }
    if (p == "format") return format_commit(cm, lo, lo.format);
    std::string out;
    if (p == "email") {
        out += "From " + hex(id) + " Mon Sep 17 00:00:00 2001\n";
        out += "From: " + std::string(au->name) + " <" + au->email + ">\n";
        out += "Date: " + date(au->when, "rfc") + "\n";
        out += "Subject: [PATCH] " + subject + "\n\n";
        if (!body.empty()) out += body;
        if (!notes.empty()) out += "---\n" + notes;
        return out;
    }
    if (p == "raw") {
        out += header("commit ") + "\n";
        out += "tree " + hex(git_commit_tree_id(cm)) + "\n";
        for (unsigned k = 0; k < git_commit_parentcount(cm); k++) out += "parent " + hex(git_commit_parent_id(cm, k)) + "\n";
        char b[64];
        auto sig = [&](const char* what, const git_signature* s) {
            int off = s->when.offset, a = off < 0 ? -off : off;
            snprintf(b, sizeof b, " %lld %c%02d%02d", (long long)s->when.time, off < 0 ? '-' : '+', a / 60, a % 60);
            out += std::string(what) + " " + s->name + " <" + s->email + ">" + b + "\n";
        };
        sig("author", au);
        sig("committer", co);
        out += "\n" + indent_message(msg) + notes;
        return out;
    }
    out += header("commit ") + "\n";
    if (git_commit_parentcount(cm) > 1) {
        out += "Merge:";
        for (unsigned k = 0; k < git_commit_parentcount(cm); k++) out += " " + abbrev(git_commit_parent_id(cm, k), lo.abbrev);
        out += "\n";
    }
    std::string an = std::string(au->name) + " <" + au->email + ">";
    std::string cn = std::string(co->name) + " <" + co->email + ">";
    if (p == "short") {
        out += "Author: " + an + "\n\n";
        out += "    " + subject + "\n" + notes;
        return out;
    }
    if (p == "full") {
        out += "Author: " + an + "\nCommit: " + cn + "\n\n" + indent_message(msg) + notes;
        return out;
    }
    if (p == "fuller") {
        out += "Author:     " + an + "\nAuthorDate: " + date(au->when, lo.date) + "\nCommit:     " + cn +
               "\nCommitDate: " + date(co->when, lo.date) + "\n\n" + indent_message(msg) + notes;
        return out;
    }
    out += "Author: " + an + "\nDate:   " + date(au->when, lo.date) + "\n\n" + indent_message(msg) + notes;
    return out;
}

// ── log and show ──

namespace {

// What the revision arguments ask for.
struct Revs {
    std::vector<std::string> push, hide;
    bool all = false, branches = false, tags = false, remotes = false, bisect = false;
    bool any() const { return !push.empty() || all || branches || tags || remotes || bisect; }
};

struct Filters {
    std::vector<Regex> author, committer, grep;
    bool invert_grep = false, all_match = false;
    int64_t since = 0, until = 0;
    bool no_merges = false, merges = false;
    int min_parents = 0, max_parents = -1;
};

}   // namespace

// Parses log/show/rev-list/shortlog options. Returns -1 to go on, else an exit code.
static int parse_log_args(Git& g, std::vector<std::string>& a, LogOpts& lo, Revs& rv, Filters& fl, long& max_count,
                          long& skip, bool& reverse, bool& topo, std::vector<std::string>& path_args, bool show,
                          std::vector<std::string>& extra) {
    bool dashdash = false, icase = false, extended = false, fixed = false;
    std::vector<std::string> author_p, committer_p, grep_p;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash) {
            path_args.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "-p" || s == "-u" || s == "--patch") lo.patch = true;
        else if (s == "-s" || s == "--no-patch") lo.no_patch = true;
        else if (s == "--stat" || starts(s, "--stat=")) lo.stat = true;
        else if (s == "--shortstat") lo.shortstat = true;
        else if (s == "--name-only") lo.name_only = true;
        else if (s == "--name-status") lo.name_status = true;
        else if (s == "--numstat") lo.numstat = true;
        else if (s == "--summary") lo.summary = true;
        else if (s == "--raw") lo.raw = true;
        else if (s == "--patch-with-stat") { lo.patch = true; lo.stat = true; }
        else if (s == "-m" || s == "--cc" || s == "-c" || s == "--diff-merges=on" || s == "--diff-merges=first-parent") lo.show_merge_diff = true;
        else if (s == "--first-parent") lo.first_parent = true;
        else if (s == "--oneline") { lo.pretty = "oneline"; lo.abbrev_commit = true; lo.pretty_given = true; }
        else if (s == "--pretty") lo.pretty = "medium", lo.pretty_given = true;
        else if (starts(s, "--pretty=") || starts(s, "--format=")) {
            lo.pretty_given = true;
            v = s.substr(s.find('=') + 1);
            bool is_format = starts(s, "--format=");
            static const std::set<std::string> names = {"oneline", "short", "medium", "full", "fuller", "raw", "reference", "email"};
            if (names.count(v)) lo.pretty = v;
            else if (starts(v, "format:")) { lo.pretty = "format"; lo.format = v.substr(7); lo.tformat = false; }
            else if (starts(v, "tformat:")) { lo.pretty = "format"; lo.format = v.substr(8); lo.tformat = true; }
            else if (v.find('%') != std::string::npos || is_format) { lo.pretty = "format"; lo.format = v; lo.tformat = true; }
            else return g.fatal("invalid --pretty format: " + v);
            if (lo.pretty == "reference") lo.abbrev_commit = true;
        } else if (s == "--abbrev-commit") lo.abbrev_commit = true;
        else if (s == "--no-abbrev-commit" || s == "--no-abbrev") { lo.abbrev_commit = false; lo.abbrev = 40; }
        else if (starts(s, "--abbrev=")) lo.abbrev = std::max(4, atoi(s.c_str() + 9));
        else if (s == "--abbrev") lo.abbrev = 7;
        else if (starts(s, "--date=")) lo.date = s.substr(7), lo.date_given = true;
        else if (s == "--relative-date") lo.date = "relative", lo.date_given = true;
        else if (s == "--decorate" || s == "--decorate=short") lo.decorate = 1;
        else if (s == "--decorate=full") lo.decorate = 2;
        else if (s == "--decorate=auto") lo.decorate = g.c.tty && g.c.sh->opt.terminal ? 1 : 0;
        else if (s == "--no-decorate" || s == "--decorate=no") lo.decorate = 0;
        else if (s == "--source") lo.show_source = true;
        else if (s == "--parents") lo.show_parents = true;
        else if (starts(s, "--decorate-refs=")) g.decor_include.push_back(s.substr(16));
        else if (starts(s, "--decorate-refs-exclude=")) g.decor_exclude.push_back(s.substr(24));
        else if (s == "--clear-decorations") {
            g.decor_include.clear();
            g.decor_exclude.clear();
            g.decor_clear = true;
        }
        else if (s == "--graph") lo.graph = true;
        else if (s == "--notes" || s == "--no-notes" || s == "--show-notes" || s == "--standard-notes" ||
                 s == "--no-standard-notes" || starts(s, "--notes=") || starts(s, "--show-notes="))
            notes_option(lo, s);
        else if (s == "--color" || s == "--color=always") g.color = true;
        else if (s == "--no-color" || s == "--color=never" || s == "--color=auto") g.color = false;
        else if (starts(s, "-U") && s.size() > 2) { lo.context = atoi(s.c_str() + 2); lo.patch = true; }
        else if (starts(s, "--unified=")) { lo.context = atoi(s.c_str() + 10); lo.patch = true; }
        else if (s == "-M" || starts(s, "--find-renames") || starts(s, "-M")) lo.find_renames = true;
        else if (s == "--no-renames") lo.find_renames = false;
        else if (s == "-w" || s == "--ignore-all-space") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE;
        else if (s == "-b" || s == "--ignore-space-change") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE_CHANGE;
        else if (s == "--ignore-space-at-eol") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE_EOL;
        else if (s == "--ignore-blank-lines") lo.ws |= GIT_DIFF_IGNORE_BLANK_LINES;
        else if (s == "--full-index") lo.full_index = true;
        else if (s == "--submodule" || s == "--submodule=log") lo.submodule = 1;
        else if (s == "--submodule=short") lo.submodule = 0;
        else if (s == "--submodule=diff") lo.submodule = 2;
        else if (starts(s, "--submodule=")) return g.fatal("Failed to parse --submodule option parameter: '" + s.substr(12) + "'");
        else if (starts(s, "--src-prefix=")) lo.src_prefix = s.substr(13);
        else if (starts(s, "--dst-prefix=")) lo.dst_prefix = s.substr(13);
        else if (s == "--no-prefix") lo.src_prefix = lo.dst_prefix = "";
        else if (s == "--binary") { lo.binary = true; lo.patch = true; }
        else if (s == "--all") rv.all = true;
        else if (s == "--bisect") {
            // refs/bisect/<bad>, then --not and refs/bisect/<good>-*.
            std::string bad = "bad", good = "good";
            bisect_terms(g, bad, good);
            rv.bisect = true;
            G<git_object> b(g.rev("refs/bisect/" + bad, GIT_OBJECT_COMMIT));
            if (b) rv.push.push_back("refs/bisect/" + bad);
            for (auto& r : refs_matching(g, "refs/bisect/" + good + "-*")) rv.hide.push_back(r);
        }
        else if (s == "--branches") rv.branches = true;
        else if (s == "--tags") rv.tags = true;
        else if (s == "--remotes") rv.remotes = true;
        else if (s == "--reverse") reverse = true;
        else if (s == "--topo-order" || s == "--date-order" || s == "--author-date-order") {
            topo = s == "--topo-order";
            lo.order = s == "--topo-order" ? 1 : s == "--date-order" ? 2 : 3;
        }
        else if (s == "--no-merges") fl.no_merges = true;
        else if (s == "--merges") fl.merges = true;
        else if (starts(s, "--min-parents=")) fl.min_parents = atoi(s.c_str() + 14);
        else if (starts(s, "--max-parents=")) fl.max_parents = atoi(s.c_str() + 14);
        else if (take_value(a, i, "-n", "--max-count", v)) max_count = atol(v.c_str());
        else if (s.size() > 1 && s[0] == '-' && isdigit((unsigned char)s[1])) max_count = atol(s.c_str() + 1);
        else if (take_value(a, i, "", "--skip", v)) skip = atol(v.c_str());
        else if (take_value(a, i, "", "--author", v)) author_p.push_back(v);
        else if (take_value(a, i, "", "--committer", v)) committer_p.push_back(v);
        else if (take_value(a, i, "", "--grep", v)) grep_p.push_back(v);
        else if (s == "-i" || s == "--regexp-ignore-case") icase = true;
        else if (s == "-E" || s == "--extended-regexp") extended = true;
        else if (s == "-F" || s == "--fixed-strings") fixed = true;
        else if (s == "--invert-grep") fl.invert_grep = true;
        else if (s == "--all-match") fl.all_match = true;
        else if (take_value(a, i, "", "--since", v) || take_value(a, i, "", "--after", v) ||
                 take_value(a, i, "", "--since-as-filter", v)) {
            int64_t t;
            if (approxidate(v, t)) fl.since = t;
        } else if (take_value(a, i, "", "--until", v) || take_value(a, i, "", "--before", v)) {
            int64_t t;
            if (approxidate(v, t)) fl.until = t;
        } else if (s == "-g" || s == "--walk-reflogs") lo.reflog = true;
        else if (s == "--follow" || s == "--use-mailmap" || s == "--no-use-mailmap" ||
                 s == "--mailmap" || s == "--no-mailmap" || s == "--show-signature" || s == "--no-walk" ||
                 s == "--do-walk" || s == "--full-history" || s == "--simplify-merges" || s == "--sparse" ||
                 s == "--left-right" || s == "--boundary" || s == "--no-expand-tabs" || s == "--expand-tabs" ||
                 s == "--no-ext-diff" || s == "--ext-diff" ||
                 s == "--no-textconv" || s == "--textconv" || s == "--no-prefix" || s == "--count" ||
                 s == "--parents" || s == "--children" || s == "--timestamp" || s == "--objects" ||
                 s == "--cherry-pick" || s == "--cherry-mark" || s == "--right-only" || s == "--left-only" ||
                 s == "--quiet" || s == "-q" || s == "--exit-code" || s == "--ancestry-path" || s == "--minimal" ||
                 s == "--patience" || s == "--histogram" || starts(s, "--diff-algorithm") ||
                 starts(s, "--diff-merges") ||
                 starts(s, "--diff-filter") ||
                 s == "-r" || s == "-t" || s == "--root" || s == "--no-min-parents" || s == "--no-max-parents" ||
                 starts(s, "--encoding") || s == "--log-size" || s == "--indent-heuristic") {
            extra.push_back(s);
        } else if (s == "--not") {
            extra.push_back(s);
        } else if (!s.empty() && s[0] == '-' && s.size() > 1) {
            return g.fatal("unrecognized argument: " + s);
        } else {
            // A revision, or a path when it isn't one and exists.
            std::string spec = s;
            bool neg = !spec.empty() && spec[0] == '^';
            if (neg) spec = spec.substr(1);
            size_t dots = spec.find("..");
            bool range_ok = false;
            if (dots != std::string::npos && !neg) {
                bool three = spec.compare(dots, 3, "...") == 0;
                std::string l = spec.substr(0, dots), r = spec.substr(dots + (three ? 3 : 2));
                if (l.empty()) l = "HEAD";
                if (r.empty()) r = "HEAD";
                G<git_object> lo_(g.rev(l, GIT_OBJECT_COMMIT)), ro(g.rev(r, GIT_OBJECT_COMMIT));
                if (lo_ && ro) {
                    range_ok = true;
                    rv.push.push_back(r);
                    if (three) {
                        rv.push.push_back(l);
                        git_oid base;
                        if (git_merge_base(&base, g.repo, git_object_id(lo_.get()), git_object_id(ro.get())) == 0)
                            rv.hide.push_back(g.hex(&base));
                    } else {
                        rv.hide.push_back(l);
                    }
                }
            }
            if (range_ok) continue;
            G<git_object> o(g.rev(spec));
            if (o) {
                (neg ? rv.hide : rv.push).push_back(spec);
                continue;
            }
            std::string rp;
            if (!neg && !g.workdir.empty() && g.repo_path(s, rp, true) && vfs::exists(vfs::normalize(g.cwd, s))) {
                path_args.push_back(s);
                continue;
            }
            if (show && spec.find(':') != std::string::npos) {
                (neg ? rv.hide : rv.push).push_back(spec);
                continue;
            }
            return g.fatal("ambiguous argument '" + s +
                           "': unknown revision or path not in the working tree.\n"
                           "Use '--' to separate paths from revisions, like this:\n"
                           "'git <command> [<revision>...] -- [<file>...]'");
        }
    }
    std::string err;
    int rflags = (extended ? Regex::kExtended : 0) | (icase ? Regex::kIcase : 0);
    auto add = [&](std::vector<std::string>& pats, std::vector<Regex>& out) -> bool {
        for (auto& p : pats) {
            Regex re;
            std::string pat = p;
            if (fixed) {
                std::string q;
                for (char ch : p) {
                    if (strchr("\\.[]*^$+?(){}|", ch)) q += '\\';
                    q += ch;
                }
                pat = q;
            }
            if (!re.compile(pat, rflags, err)) {
                g.fatal("command line, '" + p + "': " + err);
                return false;
            }
            out.push_back(std::move(re));
        }
        return true;
    };
    if (!add(author_p, fl.author) || !add(committer_p, fl.committer) || !add(grep_p, fl.grep)) return 128;
    return -1;
}

static bool sig_match(const std::vector<Regex>& res, const git_signature* s) {
    if (res.empty()) return true;
    std::string t = std::string(s->name) + " <" + s->email + ">";
    for (auto& r : res)
        if (r.search(t.data(), t.size(), 0)) return true;
    return false;
}

// git's --graph: the branch lines left of each commit. Drawn with git's
// rules: a column per line of history, merges laid out to the side their
// first parent is on, lines that move left collapsing one step per row.
class Graph {
  public:
    explicit Graph(bool color) : color_(color) {}

    void update(const git_oid& commit, const std::vector<git_oid>& parents) {
        commit_ = commit;
        parents_ = parents;
        prev_commit_index_ = commit_index_;
        update_columns();
        expansion_row_ = 0;
        // A commit whose lines were never all printed: "..." first.
        if (state_ != PADDING) state_ = SKIP;
        else if (needs_pre_commit_line()) state_ = PRE_COMMIT;
        else state_ = COMMIT;
        started_ = true;
    }

    // One line of the graph, padded to its width; true for the commit's line.
    bool next_line(std::string& out) {
        Line l;
        bool shown = false;
        if (!started_) return false;
        switch (state_) {
        case PADDING: padding_row(l); break;
        case SKIP: skip_line(l); break;
        case PRE_COMMIT: pre_commit_line(l); break;
        case COMMIT: commit_line(l); shown = true; break;
        case POST_MERGE: post_merge_line(l); break;
        case COLLAPSING: collapsing_line(l); break;
        }
        if (l.width < width_) l.chars(' ', width_ - l.width);
        out += l.s;
        return shown;
    }

    // What goes left of a line that isn't part of the commit's own: the
    // rest of its lines, then plain branch lines (before the commit's line:
    // the columns it stands among).
    std::string padding() {
        std::string s;
        if (state_ != COMMIT) {
            next_line(s);
            return s;
        }
        Line l;
        for (int i = 0; i < num_cols_; i++) {
            column(l, cols_[i], '|');
            if (git_oid_equal(&cols_[i].id, &commit_) && num_parents() > 2) l.chars(' ', (num_parents() - 2) * 2);
            else l.ch(' ');
        }
        if (l.width < width_) l.chars(' ', width_ - l.width);
        prev_state_ = PADDING;
        return l.s;
    }

    bool finished() const { return state_ == PADDING; }

  private:
    enum State { PADDING, SKIP, PRE_COMMIT, COMMIT, POST_MERGE, COLLAPSING };
    struct Col {
        git_oid id;
        int color;
    };
    struct Line {
        std::string s;
        int width = 0;
        void ch(char c) {
            s += c;
            width++;
        }
        void chars(char c, int n) {
            s.append((size_t)n, c);
            width += n;
        }
    };
    static constexpr int kColors = 12;

    bool color_;
    bool started_ = false;
    git_oid commit_{};
    std::vector<git_oid> parents_;
    int width_ = 0, expansion_row_ = 0;
    State state_ = PADDING, prev_state_ = PADDING;
    int commit_index_ = 0, prev_commit_index_ = 0, merge_layout_ = 0, edges_added_ = 0, prev_edges_added_ = 0;
    std::vector<Col> cols_, new_cols_;
    int num_cols_ = 0, num_new_ = 0;
    std::vector<int> mapping_, old_mapping_;
    int mapping_size_ = 0;
    int default_color_ = kColors - 1;

    int num_parents() const { return (int)parents_.size(); }

    void column(Line& l, const Col& c, char ch) {
        static const char* codes[kColors] = {"\033[31m",   "\033[32m",   "\033[33m",   "\033[34m",
                                             "\033[35m",   "\033[36m",   "\033[1;31m", "\033[1;32m",
                                             "\033[1;33m", "\033[1;34m", "\033[1;35m", "\033[1;36m"};
        if (c.color < kColors) l.s += codes[c.color];
        l.ch(ch);
        if (c.color < kColors) l.s += "\033[m";
    }

    int current_color() const { return color_ ? default_color_ : kColors; }
    void increment_color() { default_color_ = (default_color_ + 1) % kColors; }

    int find_commit_color(const git_oid& id) const {
        for (int i = 0; i < num_cols_; i++)
            if (git_oid_equal(&cols_[i].id, &id)) return cols_[i].color;
        return current_color();
    }

    int find_new_column(const git_oid& id) const {
        for (int i = 0; i < num_new_; i++)
            if (git_oid_equal(&new_cols_[i].id, &id)) return i;
        return -1;
    }

    void insert_into_new_columns(const git_oid& id, int idx) {
        int i = find_new_column(id);
        int mapping_idx;
        if (i < 0) {
            i = num_new_++;
            new_cols_[i] = Col{id, find_commit_color(id)};
        }
        if (num_parents() > 1 && idx > -1 && merge_layout_ == -1) {
            // The merge's first parent: its line leans the way that parent's
            // column is.
            int dist = idx - i;
            int shift = dist > 1 ? 2 * dist - 3 : 1;
            merge_layout_ = dist > 0 ? 0 : 1;
            edges_added_ = num_parents() + merge_layout_ - 2;
            mapping_idx = width_ + (merge_layout_ - 1) * shift;
            width_ += 2 * merge_layout_;
        } else if (edges_added_ > 0 && width_ >= 2 && i == mapping_[width_ - 2]) {
            // Found in the last column a merge added to: the two edges join.
            mapping_idx = width_ - 2;
            edges_added_ = -1;
        } else {
            mapping_idx = width_;
            width_ += 2;
        }
        mapping_[mapping_idx] = i;
    }

    void update_columns() {
        std::swap(cols_, new_cols_);
        num_cols_ = num_new_;
        num_new_ = 0;
        int max_new = num_cols_ + num_parents();
        if ((int)new_cols_.size() < max_new) new_cols_.resize(max_new);
        if ((int)cols_.size() < max_new) cols_.resize(max_new);
        mapping_size_ = 2 * max_new;
        if ((int)mapping_.size() < mapping_size_) mapping_.resize(mapping_size_);
        if ((int)old_mapping_.size() < mapping_size_) old_mapping_.resize(mapping_size_);
        for (int i = 0; i < mapping_size_; i++) mapping_[i] = -1;
        width_ = 0;
        prev_edges_added_ = edges_added_;
        edges_added_ = 0;
        bool seen_this = false, in_columns = true;
        for (int i = 0; i <= num_cols_; i++) {
            git_oid col_commit;
            if (i == num_cols_) {
                if (seen_this) break;
                in_columns = false;
                col_commit = commit_;
            } else {
                col_commit = cols_[i].id;
            }
            if (git_oid_equal(&col_commit, &commit_)) {
                seen_this = true;
                commit_index_ = i;
                merge_layout_ = -1;
                for (auto& p : parents_) {
                    // A merge, or a new line with no child shown: a new color.
                    if (num_parents() > 1 || !in_columns) increment_color();
                    insert_into_new_columns(p, i);
                }
                // The commit itself takes two places, parents or not.
                if (num_parents() == 0) width_ += 2;
            } else {
                insert_into_new_columns(col_commit, -1);
            }
        }
        while (mapping_size_ > 1 && mapping_[mapping_size_ - 1] < 0) mapping_size_--;
    }

    void set_state(State s) {
        prev_state_ = state_;
        state_ = s;
    }

    int num_dashed_parents() const { return num_parents() + merge_layout_ - 3; }
    int num_expansion_rows() const { return num_dashed_parents() * 2; }

    bool needs_pre_commit_line() const {
        return num_parents() >= 3 && commit_index_ < num_cols_ - 1 && expansion_row_ < num_expansion_rows();
    }

    bool mapping_correct() const {
        for (int i = 0; i < mapping_size_; i++) {
            int t = mapping_[i];
            if (t >= 0 && t != i / 2) return false;
        }
        return true;
    }

    void padding_row(Line& l) {
        for (int i = 0; i < num_new_; i++) {
            column(l, new_cols_[i], '|');
            l.ch(' ');
        }
    }

    void skip_line(Line& l) {
        l.chars('.', 3);
        set_state(needs_pre_commit_line() ? PRE_COMMIT : COMMIT);
    }

    void pre_commit_line(Line& l) {
        // Room around an octopus merge: two rows per parent past the second.
        bool seen_this = false;
        for (int i = 0; i < num_cols_; i++) {
            const Col& col = cols_[i];
            if (git_oid_equal(&col.id, &commit_)) {
                seen_this = true;
                column(l, col, '|');
                l.chars(' ', expansion_row_);
            } else if (seen_this && expansion_row_ == 0) {
                if (prev_state_ == POST_MERGE && prev_commit_index_ < i) column(l, col, '\\');
                else column(l, col, '|');
            } else if (seen_this && expansion_row_ > 0) {
                column(l, col, '\\');
            } else {
                column(l, col, '|');
            }
            l.ch(' ');
        }
        expansion_row_++;
        if (!needs_pre_commit_line()) set_state(COMMIT);
    }

    void octopus_dashes(Line& l) {
        int dashed = num_dashed_parents();
        for (int i = 0; i < dashed; i++) {
            int j = mapping_[(commit_index_ + i + 2) * 2];
            // With no column mapped there, git's dash has no color.
            static const Col plain{git_oid{}, kColors};
            const Col& col = j < 0 ? plain : new_cols_[j];
            column(l, col, '-');
            column(l, col, i == dashed - 1 ? '.' : '-');
        }
    }

    void commit_line(Line& l) {
        bool seen_this = false;
        for (int i = 0; i <= num_cols_; i++) {
            git_oid col_commit;
            if (i == num_cols_) {
                if (seen_this) break;
                col_commit = commit_;
            } else {
                col_commit = cols_[i].id;
            }
            if (git_oid_equal(&col_commit, &commit_)) {
                seen_this = true;
                l.ch('*');
                if (num_parents() > 2) octopus_dashes(l);
            } else if (seen_this && edges_added_ > 1) {
                column(l, cols_[i], '\\');
            } else if (seen_this && edges_added_ == 1) {
                if (prev_state_ == POST_MERGE && prev_edges_added_ > 0 && prev_commit_index_ < i)
                    column(l, cols_[i], '\\');
                else
                    column(l, cols_[i], '|');
            } else if (prev_state_ == COLLAPSING && 2 * i + 1 < (int)old_mapping_.size() &&
                       old_mapping_[2 * i + 1] == i && mapping_[2 * i] < i) {
                column(l, cols_[i], '/');
            } else {
                column(l, cols_[i], '|');
            }
            l.ch(' ');
        }
        if (num_parents() > 1) set_state(POST_MERGE);
        else if (mapping_correct()) set_state(PADDING);
        else set_state(COLLAPSING);
    }

    void post_merge_line(Line& l) {
        static const char merge_chars[] = {'/', '|', '\\'};
        bool seen_this = false;
        const Col* parent_col = nullptr;
        for (int i = 0; i <= num_cols_; i++) {
            git_oid col_commit;
            if (i == num_cols_) {
                if (seen_this) break;
                col_commit = commit_;
            } else {
                col_commit = cols_[i].id;
            }
            if (git_oid_equal(&col_commit, &commit_)) {
                // The edges to each parent's column.
                int idx = merge_layout_;
                seen_this = true;
                for (int j = 0; j < num_parents(); j++) {
                    int par = find_new_column(parents_[j]);
                    column(l, new_cols_[par], merge_chars[idx]);
                    if (idx == 2) {
                        if (edges_added_ > 0 || j < num_parents() - 1) l.ch(' ');
                    } else {
                        idx++;
                    }
                }
                if (edges_added_ == 0) l.ch(' ');
            } else if (seen_this) {
                column(l, cols_[i], edges_added_ > 0 ? '\\' : '|');
                l.ch(' ');
            } else {
                column(l, cols_[i], '|');
                if (merge_layout_ != 0 || i != commit_index_ - 1) {
                    if (parent_col) column(l, *parent_col, '_');
                    else l.ch(' ');
                }
            }
            if (i < num_cols_ && git_oid_equal(&col_commit, &parents_[0])) parent_col = &cols_[i];
        }
        if (mapping_correct()) set_state(PADDING);
        else set_state(COLLAPSING);
    }

    void collapsing_line(Line& l) {
        bool used_horizontal = false;
        int horizontal_edge = -1, horizontal_edge_target = -1;
        std::swap(mapping_, old_mapping_);
        for (int i = 0; i < mapping_size_; i++) mapping_[i] = -1;
        for (int i = 0; i < mapping_size_; i++) {
            int target = old_mapping_[i];
            if (target < 0) continue;
            if (target * 2 == i) {
                mapping_[i] = target;   // already in place
            } else if (mapping_[i - 1] < 0) {
                // Nothing to the left: one step left.
                mapping_[i - 1] = target;
                if (horizontal_edge == -1) {
                    horizontal_edge = i;
                    horizontal_edge_target = target;
                    for (int j = target * 2 + 3; j < i - 2; j += 2) mapping_[j] = target;
                }
            } else if (mapping_[i - 1] == target) {
                // Joins the line to its left: the same parent.
            } else {
                // Crosses the line to its left.
                mapping_[i - 2] = target;
                if (horizontal_edge == -1) {
                    horizontal_edge_target = target;
                    horizontal_edge = i - 1;
                    for (int j = target * 2 + 3; j < i - 2; j += 2) mapping_[j] = target;
                }
            }
        }
        for (int i = 0; i < mapping_size_; i++) old_mapping_[i] = mapping_[i];
        if (mapping_[mapping_size_ - 1] < 0) mapping_size_--;
        for (int i = 0; i < mapping_size_; i++) {
            int target = mapping_[i];
            if (target < 0) {
                l.ch(' ');
            } else if (target * 2 == i) {
                column(l, new_cols_[target], '|');
            } else if (target == horizontal_edge_target && i != horizontal_edge - 1) {
                // All but the first segment of a horizontal line end here.
                if (i != target * 2 + 3) mapping_[i] = -1;
                used_horizontal = true;
                column(l, new_cols_[target], '_');
            } else {
                if (used_horizontal && i < horizontal_edge) mapping_[i] = -1;
                column(l, new_cols_[target], '/');
            }
        }
        if (mapping_correct()) set_state(PADDING);
    }
};

// Walks the commits the revisions name, in log's order, calling f for each
// that passes the filters (f returns false to stop).
static int walk_commits(Git& g, Revs& rv, Filters& fl, const LogOpts& lo, long max_count, long skip, bool reverse,
                        bool topo, const std::function<bool(git_commit*)>& f, bool no_walk = false,
                        std::vector<git_oid>* graph_parents = nullptr,
                        std::map<std::string, std::string>* sources = nullptr,
                        std::vector<git_oid>* shown_parents = nullptr) {
    int order = lo.order ? lo.order : topo ? 1 : 0;
    G<git_revwalk> w;
    if (git_revwalk_new(w.out(), g.repo) < 0) return g.gfail();
    git_revwalk_sorting(w.get(), GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);
    if (lo.first_parent) git_revwalk_simplify_first_parent(w.get());
    // The starting commits, in the order git takes them.
    std::vector<git_oid> tips;
    auto add_glob = [&](const char* glob) {
        G<git_reference_iterator> it;
        if (git_reference_iterator_glob_new(it.out(), g.repo, glob) < 0) return;
        git_reference* r = nullptr;
        std::vector<std::pair<std::string, git_oid>> got;
        while (git_reference_next(&r, it.get()) == 0) {
            G<git_reference> rg(r);
            G<git_object> o;
            if (git_reference_peel(o.out(), r, GIT_OBJECT_COMMIT) == 0) got.push_back({git_reference_name(r), *git_object_id(o.get())});
        }
        std::sort(got.begin(), got.end(), [](auto& x, auto& y) { return x.first < y.first; });
        for (auto& p : got) {
            tips.push_back(p.second);
            if (sources) sources->emplace(g.hex(&p.second), p.first);
        }
    };
    if (rv.all) {   // every ref, then HEAD, as git takes them
        add_glob("refs/*");
        G<git_object> h(g.rev("HEAD", GIT_OBJECT_COMMIT));
        if (h) {
            tips.push_back(*git_object_id(h.get()));
            if (sources) sources->emplace(g.hex(git_object_id(h.get())), "HEAD");
        }
    }
    if (rv.branches) add_glob("refs/heads/*");
    if (rv.tags) add_glob("refs/tags/*");
    if (rv.remotes) add_glob("refs/remotes/*");
    std::vector<git_oid> singles;
    for (auto& r : rv.push) {
        G<git_object> o(g.rev(r, GIT_OBJECT_COMMIT));
        if (!o) return g.fatal("bad revision '" + r + "'");
        if (no_walk) singles.push_back(*git_object_id(o.get()));
        else tips.push_back(*git_object_id(o.get()));
        if (sources) sources->emplace(g.hex(git_object_id(o.get())), r);
    }
    for (auto& t : tips) git_revwalk_push(w.get(), &t);
    bool hidden = false;
    for (auto& r : rv.hide) {
        G<git_object> o(g.rev(r, GIT_OBJECT_COMMIT));
        if (o) {
            git_revwalk_hide(w.get(), git_object_id(o.get()));
            hidden = true;
        }
    }
    // git's own order: newest committer date first, equal dates in the
    // order they were reached. With hidden commits, only what libgit2's walk
    // finds is shown.
    std::set<std::string> allowed;
    if (hidden) {
        git_oid id;
        while (git_revwalk_next(&id, w.get()) == 0) allowed.insert(g.hex(&id));
    }
    struct QItem { int64_t t; uint64_t seq; git_oid id; };
    auto qcmp = [](const QItem& x, const QItem& y) { return x.t != y.t ? x.t < y.t : x.seq > y.seq; };
    std::vector<QItem> heap;
    std::set<std::string> seen;
    uint64_t seq = 0;
    auto qpush = [&](const git_oid& id) {
        std::string h = g.hex(&id);
        if (hidden && !allowed.count(h)) return;
        if (!seen.insert(h).second) return;
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), g.repo, &id) < 0) return;
        heap.push_back({(int64_t)git_commit_time(cm.get()), seq++, id});
        std::push_heap(heap.begin(), heap.end(), qcmp);
    };
    for (auto& t : tips) qpush(t);
    // The parents the walk goes on to. With paths, a merge that is the same
    // as one of its parents there goes on to that parent only (git's history
    // simplification): the other sides aren't walked from it.
    std::map<std::string, std::vector<git_oid>> walk_par;
    LogOpts path_lo = lo;
    auto parent_ids = [&](const git_oid& id) -> std::vector<git_oid> {
        std::string h = g.hex(&id);
        auto it = walk_par.find(h);
        if (it != walk_par.end()) return it->second;
        std::vector<git_oid> ps;
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), g.repo, &id) == 0) {
            unsigned np = git_commit_parentcount(cm.get());
            for (unsigned k = 0; k < np && (k == 0 || !lo.first_parent); k++) ps.push_back(*git_commit_parent_id(cm.get(), k));
            if (!lo.paths.empty() && ps.size() > 1) {
                G<git_tree> t;
                git_commit_tree(t.out(), cm.get());
                for (size_t k = 0; k < ps.size(); k++) {
                    if (hidden && !allowed.count(g.hex(&ps[k]))) continue;   // only parents that count
                    G<git_commit> pc;
                    G<git_tree> pt;
                    if (git_commit_lookup(pc.out(), g.repo, &ps[k]) < 0 || git_commit_tree(pt.out(), pc.get()) < 0) continue;
                    G<git_diff> d(g.diff_trees(pt.get(), t.get(), path_lo, false));
                    if (d && git_diff_num_deltas(d.get()) == 0) {
                        ps = {ps[k]};
                        break;
                    }
                }
            }
        }
        walk_par[h] = ps;
        return ps;
    };
    auto next_id = [&](git_oid& out) -> bool {
        if (heap.empty()) return false;
        std::pop_heap(heap.begin(), heap.end(), qcmp);
        out = heap.back().id;
        heap.pop_back();
        // --source: a parent is reached from the first child taken.
        const std::string* from = nullptr;
        if (sources) {
            auto it = sources->find(g.hex(&out));
            if (it != sources->end()) from = &it->second;
        }
        for (auto& p : parent_ids(out)) {
            if (from) sources->emplace(g.hex(&p), *from);
            qpush(p);
        }
        return true;
    };
    // Path filtering: commits that change the paths (against the first parent;
    // a merge when it differs from every parent).
    auto touches = [&](git_commit* cm) -> bool {
        if (lo.paths.empty()) return true;
        G<git_tree> t;
        git_commit_tree(t.out(), cm);
        unsigned np = git_commit_parentcount(cm);
        LogOpts po = lo;
        auto differs = [&](git_tree* pt) {
            G<git_diff> d(g.diff_trees(pt, t.get(), po, false));
            return d && git_diff_num_deltas(d.get()) > 0;
        };
        if (np == 0) return differs(nullptr);
        if (np == 1 || lo.first_parent) {
            G<git_commit> p;
            git_commit_parent(p.out(), cm, 0);
            G<git_tree> pt;
            git_commit_tree(pt.out(), p.get());
            return differs(pt.get());
        }
        for (unsigned k = 0; k < np; k++) {
            G<git_commit> p;
            git_commit_parent(p.out(), cm, k);
            G<git_tree> pt;
            git_commit_tree(pt.out(), p.get());
            if (!differs(pt.get())) return false;
        }
        return true;
    };
    auto pass = [&](git_commit* cm) -> bool {
        unsigned np = git_commit_parentcount(cm);
        if (fl.no_merges && np > 1) return false;
        if (fl.merges && np < 2) return false;
        if ((int)np < fl.min_parents) return false;
        if (fl.max_parents >= 0 && (int)np > fl.max_parents) return false;
        int64_t ct = (int64_t)git_commit_time(cm);
        if (fl.since && ct < fl.since) return false;
        if (fl.until && ct > fl.until) return false;
        if (!sig_match(fl.author, git_commit_author(cm))) return false;
        if (!sig_match(fl.committer, git_commit_committer(cm))) return false;
        if (!fl.grep.empty()) {
            std::string m = git_commit_message(cm) ? git_commit_message(cm) : "";
            bool any = false, all = true;
            for (auto& r : fl.grep) {
                bool hit = r.search(m.data(), m.size(), 0);
                any = any || hit;
                all = all && hit;
            }
            bool ok = fl.all_match ? all : any;
            if (fl.invert_grep) ok = !ok;
            if (!ok) return false;
        }
        return touches(cm);
    };
    std::vector<git_oid> ids;
    long shown = 0, skipped = 0;
    // --topo-order and --date-order (and --graph): every commit first, in
    // date order, then git's sort: none before all its children, a stack
    // (or the newest first) of those ready.
    std::vector<git_oid> sorted;
    std::set<std::string> listed;
    std::map<std::string, bool> passed;
    if (order && !no_walk) {
        std::vector<git_oid> orig;
        git_oid id;
        while (next_id(id)) {
            if (!g.c.alive()) return 0;
            orig.push_back(id);
        }
        std::map<std::string, int> indeg;
        std::map<std::string, std::vector<git_oid>> pmap;
        for (auto& c : orig) indeg[g.hex(&c)] = 1;
        for (auto& c : orig) {
            std::string h = g.hex(&c);
            listed.insert(h);
            pmap[h] = parent_ids(c);
            for (auto& p : pmap[h]) {
                auto it = indeg.find(g.hex(&p));
                if (it != indeg.end() && it->second) it->second++;
            }
        }
        struct QE {
            git_oid id;
            int64_t t;
            uint64_t n;
        };
        std::vector<QE> q;
        uint64_t qn = 0;
        auto when = [&](const git_oid& x) -> int64_t {
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), g.repo, &x) < 0) return 0;
            if (order == 3) return (int64_t)git_commit_author(cm.get())->when.time;
            return (int64_t)git_commit_time(cm.get());
        };
        auto put = [&](const git_oid& x) { q.push_back({x, order >= 2 ? when(x) : 0, qn++}); };
        auto get = [&](git_oid& x) -> bool {
            if (q.empty()) return false;
            size_t best = q.size() - 1;
            if (order >= 2)
                for (size_t k = 0; k < q.size(); k++)
                    if (q[k].t > q[best].t || (q[k].t == q[best].t && q[k].n < q[best].n)) best = k;
            x = q[best].id;
            q.erase(q.begin() + (long)best);
            return true;
        };
        for (auto& c : orig)
            if (indeg[g.hex(&c)] == 1) put(c);
        if (order == 1) std::reverse(q.begin(), q.end());
        git_oid c;
        while (get(c)) {
            std::string h = g.hex(&c);
            for (auto& p : pmap[h]) {
                auto it = indeg.find(g.hex(&p));
                if (it == indeg.end() || !it->second) continue;
                if (--it->second == 1) put(p);
            }
            indeg[h] = 0;
            sorted.push_back(c);
        }
    }
    auto passes = [&](const git_oid& id) -> bool {
        std::string h = g.hex(&id);
        auto it = passed.find(h);
        if (it != passed.end()) return it->second;
        G<git_commit> cm;
        bool ok = git_commit_lookup(cm.out(), g.repo, &id) == 0 && pass(cm.get());
        passed[h] = ok;
        return ok;
    };
    // The parents --graph draws lines to: those shown, past commits left
    // out only for not touching the paths.
    auto interesting_parents = [&](const git_oid& id) {
        std::vector<git_oid> out;
        for (git_oid p : parent_ids(id)) {
            for (int hops = 0; hops < 100000; hops++) {
                if (!listed.count(g.hex(&p))) break;
                if (passes(p)) {
                    bool dup = false;
                    for (auto& o : out) dup = dup || git_oid_equal(&o, &p);
                    if (!dup) out.push_back(p);
                    break;
                }
                if (lo.paths.empty()) break;   // left out by a filter: no line
                // Left out for not touching the paths: on to the parent it
                // is the same as.
                std::vector<git_oid> pp = parent_ids(p);
                if (pp.size() != 1) break;
                p = pp[0];
            }
        }
        return out;
    };
    // The parents --parents prints: all of them; with paths, past those
    // that don't touch them (git's parent rewriting).
    auto rewritten_parents = [&](const git_oid& id) {
        std::vector<git_oid> out;
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), g.repo, &id) < 0) return out;
        std::vector<git_oid> ps;
        if (lo.paths.empty()) {
            for (unsigned k = 0; k < git_commit_parentcount(cm.get()); k++) ps.push_back(*git_commit_parent_id(cm.get(), k));
            return ps;
        }
        for (git_oid p : parent_ids(id)) {
            bool keep = true;
            for (int hops = 0; hops < 100000; hops++) {
                if (hidden && !allowed.count(g.hex(&p))) break;
                G<git_commit> pc;
                if (git_commit_lookup(pc.out(), g.repo, &p) < 0 || touches(pc.get())) break;
                std::vector<git_oid> pp = parent_ids(p);
                if (pp.empty()) {
                    keep = false;
                    break;
                }
                p = pp[0];
            }
            bool dup = false;
            for (auto& o : out) dup = dup || git_oid_equal(&o, &p);
            if (keep && !dup) out.push_back(p);
        }
        return out;
    };
    size_t si = 0;
    auto next_listed = [&](git_oid& out) -> bool {
        if (!order) return next_id(out);
        if (si >= sorted.size()) return false;
        out = sorted[si++];
        return true;
    };
    if (no_walk) {
        ids = singles;
    } else {
        git_oid id;
        while (next_listed(id)) {
            if (!g.c.alive()) break;
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), g.repo, &id) < 0) continue;
            if (order ? !passes(id) : !pass(cm.get())) continue;
            if (skipped < skip) {
                skipped++;
                continue;
            }
            if (max_count >= 0 && shown >= max_count) break;
            shown++;
            ids.push_back(id);
            if (graph_parents) *graph_parents = interesting_parents(id);
            if (shown_parents) *shown_parents = rewritten_parents(id);
            if (!reverse) {
                if (!f(cm.get())) return 0;
                ids.clear();
            }
        }
    }
    if (reverse) std::reverse(ids.begin(), ids.end());
    for (auto& id : ids) {
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), g.repo, &id) < 0) continue;
        if (!f(cm.get())) break;
    }
    return 0;
}

// The diff a commit brings (against its first parent; none for merges
// unless asked).
static git_diff* commit_diff(Git& g, git_commit* cm, const LogOpts& lo) {
    unsigned np = git_commit_parentcount(cm);
    if (np > 1 && !lo.show_merge_diff && !lo.first_parent) return nullptr;
    G<git_tree> t, pt;
    git_commit_tree(t.out(), cm);
    if (np > 0) {
        G<git_commit> p;
        git_commit_parent(p.out(), cm, 0);
        git_commit_tree(pt.out(), p.get());
    }
    return g.diff_trees(pt.get(), t.get(), lo, true);
}

int Git::cmd_log(std::vector<std::string> a, bool show) {
    if (!open(false)) return 128;
    LogOpts lo;
    Revs rv;
    Filters fl;
    long max_count = -1, skip = 0;
    bool reverse = false, topo = false;
    std::vector<std::string> path_args, extra;
    lo.decorate = c.tty && c.sh->opt.terminal ? 1 : 0;
    {
        std::string d = cfg_str("log.decorate");
        if (d == "short" || d == "true") lo.decorate = 1;
        else if (d == "full") lo.decorate = 2;
        else if (d == "false" || d == "no") lo.decorate = 0;
        std::string dt = cfg_str("log.date");
        if (!dt.empty()) lo.date = dt;
    }
    int rc = parse_log_args(*this, a, lo, rv, fl, max_count, skip, reverse, topo, path_args, show, extra);
    if (rc >= 0) return rc;
    notes_display_setup(*this, lo, true);
    for (auto& p : path_args) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        if (!r.empty()) lo.paths.push_back(r);
    }
    if (show && !lo.stat && !lo.shortstat && !lo.name_only && !lo.name_status && !lo.numstat && !lo.raw && !lo.summary)
        lo.patch = true;
    if (lo.no_patch) {
        lo.patch = lo.stat = lo.shortstat = lo.name_only = lo.name_status = lo.numstat = lo.raw = lo.summary = false;
    }
    bool has_diff = lo.patch || lo.stat || lo.shortstat || lo.name_only || lo.name_status || lo.numstat || lo.raw || lo.summary;
    std::string out;
    bool first = true;
    bool oneline = lo.pretty == "oneline" || lo.pretty == "reference";
    bool fmt = lo.pretty == "format";

    if (lo.graph && reverse) return fatal("options '--reverse' and '--graph' cannot be used together");
    if (lo.graph && !lo.order) lo.order = 1;   // --graph implies --topo-order
    // Between a commit's message and its diff: "---" when both a stat and a
    // patch follow, else a blank line.
    const char* diff_sep = lo.patch && lo.stat ? "---\n" : "\n";
    // An email's notes come after a "---" of their own: the diff then follows a blank line.
    bool mail_notes = lo.pretty == "email" && lo.show_notes && !lo.notes_refs.empty();
    Graph graph(color);
    std::vector<git_oid> gparents, sparents;
    std::map<std::string, std::string> sources;
    bool prev_missing_nl = false;
    auto emit_commit = [&](git_commit* cm) -> bool {
        if (lo.show_source) {
            auto it = sources.find(hex(git_commit_id(cm)));
            cur_source = it == sources.end() ? "" : it->second;
        }
        if (lo.show_parents) cur_parents = sparents;
        std::string head = pretty_commit(cm, lo);
        if (!format_die.empty()) return false;
        std::string diff;
        if (has_diff) {
            G<git_diff> d(commit_diff(*this, cm, lo));
            if (d) diff = diff_output(d.get(), lo);
        }
        std::string block;
        if (lo.graph) {
            // As git's log-tree prints it: the graph's lines up to the
            // commit's, the message with the graph before each line, the
            // rest of the commit's lines, then the diff with plain lines.
            graph.update(*git_commit_id(cm), gparents);
            bool use_term = oneline || (fmt && lo.tformat);
            std::string msg = head;
            if (oneline && !msg.empty() && msg.back() == '\n') msg.pop_back();
            if (!first && !use_term) {
                if (!prev_missing_nl) block += graph.padding();
                block += "\n";
            }
            while (!graph.next_line(block)) block += "\n";
            size_t p = 0;
            while (p < msg.size()) {
                size_t nl = msg.find('\n', p);
                if (nl == std::string::npos) {
                    block += msg.substr(p);
                    break;
                }
                block += msg.substr(p, nl + 1 - p);
                p = nl + 1;
                if (p < msg.size()) graph.next_line(block);
            }
            bool nl_term = !msg.empty() && msg.back() == '\n';
            if (!graph.finished()) {
                if (!nl_term) block += "\n";
                for (;;) {
                    graph.next_line(block);
                    if (graph.finished()) break;
                    block += "\n";
                }
                if (nl_term) block += "\n";
            }
            prev_missing_nl = !nl_term;
            if (use_term) {
                if (!prev_missing_nl) block += graph.padding();
                block += "\n";
            }
            if (!diff.empty()) {
                if (!oneline && !(fmt && lo.format.empty())) block += graph.padding() + diff_sep;
                size_t q = 0;
                while (q < diff.size()) {
                    size_t nl = diff.find('\n', q);
                    if (nl == std::string::npos) nl = diff.size() - 1;
                    block += graph.padding() + diff.substr(q, nl + 1 - q);
                    q = nl + 1;
                }
            }
        } else if (fmt) {
            if (!lo.tformat && !first) block += "\n";
            block += head;
            if (lo.tformat) block += "\n";
            if (!diff.empty()) {
                if (!lo.tformat) block += "\n";
                block += (lo.format.empty() ? "" : diff_sep) + diff;
            }
        } else if (oneline) {
            block += head + diff;
        } else {
            if (!first) block += "\n";
            block += head;
            if (!diff.empty()) {
                const char* sep = diff_sep;
                if (mail_notes && !notes_display(*this, git_commit_id(cm), lo, false).empty()) sep = "\n";
                block += sep + diff;
            }
        }
        out += block;
        first = false;
        if (out.size() > 65536) {
            live_out(c);
            c.out += out;
            out.clear();
        }
        return c.alive();
    };

    if (lo.reflog) {
        std::string ref = rv.push.empty() ? "HEAD" : rv.push[0];
        std::string full = ref;
        if (ref != "HEAD" && !starts(ref, "refs/")) {
            G<git_reference> r;
            if (git_reference_dwim(r.out(), repo, ref.c_str()) == 0) full = git_reference_name(r.get());
        }
        // %gd: the ref as git shortens it.
        std::string shortref = full;
        for (const char* pfx : {"refs/heads/", "refs/tags/", "refs/remotes/", "refs/"})
            if (starts(shortref, pfx)) {
                shortref = shortref.substr(strlen(pfx));
                break;
            }
        G<git_reflog> rl;
        if (git_reflog_read(rl.out(), repo, full.c_str()) < 0) return gfail();
        size_t n = git_reflog_entrycount(rl.get());
        for (size_t i = 0; i < n && (max_count < 0 || (long)i < max_count); i++) {
            const git_reflog_entry* e = git_reflog_entry_byindex(rl.get(), i);
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), repo, git_reflog_entry_id_new(e)) < 0) continue;
            std::string sel = ref + "@{" + std::to_string(i) + "}";
            const char* m = git_reflog_entry_message(e);
            std::string ms = m ? m : "";
            while (!ms.empty() && ms.back() == '\n') ms.pop_back();
            rl_sel = shortref + "@{" + std::to_string(i) + "}";
            rl_full = full + "@{" + std::to_string(i) + "}";
            rl_msg = ms;
            rl_who = git_reflog_entry_committer(e);
            if (fmt) {
                if (!lo.tformat && !first) out += "\n";
                out += format_commit(cm.get(), lo, lo.format);
                if (lo.tformat) out += "\n";
            } else if (oneline) {
                out += abbrev(git_commit_id(cm.get()), lo.abbrev) + " " + sel + ": " + ms + "\n";
            } else {
                if (!first) out += "\n";
                std::string h = pretty_commit(cm.get(), lo);
                size_t nl = h.find('\n');
                out += h.substr(0, nl + 1) + "Reflog: " + sel + " (" + git_reflog_entry_committer(e)->name + " <" +
                       git_reflog_entry_committer(e)->email + ">)\nReflog message: " + (m ? m : "") + "\n" + h.substr(nl + 1);
            }
            first = false;
        }
        c.out += out;
        return 0;
    }

    if (show) {
        // Each object named: commits with their diff, tags, trees, blobs.
        std::vector<std::string> objs = rv.push;
        if (objs.empty() && !rv.any()) objs.push_back("HEAD");
        for (auto& spec : objs) {
            G<git_object> o(rev(spec));
            if (!o) {
                c.out += out;
                return fatal("ambiguous argument '" + spec + "': unknown revision or path not in the working tree.\n"
                             "Use '--' to separate paths from revisions, like this:\n"
                             "'git <command> [<revision>...] -- [<file>...]'");
            }
            git_object_t t = git_object_type(o.get());
            if (t == GIT_OBJECT_BLOB) {
                git_blob* b = (git_blob*)o.get();
                out.append((const char*)git_blob_rawcontent(b), (size_t)git_blob_rawsize(b));
                continue;
            }
            if (t == GIT_OBJECT_TREE) {
                out += "tree " + spec + "\n\n";
                git_tree* tr = (git_tree*)o.get();
                for (size_t k = 0; k < git_tree_entrycount(tr); k++) {
                    const git_tree_entry* e = git_tree_entry_byindex(tr, k);
                    out += std::string(git_tree_entry_name(e)) + (git_tree_entry_type(e) == GIT_OBJECT_TREE ? "/" : "") + "\n";
                }
                first = false;
                continue;
            }
            G<git_object> target;
            if (t == GIT_OBJECT_TAG) {
                git_tag* tg = (git_tag*)o.get();
                if (!first) out += "\n";
                out += (color ? "\033[33mtag " + std::string(git_tag_name(tg)) + "\033[m" : "tag " + std::string(git_tag_name(tg))) + "\n";
                if (const git_signature* ts = git_tag_tagger(tg))
                    out += "Tagger: " + std::string(ts->name) + " <" + ts->email + ">\nDate:   " + date(ts->when, lo.date) + "\n";
                std::string m = git_tag_message(tg) ? git_tag_message(tg) : "";
                while (!m.empty() && m.back() == '\n') m.pop_back();
                out += "\n" + m + "\n\n";
                first = true;
                if (git_object_peel(target.out(), o.get(), GIT_OBJECT_ANY) < 0) continue;
                if (git_object_type(target.get()) != GIT_OBJECT_COMMIT) {
                    if (git_object_type(target.get()) == GIT_OBJECT_BLOB) {
                        git_blob* b = (git_blob*)target.get();
                        out.append((const char*)git_blob_rawcontent(b), (size_t)git_blob_rawsize(b));
                    }
                    continue;
                }
                emit_commit((git_commit*)target.get());
                continue;
            }
            if (t == GIT_OBJECT_COMMIT) {
                if (lo.show_parents) {
                    sparents.clear();
                    git_commit* sc = (git_commit*)o.get();
                    for (unsigned k = 0; k < git_commit_parentcount(sc); k++) sparents.push_back(*git_commit_parent_id(sc, k));
                }
                if (lo.show_source) sources[hex(git_object_id(o.get()))] = spec;
                emit_commit((git_commit*)o.get());
            }
            if (!format_die.empty()) break;
        }
        c.out += out;
        if (!format_die.empty()) return fatal(format_die);
        return 0;
    }

    if (!rv.any()) {
        if (unborn()) {
            std::string b = head_name();
            return fatal("your current branch '" + b + "' does not have any commits yet");
        }
        rv.push.push_back("HEAD");
    }
    rc = walk_commits(*this, rv, fl, lo, max_count, skip, reverse, topo, emit_commit, false, lo.graph ? &gparents : nullptr,
                      lo.show_source ? &sources : nullptr, lo.show_parents ? &sparents : nullptr);
    c.out += out;
    if (!format_die.empty()) return fatal(format_die);
    return rc;
}

int Git::cmd_rev_list(std::vector<std::string> a) {
    if (!open(false)) return 128;
    LogOpts lo;
    Revs rv;
    Filters fl;
    long max_count = -1, skip = 0;
    bool reverse = false, topo = false;
    std::vector<std::string> path_args, extra;
    bool count = std::find(a.begin(), a.end(), "--count") != a.end();
    bool parents = std::find(a.begin(), a.end(), "--parents") != a.end();
    bool timestamp = std::find(a.begin(), a.end(), "--timestamp") != a.end();
    bool left_right = std::find(a.begin(), a.end(), "--left-right") != a.end();
    std::string lr_spec;
    for (auto& s : a)
        if (s.find("...") != std::string::npos && s[0] != '-') lr_spec = s;
    int rc = parse_log_args(*this, a, lo, rv, fl, max_count, skip, reverse, topo, path_args, false, extra);
    if (rc >= 0) return rc;
    for (auto& p : path_args) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        if (!r.empty()) lo.paths.push_back(r);
    }
    if (!rv.any()) {
        c.err += "usage: git rev-list [<options>] <commit>... [--] [<path>...]\n";
        return 129;
    }
    if (left_right && count && !lr_spec.empty()) {
        size_t dots = lr_spec.find("...");
        std::string l = lr_spec.substr(0, dots), r = lr_spec.substr(dots + 3);
        G<git_object> lo_(rev(l.empty() ? "HEAD" : l, GIT_OBJECT_COMMIT)), ro(rev(r.empty() ? "HEAD" : r, GIT_OBJECT_COMMIT));
        if (!lo_ || !ro) return fatal("bad revision '" + lr_spec + "'");
        size_t ahead = 0, behind = 0;
        git_graph_ahead_behind(&ahead, &behind, repo, git_object_id(lo_.get()), git_object_id(ro.get()));
        c.out += std::to_string(ahead) + "\t" + std::to_string(behind) + "\n";
        return 0;
    }
    std::string out;
    size_t n = 0;
    rc = walk_commits(*this, rv, fl, lo, max_count, skip, reverse, topo, [&](git_commit* cm) {
        n++;
        if (count) return true;
        if (timestamp) out += std::to_string((long long)git_commit_time(cm)) + " ";
        out += hex(git_commit_id(cm));
        if (parents)
            for (unsigned k = 0; k < git_commit_parentcount(cm); k++) out += " " + hex(git_commit_parent_id(cm, k));
        out += "\n";
        if (lo.pretty != "medium" || lo.abbrev_commit) {}
        return c.alive();
    });
    if (count) out = std::to_string(n) + "\n";
    c.out += out;
    return rc;
}

int Git::cmd_shortlog(std::vector<std::string> a) {
    if (!open(false)) return 128;
    bool summary = false, numbered = false, email = false, committer = false;
    std::vector<std::string> rest;
    for (auto& s : a) {
        if (s == "-s" || s == "--summary") summary = true;
        else if (s == "-n" || s == "--numbered") numbered = true;
        else if (s == "-e" || s == "--email") email = true;
        else if (s == "-c" || s == "--committer") committer = true;
        else if (s.size() > 2 && s[0] == '-' && s[1] != '-' && s.find_first_not_of("snec", 1) == std::string::npos) {
            for (char ch : s.substr(1)) {
                if (ch == 's') summary = true;
                if (ch == 'n') numbered = true;
                if (ch == 'e') email = true;
                if (ch == 'c') committer = true;
            }
        } else if (starts(s, "--group=")) committer = s == "--group=committer";
        else rest.push_back(s);
    }
    LogOpts lo;
    Revs rv;
    Filters fl;
    long max_count = -1, skip = 0;
    bool reverse = false, topo = false;
    std::vector<std::string> path_args, extra;
    int rc = parse_log_args(*this, rest, lo, rv, fl, max_count, skip, reverse, topo, path_args, false, extra);
    if (rc >= 0) return rc;
    for (auto& p : path_args) {
        std::string r;
        if (repo_path(p, r) && !r.empty()) lo.paths.push_back(r);
    }
    if (!rv.any()) {
        if (unborn()) return 0;
        rv.push.push_back("HEAD");
    }
    std::map<std::string, std::vector<std::string>> by;
    walk_commits(*this, rv, fl, lo, max_count, skip, reverse, topo, [&](git_commit* cm) {
        const git_signature* s = committer ? git_commit_committer(cm) : git_commit_author(cm);
        std::string who = s->name;
        if (email) who += " <" + std::string(s->email) + ">";
        std::string subject, body;
        split_message(git_commit_message(cm) ? git_commit_message(cm) : "", subject, body);
        by[who].push_back(subject);
        return true;
    });
    std::vector<std::pair<std::string, std::vector<std::string>>> v(by.begin(), by.end());
    if (numbered)
        std::stable_sort(v.begin(), v.end(), [](const auto& x, const auto& y) { return x.second.size() > y.second.size(); });
    std::string out;
    for (auto& p : v) {
        if (summary) {
            char b[32];
            snprintf(b, sizeof b, "%6zu\t", p.second.size());
            out += b + p.first + "\n";
            continue;
        }
        out += p.first + " (" + std::to_string(p.second.size()) + "):\n";
        for (auto it = p.second.rbegin(); it != p.second.rend(); ++it) out += "      " + *it + "\n";
        out += "\n";
    }
    c.out += out;
    return 0;
}

// ── combined diffs ("diff --cc"), for files with conflicts ──
// Both sides of the merge (stages 2 and 3) against the work tree, as git's
// combine-diff.c shows them, quirks included.

namespace {

struct LostLine {
    std::string text;
    unsigned map;   // the parents that had it
};

struct SLine {
    unsigned flag = 0;               // bit k: not in parent k; then kMark, kNoPreDelete
    std::vector<LostLine> lost, plost;
};

const unsigned kAll = 3, kMark = 4, kNoPreDelete = 8;

struct CState {
    std::vector<SLine>* s;
    unsigned bit;
    size_t lno = 0;
    SLine* bucket = nullptr;
};

int cs_hunk(const git_diff_delta*, const git_diff_hunk* h, void* p) {
    CState* x = (CState*)p;
    size_t nb = (size_t)h->new_start;
    x->lno = nb;
    // Removed lines hang on the line after them.
    x->bucket = h->new_lines == 0 ? &(*x->s)[nb] : &(*x->s)[nb - 1];
    return 0;
}

int cs_line(const git_diff_delta*, const git_diff_hunk*, const git_diff_line* l, void* p) {
    CState* x = (CState*)p;
    if (!x->bucket) return 0;
    if (l->origin == GIT_DIFF_LINE_DELETION) {
        std::string t(l->content, l->content_len);
        if (!t.empty() && t.back() == '\n') t.pop_back();
        x->bucket->plost.push_back({t, x->bit});
    } else if (l->origin == GIT_DIFF_LINE_ADDITION) {
        if (x->lno >= 1 && x->lno <= x->s->size()) (*x->s)[x->lno - 1].flag |= x->bit;
        x->lno++;
    }
    return 0;
}

// git's coalesce_lines: one list of lost lines for all parents, by LCS.
void coalesce(std::vector<LostLine>& base, const std::vector<LostLine>& nw, unsigned bit) {
    if (nw.empty()) return;
    if (base.empty()) {
        base = nw;
        return;
    }
    enum { MATCH = 1, BASE, NEW };
    size_t B = base.size(), N = nw.size();
    std::vector<std::vector<int>> lcs(B + 1, std::vector<int>(N + 1, 0));
    std::vector<std::vector<char>> dir(B + 1, std::vector<char>(N + 1, 0));
    for (size_t j = 1; j <= N; j++) dir[0][j] = NEW;
    for (size_t i = 1; i <= B; i++) dir[i][0] = BASE;
    for (size_t i = 1; i <= B; i++)
        for (size_t j = 1; j <= N; j++) {
            if (base[i - 1].text == nw[j - 1].text) {
                lcs[i][j] = lcs[i - 1][j - 1] + 1;
                dir[i][j] = MATCH;
            } else if (lcs[i][j - 1] >= lcs[i - 1][j]) {
                lcs[i][j] = lcs[i][j - 1];
                dir[i][j] = NEW;
            } else {
                lcs[i][j] = lcs[i - 1][j];
                dir[i][j] = BASE;
            }
        }
    std::vector<LostLine> rev;
    size_t i = B, j = N;
    while (i || j) {
        if (dir[i][j] == MATCH) {
            LostLine l = base[i - 1];
            l.map |= bit;
            rev.push_back(l);
            i--;
            j--;
        } else if (dir[i][j] == NEW) {
            rev.push_back(nw[j - 1]);
            j--;
        } else {
            rev.push_back(base[i - 1]);
            i--;
        }
    }
    base.assign(rev.rbegin(), rev.rend());
}

std::vector<std::string> text_lines(const std::string& s) {
    std::vector<std::string> v;
    size_t i = 0;
    while (i < s.size()) {
        size_t nl = s.find('\n', i);
        if (nl == std::string::npos) {
            v.push_back(s.substr(i));
            break;
        }
        v.push_back(s.substr(i, nl - i));
        i = nl + 1;
    }
    return v;
}

size_t adjust_hunk_tail(const std::vector<SLine>& s, size_t hunk_begin, size_t i) {
    if (hunk_begin + 1 <= i && !(s[i - 1].flag & kAll)) --i;
    return i;
}

size_t find_next(const std::vector<SLine>& s, size_t i, size_t cnt, bool uninteresting) {
    while (i <= cnt) {
        bool m = s[i].flag & kMark;
        if (uninteresting ? !m : m) return i;
        i++;
    }
    return i;
}

bool give_context(std::vector<SLine>& s, size_t cnt, size_t context) {
    size_t i = find_next(s, 0, cnt, false);
    if (cnt < i) return false;
    while (i <= cnt) {
        size_t j = context < i ? i - context : 0;
        while (j < i) {
            if (!(s[j].flag & kMark)) s[j].flag |= kNoPreDelete;
            s[j++].flag |= kMark;
        }
        for (;;) {
            j = find_next(s, i, cnt, true);
            if (cnt < j) return true;
            size_t k = find_next(s, j, cnt, false);
            j = adjust_hunk_tail(s, i, j);
            if (k < j + context) {
                while (j < k) s[j++].flag |= kMark;
                i = k;
                continue;
            }
            i = k;
            k = j + context < cnt + 1 ? j + context : cnt + 1;
            while (j < k) s[j++].flag |= kMark;
            break;
        }
    }
    return true;
}

// Dense (--cc): a hunk where only one side differs from the result is dropped.
bool make_hunks(std::vector<SLine>& s, size_t cnt, size_t context) {
    for (size_t i = 0; i <= cnt; i++) {
        if ((s[i].flag & kAll) || !s[i].lost.empty()) s[i].flag |= kMark;
        else s[i].flag &= ~kMark;
    }
    size_t i = 0;
    while (i <= cnt) {
        while (i <= cnt && !(s[i].flag & kMark)) i++;
        if (cnt < i) break;
        size_t hunk_begin = i, j;
        for (j = i + 1; j <= cnt; j++) {
            if (!(s[j].flag & kMark)) {
                size_t la = adjust_hunk_tail(s, hunk_begin, j);
                la = la + context < cnt + 1 ? la + context : cnt + 1;
                bool contin = false;
                while (la && j <= --la)
                    if (s[la].flag & kMark) {
                        contin = true;
                        break;
                    }
                if (!contin) break;
                j = la;
            }
        }
        size_t hunk_end = j;
        unsigned same = 0;
        bool interesting = false;
        for (j = i; j < hunk_end && !interesting; j++) {
            unsigned d = s[j].flag & kAll;
            if (d) {
                if (!same) same = d;
                else if (same != d) {
                    interesting = true;
                    break;
                }
            }
            for (auto& l : s[j].lost) {
                if (interesting) break;
                if (!same) same = l.map;
                else if (same != l.map) interesting = true;
            }
        }
        if (!interesting && same != kAll)
            for (j = hunk_begin; j < hunk_end; j++) s[j].flag &= ~kMark;
        i = hunk_end;
    }
    return give_context(s, cnt, context);
}

}   // namespace

static std::string combined_diff(Git& g, git_index* idx, const std::string& path, const LogOpts& lo, uint32_t wt_mode) {
    const git_index_entry* side[2] = {git_index_get_bypath(idx, path.c_str(), 2), git_index_get_bypath(idx, path.c_str(), 3)};
    std::string result;
    std::string v = g.workdir == "/" ? "/" + path : g.workdir + "/" + path;
    bool deleted = !vfs::read_file(v, result);
    uint32_t mode = deleted ? 0 : (wt_mode ? wt_mode : side[0]->mode);
    size_t context = lo.context < 0 ? 0 : (size_t)lo.context;
    std::vector<std::string> R = text_lines(result);
    size_t cnt = R.size();
    std::vector<SLine> s(cnt + 1);
    std::vector<std::vector<size_t>> plno(2, std::vector<size_t>(cnt + 2, 1));
    bool mode_differs = false;
    for (int k = 0; k < 2; k++) {
        if (side[k]->mode != mode) mode_differs = true;
        if (deleted) continue;
        std::string blob;
        G<git_blob> b;
        if (git_blob_lookup(b.out(), g.repo, &side[k]->id) == 0)
            blob.assign((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
        git_diff_options o = GIT_DIFF_OPTIONS_INIT;
        o.context_lines = 0;
        o.interhunk_lines = 0;
        o.flags |= lo.ws;
        CState st{&s, 1u << k};
        git_diff_buffers(blob.data(), blob.size(), path.c_str(), result.data(), result.size(), path.c_str(), &o, nullptr,
                         nullptr, cs_hunk, cs_line, &st);
        for (auto& l : s) {
            coalesce(l.lost, l.plost, 1u << k);
            l.plost.clear();
        }
        size_t pp = 1;
        for (size_t j = 0; j <= cnt; j++) {
            plno[k][j] = pp;
            for (auto& l : s[j].lost)
                if (l.map & (1u << k)) pp++;
            if (j < cnt && !(s[j].flag & (1u << k))) pp++;
        }
        plno[k][cnt + 1] = pp;
    }
    bool show_hunks = !deleted && make_hunks(s, cnt, context);
    // The header, each line in the meta color when colored.
    std::string meta = g.color ? "\033[1m" : "", reset = g.color ? "\033[m" : "";
    std::string c_frag = g.color ? "\033[36m" : "", c_old = g.color ? "\033[31m" : "", c_new = g.color ? "\033[32m" : "";
    std::string out = meta + "diff --cc " + g.quote(path) + reset + "\n";
    std::string zero(7, '0');
    out += meta + "index " + g.abbrev(&side[0]->id) + "," + g.abbrev(&side[1]->id) + ".." + zero + reset + "\n";
    char m[32];
    if (mode_differs) {
        out += meta;
        if (deleted) out += "deleted file ";
        out += "mode ";
        for (int k = 0; k < 2; k++) {
            snprintf(m, sizeof m, "%s%06o", k ? "," : "", side[k]->mode);
            out += m;
        }
        if (mode) {
            snprintf(m, sizeof m, "..%06o", mode);
            out += m;
        }
        out += reset + "\n";
    }
    out += meta + "--- " + g.quote("a/" + path) + reset + "\n";
    out += meta + (deleted ? "+++ /dev/null" : "+++ " + g.quote("b/" + path)) + reset + "\n";
    if (!show_hunks) return out;
    // The hunks (git's dump_sline).
    size_t lno = 0;
    for (;;) {
        long comment = -1;
        while (lno <= cnt && !(s[lno].flag & kMark)) {
            if (lno < cnt && !R[lno].empty()) {
                unsigned char ch = (unsigned char)R[lno][0];
                if (isalpha(ch) || ch == '_' || ch == '$') comment = (long)lno;
            }
            lno++;
        }
        if (cnt < lno) break;
        size_t hunk_end;
        for (hunk_end = lno + 1; hunk_end <= cnt; hunk_end++)
            if (!(s[hunk_end].flag & kMark)) break;
        size_t rlines = hunk_end - lno;
        if (cnt < hunk_end) rlines--;
        size_t null_context = 0;
        if (!context) {
            for (size_t j = lno; j < hunk_end; j++)
                if (!(s[j].flag & kAll)) null_context++;
            rlines -= null_context;
        }
        out += c_frag + "@@@";
        for (int k = 0; k < 2; k++)
            out += " -" + std::to_string(plno[k][lno]) + "," + std::to_string(plno[k][hunk_end] - plno[k][lno] - null_context);
        out += " +" + std::to_string(lno + 1) + "," + std::to_string(rlines) + " @@@";
        if (comment >= 0) {
            // git shows at most 40 characters, and one fewer than it means to.
            const std::string& hc = R[comment];
            size_t end = 0;
            for (size_t i = 0; i < 40 && i < hc.size(); i++)
                if (!isspace((unsigned char)hc[i])) end = i;
            if (end) out += reset + " " + reset + hc.substr(0, end);
        }
        out += reset + "\n";
        while (lno < hunk_end) {
            SLine& sl = s[lno++];
            if (!(sl.flag & kNoPreDelete))
                for (auto& l : sl.lost) {
                    out += c_old;
                    for (int k = 0; k < 2; k++) out += (l.map & (1u << k)) ? '-' : ' ';
                    out += l.text + reset + "\n";
                }
            if (cnt < lno) break;
            if (!(sl.flag & kAll) && !context) continue;
            if (sl.flag & kAll) out += c_new;
            for (int k = 0; k < 2; k++) out += (sl.flag & (1u << k)) ? '+' : ' ';
            out += R[lno - 1] + reset + "\n";
        }
    }
    return out;
}

int Git::cmd_diff(std::vector<std::string> a) {
    LogOpts lo;
    lo.patch = true;
    bool cached = false, quiet = false, exit_code = false, no_index = false, reverse = false;
    int ustage = -1;   // --base, --ours, --theirs: the stage unmerged paths are compared with
    bool dashdash = false;
    std::vector<std::string> revs, paths;
    bool explicit_out = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        if (dashdash) {
            paths.push_back(s);
            continue;
        }
        if (s == "--") dashdash = true;
        else if (s == "--cached" || s == "--staged") cached = true;
        else if (s == "--quiet") { quiet = true; exit_code = true; }
        else if (s == "--exit-code") exit_code = true;
        else if (s == "--no-index") no_index = true;
        else if (s == "-R") reverse = true;
        else if (s == "--base" || s == "-1") ustage = 1;
        else if (s == "--ours" || s == "-2") ustage = 2;
        else if (s == "--theirs" || s == "-3") ustage = 3;
        else if (s == "--stat" || starts(s, "--stat=")) { lo.stat = true; explicit_out = true; }
        else if (s == "--shortstat") { lo.shortstat = true; explicit_out = true; }
        else if (s == "--numstat") { lo.numstat = true; explicit_out = true; }
        else if (s == "--name-only") { lo.name_only = true; explicit_out = true; }
        else if (s == "--name-status") { lo.name_status = true; explicit_out = true; }
        else if (s == "--summary") { lo.summary = true; explicit_out = true; }
        else if (s == "--raw") { lo.raw = true; explicit_out = true; }
        else if (s == "-p" || s == "-u" || s == "--patch") lo.no_patch = false, explicit_out = explicit_out;
        else if (s == "--patch-with-stat") { lo.stat = true; }
        else if (s == "-s" || s == "--no-patch") { lo.patch = false; explicit_out = true; }
        else if (starts(s, "-U") && s.size() > 2) lo.context = atoi(s.c_str() + 2);
        else if (starts(s, "--unified=")) lo.context = atoi(s.c_str() + 10);
        else if (s == "-w" || s == "--ignore-all-space") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE;
        else if (s == "-b" || s == "--ignore-space-change") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE_CHANGE;
        else if (s == "--ignore-space-at-eol") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE_EOL;
        else if (s == "--ignore-blank-lines") lo.ws |= GIT_DIFF_IGNORE_BLANK_LINES;
        else if (s == "-M" || starts(s, "--find-renames") || starts(s, "-M")) lo.find_renames = true;
        else if (s == "--no-renames") lo.find_renames = false;
        else if (s == "--full-index") lo.full_index = true;
        else if (s == "--binary") lo.binary = true;
        else if (s == "--color" || s == "--color=always") color = true;
        else if (s == "--no-color" || starts(s, "--color=")) color = false;
        else if (s == "--no-ext-diff" || s == "--minimal" || s == "--patience" || s == "--histogram" ||
                 starts(s, "--diff-algorithm") || s == "--no-textconv" || s == "--text" ||
                 s == "-a" || starts(s, "--word-diff") || starts(s, "--relative") || s == "--ita-invisible-in-index" ||
                 s == "--check")
            ;
        else if (starts(s, "--src-prefix=")) lo.src_prefix = s.substr(13);
        else if (starts(s, "--dst-prefix=")) lo.dst_prefix = s.substr(13);
        else if (s == "--no-prefix") lo.src_prefix = lo.dst_prefix = "";
        else if (s == "--default-prefix") { lo.src_prefix = "a/"; lo.dst_prefix = "b/"; }
        else if (std::string fv; take_value(a, i, "", "--diff-filter", fv)) lo.diff_filter = fv;
        else if (s == "--ignore-submodules") lo.ignore_sub = 3;
        else if (starts(s, "--ignore-submodules=")) {
            std::string v = s.substr(20);
            lo.ignore_sub = v == "none" ? 0 : v == "untracked" ? 1 : v == "dirty" ? 2 : v == "all" ? 3 : -1;
            if (lo.ignore_sub < 0) return fatal("bad --ignore-submodules argument: " + v);
        } else if (s == "--submodule" || s == "--submodule=log") lo.submodule = 1;
        else if (s == "--submodule=short") lo.submodule = 0;
        else if (s == "--submodule=diff") lo.submodule = 2;
        else if (starts(s, "--submodule=")) return fatal("Failed to parse --submodule option parameter: '" + s.substr(12) + "'");
        else if (!s.empty() && s[0] == '-' && s.size() > 1) {
            return fatal("invalid option: " + s);
        } else revs.push_back(s);
    }
    if (explicit_out && !std::count(a.begin(), a.end(), "-p") && !std::count(a.begin(), a.end(), "--patch") &&
        !std::count(a.begin(), a.end(), "--patch-with-stat"))
        lo.patch = false;
    if (!no_index && revs.size() == 2) {
        // Outside a repository, two paths: as --no-index.
        git_repository* r = nullptr;
        if (git_repository_open_ext(&r, gp(cwd).c_str(), 0, nullptr) == 0) git_repository_free(r);
        else no_index = true;
    }
    if (no_index) {
        if (revs.size() != 2) {
            c.err += "usage: git diff --no-index [<options>] <path> <path>\n";
            return 129;
        }
        std::string d1, d2;
        std::string v1 = vfs::normalize(cwd, revs[0]), v2 = vfs::normalize(cwd, revs[1]);
        if (!vfs::read_file(v1, d1)) return error("Could not access '" + revs[0] + "'");
        if (!vfs::read_file(v2, d2)) return error("Could not access '" + revs[1] + "'");
        git_diff_options o = GIT_DIFF_OPTIONS_INIT;
        diff_options(o, lo);
        G<git_patch> p;
        std::string n1 = revs[0], n2 = revs[1];
        if (git_patch_from_buffers(p.out(), d1.data(), d1.size(), n1.c_str(), d2.data(), d2.size(), n2.c_str(), &o) < 0)
            return gfail();
        size_t ctx = 0, add = 0, del = 0;
        git_patch_line_stats(&ctx, &add, &del, p.get());
        bool differ = d1 != d2;
        if (quiet) return differ ? 1 : 0;
        if (lo.stat || lo.numstat || lo.shortstat || lo.name_only || lo.name_status) {
            FileStat f;
            f.old_path = n1;
            f.new_path = n2;
            f.added = add;
            f.deleted = del;
            std::vector<FileStat> fs;
            if (differ) fs.push_back(f);
            if (lo.numstat) c.out += numstat_text(fs);
            if (lo.stat) c.out += stat_text(fs);
            if (lo.shortstat && differ) c.out += shortstat_text(fs);
            if (lo.name_only || lo.name_status) c.out += name_status_text(fs, lo.name_status);
        }
        if (lo.patch && differ) {
            std::string out;
            git_patch_print(p.get(), print_line, &out);
            // git diff --no-index names the files as given, without index ids.
            std::vector<std::string> ls = split(out, '\n');
            std::string fixed;
            for (size_t k = 0; k < ls.size(); k++) {
                if (k == ls.size() - 1 && ls[k].empty()) break;
                if (starts(ls[k], "index ") && k < 3) {
                    char b[96];
                    G<git_odb> none;
                    git_oid i1, i2;
                    git_odb_hash(&i1, d1.data(), d1.size(), GIT_OBJECT_BLOB);
                    git_odb_hash(&i2, d2.data(), d2.size(), GIT_OBJECT_BLOB);
                    snprintf(b, sizeof b, "index %.7s..%.7s 100644", hex(&i1).c_str(), hex(&i2).c_str());
                    fixed += std::string(b) + "\n";
                    continue;
                }
                fixed += ls[k] + "\n";
            }
            c.out += fixed;
        }
        return differ ? 1 : 0;
    }
    if (!open(false)) return 128;
    for (auto& p : paths) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        if (!r.empty()) lo.paths.push_back(r);
    }
    // Revisions vs paths, as git tells them apart.
    std::vector<std::string> real_revs;
    for (auto& r : revs) {
        size_t dots = r.find("..");
        if (dots != std::string::npos) {
            real_revs.push_back(r);
            continue;
        }
        G<git_object> o(rev(r));
        if (o) {
            real_revs.push_back(r);
            continue;
        }
        std::string rp;
        if (!dashdash && repo_path(r, rp, true) && vfs::exists(vfs::normalize(cwd, r))) {
            if (!rp.empty()) lo.paths.push_back(rp);
            continue;
        }
        return fatal("ambiguous argument '" + r +
                     "': unknown revision or path not in the working tree.\n"
                     "Use '--' to separate paths from revisions, like this:\n"
                     "'git <command> [<revision>...] -- [<file>...]'");
    }
    git_diff_options o = GIT_DIFF_OPTIONS_INIT;
    lo.workdir_side = !cached && (real_revs.size() == 0 || (real_revs.size() == 1 && real_revs[0].find("..") == std::string::npos));
    if (reverse) {
        std::swap(lo.src_prefix, lo.dst_prefix);
        lo.workdir_side = false;
    }
    diff_options(o, lo);
    if (reverse) o.flags |= GIT_DIFF_REVERSE;
    Specs sp;
    sp.v = lo.paths;
    if (!sp.empty()) o.pathspec = sp.arr();
    G<git_diff> d;
    auto tree_of = [&](const std::string& spec, G<git_tree>& out) -> bool {
        G<git_object> t(rev(spec, GIT_OBJECT_TREE));
        if (!t) {
            fatal("bad revision '" + spec + "'");
            return false;
        }
        out = G<git_tree>((git_tree*)t.release());
        return true;
    };
    int r = 0;
    if (real_revs.size() == 1 && real_revs[0].find("..") != std::string::npos) {
        std::string s = real_revs[0];
        size_t dots = s.find("..");
        bool three = s.compare(dots, 3, "...") == 0;
        std::string l = s.substr(0, dots), rr = s.substr(dots + (three ? 3 : 2));
        real_revs = {l.empty() ? "HEAD" : l, rr.empty() ? "HEAD" : rr};
        if (three) {
            G<git_object> lo_(rev(real_revs[0], GIT_OBJECT_COMMIT)), ro(rev(real_revs[1], GIT_OBJECT_COMMIT));
            git_oid base;
            if (!lo_ || !ro || git_merge_base(&base, repo, git_object_id(lo_.get()), git_object_id(ro.get())) < 0)
                return fatal(s + ": no merge base");
            real_revs[0] = hex(&base);
        }
    }
    if (real_revs.empty() && !cached && workdir.empty()) return fatal("this operation must be run in a work tree");
    // Paths with conflicts: git shows each once, as "Unmerged" (in a patch
    // of the work tree, the combined diff of both sides when it has both),
    // and diffs the rest as if those paths held one of their stages.
    G<git_index> idx;
    git_repository_index(idx.out(), repo);
    bool conflicts = real_revs.size() < 2 && idx && git_index_has_conflicts(idx.get());
    std::vector<UnmergedPath> um;
    std::vector<std::string> combined;
    G<git_index> tmp;
    if (conflicts) {
        bool to_workdir = real_revs.empty() && !cached;
        bool combine = to_workdir && ustage < 0 && lo.patch && !lo.raw && !lo.name_only && !lo.name_status;
        int want = ustage < 0 ? 2 : ustage;
        G<git_tree> ct;
        if (cached) {
            if (!real_revs.empty()) {
                if (!tree_of(real_revs[0], ct)) return 128;
            } else if (!unborn()) {
                tree_of("HEAD", ct);
            }
        }
        G<git_pathspec> ps;
        if (!sp.empty()) {
            git_strarray arr = sp.arr();
            git_pathspec_new(ps.out(), &arr);
        }
        git_index_new(tmp.out());
        auto add_as = [&](const git_index_entry* src) {
            git_index_entry e = *src;
            e.flags &= ~GIT_INDEX_ENTRY_STAGEMASK;
            git_index_add(tmp.get(), &e);
        };
        size_t ne = git_index_entrycount(idx.get());
        for (size_t k = 0; k < ne;) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), k);
            if (!GIT_INDEX_ENTRY_STAGE(e)) {
                git_index_add(tmp.get(), e);
                k++;
                continue;
            }
            std::string p = e->path;
            const git_index_entry* st[4] = {nullptr, nullptr, nullptr, nullptr};
            for (; k < ne; k++) {
                const git_index_entry* x = git_index_get_byindex(idx.get(), k);
                if (p != x->path) break;
                st[GIT_INDEX_ENTRY_STAGE(x) & 3] = x;
            }
            bool matched = !ps || git_pathspec_matches_path(ps.get(), 0, p.c_str());
            const git_index_entry* any = st[2] ? st[2] : st[3] ? st[3] : st[1];
            if (to_workdir) {
                if (combine && st[2] && st[3]) {
                    if (matched) combined.push_back(p);
                    continue;
                }
                UnmergedPath u;
                u.path = p;
                std::string v = workdir == "/" ? "/" + p : workdir + "/" + p;
                u.new_mode = vfs::exists(v) && any ? any->mode : 0;
                if (matched) um.push_back(u);
                if (st[want]) add_as(st[want]);
            } else if (cached) {
                UnmergedPath u;
                u.path = p;
                G<git_tree_entry> te;
                if (ct && git_tree_entry_bypath(te.out(), ct.get(), p.c_str()) == 0) {
                    u.old_mode = git_tree_entry_filemode(te.get());
                    u.old_id = *git_tree_entry_id(te.get());
                    git_index_entry ie{};
                    ie.path = p.c_str();
                    ie.mode = u.old_mode;
                    ie.id = u.old_id;
                    git_index_add(tmp.get(), &ie);
                }
                if (matched) um.push_back(u);
            } else if (any) {
                add_as(any);
            }
        }
    }
    git_index* use = conflicts ? tmp.get() : idx.get();
    if (real_revs.size() >= 2) {
        G<git_tree> t1, t2;
        if (!tree_of(real_revs[0], t1) || !tree_of(real_revs[1], t2)) return 128;
        r = git_diff_tree_to_tree(d.out(), repo, t1.get(), t2.get(), &o);
    } else if (cached) {
        G<git_tree> t;
        if (!real_revs.empty()) {
            if (!tree_of(real_revs[0], t)) return 128;
        } else if (!unborn()) {
            tree_of("HEAD", t);
        }
        r = git_diff_tree_to_index(d.out(), repo, t.get(), use, &o);
    } else if (real_revs.size() == 1) {
        G<git_tree> t;
        if (!tree_of(real_revs[0], t)) return 128;
        if (!conflicts) {
            r = git_diff_tree_to_workdir_with_index(d.out(), repo, t.get(), &o);
        } else {
            G<git_diff> d2;
            r = git_diff_tree_to_index(d.out(), repo, t.get(), use, &o);
            if (r == 0) r = git_diff_index_to_workdir(d2.out(), repo, use, &o);
            if (r == 0) r = git_diff_merge(d.get(), d2.get());
        }
    } else {
        r = git_diff_index_to_workdir(d.out(), repo, use, &o);
    }
    if (r < 0) return gfail();
    if (lo.find_renames && (real_revs.size() >= 2 || cached || real_revs.size() == 1)) {
        git_diff_find_options fo = GIT_DIFF_FIND_OPTIONS_INIT;
        fo.flags = GIT_DIFF_FIND_RENAMES;
        git_diff_find_similar(d.get(), &fo);
    }
    // A file whose stat changed but whose content didn't is not a change.
    size_t n = um.size() + combined.size();
    for (size_t k = 0; k < git_diff_num_deltas(d.get()); k++) {
        const git_diff_delta* dl = git_diff_get_delta(d.get(), k);
        if (dl->status != GIT_DELTA_UNMODIFIED) n++;
    }
    if (quiet) return n ? 1 : 0;
    if (!um.empty() && real_revs.empty() && !cached && lo.find_renames) {
        // git's rename detection takes an unmerged file still in the work
        // tree for a new one, and so names its blob, when any file is gone.
        bool gone = false;
        for (size_t k = 0; k < git_diff_num_deltas(d.get()); k++)
            if (git_diff_get_delta(d.get(), k)->status == GIT_DELTA_DELETED) gone = true;
        for (auto& u : um) {
            std::string data;
            if (gone && u.new_mode && vfs::read_file(workdir == "/" ? "/" + u.path : workdir + "/" + u.path, data))
                git_odb_hash(&u.new_id, data.data(), data.size(), GIT_OBJECT_BLOB);
        }
    }
    for (auto& p : combined) c.out += combined_diff(*this, idx.get(), p, lo, 0);
    if (!cached && real_revs.size() < 2) {
        raw_worktree = real_revs.empty() ? 1 : 2;
        raw_index = use;
    }
    c.out += diff_output(d.get(), lo, &um);
    raw_worktree = 0;
    raw_index = nullptr;
    return exit_code && n ? 1 : 0;
}

int Git::cmd_blame(std::vector<std::string> a) {
    if (!open()) return 128;
    bool show_email = false, suppress = false, long_sha = false, porcelain = false, line_porcelain = false,
         show_number = false, show_name = false;
    std::string range, revspec, file;
    std::vector<std::string> args;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash) { args.push_back(s); continue; }
        if (s == "--") dashdash = true;
        else if (s == "-e" || s == "--show-email") show_email = true;
        else if (s == "-s") suppress = true;
        else if (s == "-l") long_sha = true;
        else if (s == "-p" || s == "--porcelain") porcelain = true;
        else if (s == "--line-porcelain") { porcelain = true; line_porcelain = true; }
        else if (s == "-n" || s == "--show-number") show_number = true;
        else if (s == "-f" || s == "--show-name") show_name = true;
        else if (take_value(a, i, "-L", "", v)) range = v;
        else if (s == "-w" || s == "-M" || s == "-C" || s == "--root" || s == "-t" || s == "-c" || starts(s, "-M") ||
                 starts(s, "-C") || s == "--incremental" || starts(s, "--date"))
            ;
        else if (!s.empty() && s[0] == '-') return fatal("unknown option: " + s);
        else args.push_back(s);
    }
    if (args.size() == 1) file = args[0];
    else if (args.size() == 2) { revspec = args[0]; file = args[1]; }
    else {
        c.err += "usage: git blame [<options>] [<rev-opts>] [<rev>] [--] <file>\n";
        return 129;
    }
    std::string rp;
    if (!repo_path(file, rp)) return 128;
    git_blame_options bo = GIT_BLAME_OPTIONS_INIT;
    G<git_object> newest;
    if (!revspec.empty()) {
        newest = G<git_object>(rev(revspec, GIT_OBJECT_COMMIT));
        if (!newest) return fatal("bad revision '" + revspec + "'");
        bo.newest_commit = *git_object_id(newest.get());
    }
    G<git_blame> bl;
    if (git_blame_file(bl.out(), repo, rp.c_str(), &bo) < 0) {
        if (revspec.empty() && !vfs::exists(vfs::normalize(cwd, file)))
            return fatal("cannot stat path '" + file + "': No such file or directory");
        return fatal("no such path '" + rp + "' in " + (revspec.empty() ? "HEAD" : revspec));
    }
    std::string content;
    if (revspec.empty()) {
        vfs::read_file(vfs::normalize(cwd, file), content);
        G<git_blame> b2;
        if (git_blame_buffer(b2.out(), bl.get(), content.data(), content.size()) == 0) bl = std::move(b2);
    } else {
        G<git_object> blob;
        std::string spec = revspec + ":" + rp;
        blob = G<git_object>(rev(spec, GIT_OBJECT_BLOB));
        if (blob) content.assign((const char*)git_blob_rawcontent((git_blob*)blob.get()), (size_t)git_blob_rawsize((git_blob*)blob.get()));
    }
    std::vector<std::string> lines = split(content, '\n');
    if (!lines.empty() && lines.back().empty()) lines.pop_back();
    size_t from = 1, to = lines.size();
    if (!range.empty()) {
        size_t comma = range.find(',');
        from = (size_t)std::max(1L, atol(range.substr(0, comma).c_str()));
        if (comma != std::string::npos) {
            std::string e = range.substr(comma + 1);
            if (!e.empty() && e[0] == '+') to = from + atol(e.c_str() + 1) - 1;
            else to = (size_t)atol(e.c_str());
        }
        if (from > lines.size()) return fatal("file " + file + " has only " + std::to_string(lines.size()) + " lines");
        to = std::min(to, lines.size());
    }
    struct L {
        std::string sha, author, mail, date;
        int64_t time;
        int off;
        size_t orig_line;
        bool boundary, uncommitted;
        std::string path;
        const git_blame_hunk* hunk;
    };
    std::vector<L> ls;
    size_t max_author = 0;
    std::map<std::string, G<git_commit>> commits;
    for (size_t ln = from; ln <= to; ln++) {
        const git_blame_hunk* h = git_blame_get_hunk_byline(bl.get(), ln);
        L l{};
        l.hunk = h;
        if (!h) continue;
        l.uncommitted = git_oid_is_zero(&h->final_commit_id);
        l.sha = hex(&h->final_commit_id);
        l.boundary = h->boundary;
        l.orig_line = h->orig_start_line_number + (ln - h->final_start_line_number);
        l.path = h->orig_path ? h->orig_path : rp;
        const git_signature* s = h->final_signature;
        if (l.uncommitted || !s) {
            l.author = "Not Committed Yet";
            l.mail = "not.committed.yet";
            int64_t now = (int64_t)time(nullptr);
            struct tm tmv;
            int lo2 = 0;
            broken_down(now, false, tmv, lo2);
            l.time = now;
            l.off = lo2 / 60;
        } else {
            l.author = s->name;
            l.mail = s->email;
            l.time = (int64_t)s->when.time;
            l.off = s->when.offset;
        }
        git_time gt;
        gt.time = (git_time_t)l.time;
        gt.offset = l.off;
        gt.sign = l.off < 0 ? '-' : '+';
        l.date = date(gt, "iso");
        max_author = std::max(max_author, utf8_width(show_email ? "<" + l.mail + ">" : l.author));
        ls.push_back(l);
    }
    std::string out;
    if (porcelain) {
        std::set<std::string> seen;
        for (size_t k = 0; k < ls.size(); k++) {
            const L& l = ls[k];
            size_t ln = from + k;
            out += l.sha + " " + std::to_string(l.orig_line) + " " + std::to_string(ln);
            bool first_of_hunk = k == 0 || ls[k - 1].hunk != l.hunk;
            if (first_of_hunk) out += " " + std::to_string(l.hunk->lines_in_hunk - (ln - l.hunk->final_start_line_number));
            out += "\n";
            if (line_porcelain || !seen.count(l.sha)) {
                seen.insert(l.sha);
                G<git_commit> cm;
                std::string summary;
                const git_signature* co = nullptr;
                if (!l.uncommitted && git_commit_lookup(cm.out(), repo, &l.hunk->final_commit_id) == 0) {
                    co = git_commit_committer(cm.get());
                    summary = git_commit_summary(cm.get()) ? git_commit_summary(cm.get()) : "";
                }
                std::string tz = l.off < 0 ? "-" : "+";
                char z[8];
                snprintf(z, sizeof z, "%02d%02d", std::abs(l.off) / 60, std::abs(l.off) % 60);
                out += "author " + l.author + "\nauthor-mail <" + l.mail + ">\nauthor-time " + std::to_string(l.time) +
                       "\nauthor-tz " + tz + z + "\n";
                if (co) {
                    int co_off = co->when.offset;
                    char z2[8];
                    snprintf(z2, sizeof z2, "%02d%02d", std::abs(co_off) / 60, std::abs(co_off) % 60);
                    out += "committer " + std::string(co->name) + "\ncommitter-mail <" + co->email + ">\ncommitter-time " +
                           std::to_string((long long)co->when.time) + "\ncommitter-tz " + (co_off < 0 ? "-" : "+") + z2 + "\n";
                } else {
                    out += "committer Not Committed Yet\ncommitter-mail <not.committed.yet>\ncommitter-time " +
                           std::to_string(l.time) + "\ncommitter-tz " + tz + z + "\n";
                }
                out += "summary " + (l.uncommitted ? std::string("Version of ") + rp + " from " + rp : summary) + "\n";
                if (l.boundary) out += "boundary\n";
                out += "filename " + l.path + "\n";
            }
            out += "\t" + lines[ln - 1] + "\n";
        }
        c.out += out;
        return 0;
    }
    size_t numw = std::to_string(to).size(), origw = 0;
    bool any_path_diff = show_name;
    for (auto& l : ls) {
        origw = std::max(origw, std::to_string(l.orig_line).size());
        if (l.path != rp) any_path_diff = true;
    }
    size_t pathw = 0;
    if (any_path_diff)
        for (auto& l : ls) pathw = std::max(pathw, l.path.size());
    for (size_t k = 0; k < ls.size(); k++) {
        const L& l = ls[k];
        size_t ln = from + k;
        std::string id;
        if (long_sha) id = l.boundary ? "^" + l.sha.substr(0, 39) : l.sha;
        else if (l.uncommitted) id = std::string(8, '0');
        else if (l.boundary) id = "^" + abbrev(&l.hunk->final_commit_id, 7);
        else id = abbrev(&l.hunk->final_commit_id, 8);
        out += id;
        if (any_path_diff) {
            std::string p = l.path;
            out += " " + p + std::string(pathw - p.size(), ' ');
        }
        if (show_number) {
            char b[32];
            snprintf(b, sizeof b, " %*zu", (int)origw, l.orig_line);
            out += b;
        }
        char nb[32];
        snprintf(nb, sizeof nb, "%*zu", (int)numw, ln);
        if (suppress) {
            out += std::string(" ") + nb + ") " + lines[ln - 1] + "\n";
            continue;
        }
        std::string who = show_email ? "<" + l.mail + ">" : l.author;
        out += " (" + who + std::string(max_author - utf8_width(who), ' ') + " " + l.date + " " + nb + ") " +
               lines[ln - 1] + "\n";
    }
    c.out += out;
    return 0;
}

int Git::cmd_reflog(std::vector<std::string> a) {
    if (!open(false)) return 128;
    std::string sub = "show";
    if (!a.empty() && (a[0] == "show" || a[0] == "expire" || a[0] == "delete" || a[0] == "exists")) {
        sub = a[0];
        a.erase(a.begin());
    }
    if (sub == "expire") return reflog_expire_cmd(*this, a);
    if (sub == "delete") return reflog_delete_cmd(*this, a);
    // git reflog show is git log -g --abbrev-commit --pretty=oneline: with
    // a format of its own, git log prints it.
    if (sub == "show")
        for (auto& s : a)
            if (starts(s, "--format=") || starts(s, "--pretty=")) {
                std::vector<std::string> la = {"-g", "--abbrev-commit"};
                la.insert(la.end(), a.begin(), a.end());
                return cmd_log(la, false);
            }
    std::string ref = "HEAD";
    long max = -1;
    std::string fmt;
    for (size_t i = 0; i < a.size(); i++) {
        std::string v;
        if (take_value(a, i, "-n", "--max-count", v)) max = atol(v.c_str());
        else if (a[i].size() > 1 && a[i][0] == '-' && isdigit((unsigned char)a[i][1])) max = atol(a[i].c_str() + 1);
        else if (starts(a[i], "--format=") || starts(a[i], "--pretty=")) fmt = a[i].substr(a[i].find('=') + 1);
        else if (a[i] == "--all" || a[i] == "--oneline") {}
        else if (!a[i].empty() && a[i][0] != '-') ref = a[i];
    }
    if (sub == "exists") {
        G<git_reflog> rl;
        return git_reflog_read(rl.out(), repo, ref.c_str()) == 0 && git_reflog_entrycount(rl.get()) ? 0 : 1;
    }
    std::string full = ref;
    if (ref != "HEAD" && !starts(ref, "refs/")) {
        G<git_reference> r;
        if (git_reference_dwim(r.out(), repo, ref.c_str()) == 0) full = git_reference_name(r.get());
    }
    G<git_reflog> rl;
    if (git_reflog_read(rl.out(), repo, full.c_str()) < 0) return gfail();
    std::string out;
    size_t n = git_reflog_entrycount(rl.get());
    LogOpts lo;
    for (size_t i = 0; i < n && (max < 0 || (long)i < max); i++) {
        const git_reflog_entry* e = git_reflog_entry_byindex(rl.get(), i);
        const char* m = git_reflog_entry_message(e);
        std::string msg = m ? m : "";
        while (!msg.empty() && msg.back() == '\n') msg.pop_back();
        out += abbrev(git_reflog_entry_id_new(e), 7) + " " + ref + "@{" + std::to_string(i) + "}: " + msg + "\n";
    }
    c.out += out;
    return 0;
}

namespace {
// Which references describe may name a commit after, as git picks them:
// tags, and with --all every reference; with --match or --exclude only
// tags, branches and remote-tracking branches, by their short names. A
// name that matches an --exclude is dropped, and with --match one must
// match.
struct DescribeRefs {
    bool all = false;
    std::vector<std::string> match, exclude;
};

int describe_ref_filter(const char* ref, void* payload) {
    const DescribeRefs& f = *static_cast<const DescribeRefs*>(payload);
    std::string r = ref, name;
    if (starts(r, "refs/tags/")) name = r.substr(10);
    else if (!f.all) return 0;
    else if (f.match.empty() && f.exclude.empty()) return 1;
    else if (starts(r, "refs/heads/")) name = r.substr(11);
    else if (starts(r, "refs/remotes/")) name = r.substr(13);
    else return 0;
    for (auto& x : f.exclude)
        if (wildmatch(x.c_str(), name.c_str(), 0) == 0) return 0;
    if (f.match.empty()) return 1;
    for (auto& m : f.match)
        if (wildmatch(m.c_str(), name.c_str(), 0) == 0) return 1;
    return 0;
}
} // namespace

int Git::cmd_describe(std::vector<std::string> a) {
    if (!open(false)) return 128;
    git_describe_options o = GIT_DESCRIBE_OPTIONS_INIT;
    git_describe_format_options fo = GIT_DESCRIBE_FORMAT_OPTIONS_INIT;
    std::string dirty_mark;
    bool dirty = false, exact = false;
    DescribeRefs refs;
    std::vector<std::string> revs;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (s == "--tags") o.describe_strategy = GIT_DESCRIBE_TAGS;
        else if (s == "--all") o.describe_strategy = GIT_DESCRIBE_ALL;
        else if (s == "--always") o.show_commit_oid_as_fallback = 1;
        else if (s == "--long") fo.always_use_long_format = 1;
        else if (starts(s, "--abbrev=")) fo.abbreviated_size = (unsigned)atoi(s.c_str() + 9);
        else if (s == "--dirty") { dirty = true; dirty_mark = "-dirty"; }
        else if (starts(s, "--dirty=")) { dirty = true; dirty_mark = s.substr(8); }
        else if (s == "--exact-match") { exact = true; o.max_candidates_tags = 0; }
        else if (take_value(a, i, "", "--match", v)) refs.match.push_back(v);
        else if (s == "--no-match") refs.match.clear();
        else if (take_value(a, i, "", "--exclude", v)) refs.exclude.push_back(v);
        else if (s == "--no-exclude") refs.exclude.clear();
        else if (take_value(a, i, "", "--candidates", v)) o.max_candidates_tags = (unsigned)atoi(v.c_str());
        else if (s == "--first-parent") o.only_follow_first_parent = 1;
        else if (s == "--contains") {}
        else revs.push_back(s);
    }
    refs.all = o.describe_strategy == GIT_DESCRIBE_ALL;
    o.ref_filter = describe_ref_filter;
    o.ref_filter_payload = &refs;
    if (!dirty_mark.empty()) fo.dirty_suffix = dirty_mark.c_str();
    if (revs.empty()) revs.push_back("HEAD");
    std::string out;
    for (auto& r : revs) {
        G<git_describe_result> res;
        int rc;
        if (dirty && r == "HEAD") {
            rc = git_describe_workdir(res.out(), repo, &o);
        } else {
            G<git_object> obj(rev(r, GIT_OBJECT_COMMIT));
            if (!obj) return fatal("Not a valid object name " + r);
            rc = git_describe_commit(res.out(), obj.get(), &o);
        }
        if (rc < 0) {
            std::string e = lasterr();
            G<git_object> obj(rev(r, GIT_OBJECT_COMMIT));
            std::string id = obj ? hex(git_object_id(obj.get())) : r;
            if (exact) return fatal("no tag exactly matches '" + id + "'");
            if (e.find("no reference found") != std::string::npos)
                return fatal("No names found, cannot describe anything.");
            if (e.find("no annotated tags") != std::string::npos)
                return fatal("No annotated tags can describe '" + id +
                             "'.\nHowever, there were unannotated tags: try --tags.");
            if (e.find("no tags can describe") != std::string::npos)
                return fatal("No tags can describe '" + id + "'.\nTry --always, or create some tags.");
            return fatal(e);
        }
        Buf b;
        if (git_describe_format(&b.b, res.get(), &fo) < 0) return gfail();
        out += b.str() + "\n";
    }
    c.out += out;
    return 0;
}

int Git::cmd_grep(std::vector<std::string> a) {
    bool line_num = false, icase = false, word = false, invert = false, files_with = false, files_without = false,
         count = false, extended = false, fixed = false, quiet = false, only = false, no_name = false, cached = false,
         untracked = false, no_index = false, full_name = false, nul = false, heading = false, break_ = false,
         ignore_binary = false, show_col = false;
    std::vector<std::string> pats, revs, paths;
    bool dashdash = false;
    int max_count = -1;
    int after = 0, before = 0;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash) { paths.push_back(s); continue; }
        if (s == "--") { dashdash = true; continue; }
        if (take_value(a, i, "-e", "", v)) { pats.push_back(v); continue; }
        if (take_value(a, i, "-m", "--max-count", v)) { max_count = atoi(v.c_str()); continue; }
        if (take_value(a, i, "-A", "--after-context", v)) { after = atoi(v.c_str()); continue; }
        if (take_value(a, i, "-B", "--before-context", v)) { before = atoi(v.c_str()); continue; }
        if (take_value(a, i, "-C", "--context", v)) { after = before = atoi(v.c_str()); continue; }
        if (s == "--line-number") line_num = true;
        else if (s == "--ignore-case") icase = true;
        else if (s == "--word-regexp") word = true;
        else if (s == "--invert-match") invert = true;
        else if (s == "--files-with-matches" || s == "--name-only") files_with = true;
        else if (s == "--files-without-match") files_without = true;
        else if (s == "--count") count = true;
        else if (s == "--extended-regexp" || s == "--perl-regexp") extended = true;
        else if (s == "--basic-regexp") extended = false;
        else if (s == "--fixed-strings") fixed = true;
        else if (s == "--quiet") quiet = true;
        else if (s == "--only-matching") only = true;
        else if (s == "--cached") cached = true;
        else if (s == "--untracked") untracked = true;
        else if (s == "--no-index") no_index = true;
        else if (s == "--full-name") full_name = true;
        else if (s == "--null") nul = true;
        else if (s == "--heading") heading = true;
        else if (s == "--break") break_ = true;
        else if (s == "--column") show_col = true;
        else if (s == "--no-color" || starts(s, "--color") || s == "--recurse-submodules" || s == "--exclude-standard" ||
                 s == "--no-exclude-standard" || starts(s, "--max-depth") || s == "--all-match" || s == "--and" ||
                 s == "--or" || s == "--not" || s == "--textconv" || s == "--no-textconv" || starts(s, "--threads"))
            ;
        else if (s.size() > 1 && s[0] == '-' && s[1] != '-') {
            for (size_t k = 1; k < s.size(); k++) {
                char ch = s[k];
                switch (ch) {
                case 'n': line_num = true; break;
                case 'i': icase = true; break;
                case 'w': word = true; break;
                case 'v': invert = true; break;
                case 'l': files_with = true; break;
                case 'L': files_without = true; break;
                case 'c': count = true; break;
                case 'E': case 'P': extended = true; break;
                case 'G': extended = false; break;
                case 'F': fixed = true; break;
                case 'q': quiet = true; break;
                case 'o': only = true; break;
                case 'h': no_name = true; break;
                case 'H': no_name = false; break;
                case 'I': ignore_binary = true; break;
                case 'z': nul = true; break;
                case 'a': case 'r': case 'p': case 'W': break;
                default: return fatal("unknown switch `" + std::string(1, ch) + "'");
                }
            }
        } else if (s[0] == '-') {
            return fatal("unknown option: " + s);
        } else if (pats.empty()) {
            pats.push_back(s);
        } else {
            revs.push_back(s);
        }
    }
    if (pats.empty()) return fatal("no pattern given");
    if (!no_index && !open(false)) return 128;
    // Revisions or paths among the arguments.
    std::vector<std::string> tree_revs;
    for (auto& r : revs) {
        if (!no_index && !dashdash) {
            G<git_object> o(rev(r, GIT_OBJECT_TREE));
            if (o && paths.empty()) {
                tree_revs.push_back(r);
                continue;
            }
        }
        paths.push_back(r);
    }
    int flags = (extended && !fixed ? Regex::kExtended : 0) | (icase ? Regex::kIcase : 0);
    std::vector<Regex> res;
    for (auto& p : pats) {
        std::string pat = p, err;
        if (fixed) {
            std::string q;
            for (char ch : p) {
                if (strchr("\\.[]*^$+?(){}|", ch)) q += '\\';
                q += ch;
            }
            pat = q;
            flags |= Regex::kExtended;
        }
        Regex re;
        if (!re.compile(pat, flags, err)) return fatal("command line, '" + p + "': " + err);
        res.push_back(std::move(re));
    }
    auto is_word = [](char ch) { return isalnum((unsigned char)ch) || ch == '_'; };
    // Matches in a line: (start, end) pairs.
    auto find = [&](const std::string& line, std::vector<std::pair<size_t, size_t>>* spans) -> bool {
        bool any = false;
        for (auto& re : res) {
            size_t from = 0;
            while (from <= line.size()) {
                std::vector<long> m;
                if (!re.search(line.data(), line.size(), from, &m)) break;
                size_t s = (size_t)m[0], e = (size_t)m[1];
                bool ok = true;
                if (word) ok = (s == 0 || !is_word(line[s - 1])) && (e >= line.size() || !is_word(line[e])) && e > s;
                if (ok) {
                    any = true;
                    if (!spans) return true;
                    spans->push_back({s, e});
                }
                from = e > s ? e : s + 1;
                if (!only && ok && !spans) break;
            }
        }
        if (spans) std::sort(spans->begin(), spans->end());
        return any;
    };
    std::string out;
    bool matched_any = false;
    char sep = nul ? '\0' : ':';
    auto search_file = [&](const std::string& shown, const std::string& data) {
        bool binary = data.find('\0') != std::string::npos;
        if (binary && ignore_binary) return;
        std::vector<std::string> lines = split(data, '\n');
        if (!lines.empty() && lines.back().empty()) lines.pop_back();
        int hits = 0;
        std::string fo;
        long last_printed = -1;
        std::vector<bool> is_hit(lines.size(), false);
        for (size_t k = 0; k < lines.size(); k++) {
            bool m = find(lines[k], nullptr);
            if (invert) m = !m;
            is_hit[k] = m;
        }
        for (size_t k = 0; k < lines.size(); k++) {
            if (!is_hit[k]) continue;
            if (max_count >= 0 && hits >= max_count) break;
            hits++;
            if (quiet || files_with || files_without || count) continue;
            if (binary) continue;
            std::string name = no_name ? "" : shown;
            // Context before.
            size_t b0 = k >= (size_t)before ? k - before : 0;
            if ((before || after) && last_printed >= 0 && (long)b0 > last_printed + 1) fo += "--\n";
            for (size_t j = std::max((long)b0, last_printed + 1); j < k; j++) {
                fo += (heading || no_name ? "" : name + "-") + (line_num ? std::to_string(j + 1) + "-" : "") + lines[j] + "\n";
            }
            std::string pre = (heading || no_name ? "" : name + sep) + (line_num ? std::to_string(k + 1) + sep : "");
            if (only && !invert) {
                std::vector<std::pair<size_t, size_t>> sp;
                find(lines[k], &sp);
                for (auto& p : sp) {
                    std::string col = show_col ? std::to_string(p.first + 1) + sep : "";
                    fo += pre + col + lines[k].substr(p.first, p.second - p.first) + "\n";
                }
            } else {
                std::string col;
                if (show_col) {
                    std::vector<std::pair<size_t, size_t>> sp;
                    find(lines[k], &sp);
                    col = std::to_string(sp.empty() ? 1 : sp[0].first + 1) + sep;
                }
                fo += pre + col + lines[k] + "\n";
            }
            last_printed = (long)k;
            for (size_t j = k + 1; j <= k + (size_t)after && j < lines.size() && !is_hit[j]; j++) {
                fo += (heading || no_name ? "" : name + "-") + (line_num ? std::to_string(j + 1) + "-" : "") + lines[j] + "\n";
                last_printed = (long)j;
            }
        }
        if (hits) matched_any = true;
        if (quiet) return;
        if (files_with) {
            if (hits) out += shown + (nul ? std::string(1, '\0') : "\n");
            return;
        }
        if (files_without) {
            if (!hits) out += shown + (nul ? std::string(1, '\0') : "\n");
            return;
        }
        if (count) {
            if (hits) out += shown + sep + std::to_string(hits) + "\n";
            return;
        }
        if (binary && hits) {
            out += "Binary file " + shown + " matches\n";
            return;
        }
        if (hits) {
            if (break_ && !out.empty()) out += "\n";
            if (heading) out += shown + "\n";
            out += fo;
        }
    };
    if (no_index) {
        std::vector<std::string> roots = paths.empty() ? std::vector<std::string>{"."} : paths;
        for (auto& r : roots) {
            std::string v = vfs::normalize(cwd, r);
            if (vfs::is_file(v)) {
                std::string d;
                vfs::read_file(v, d);
                search_file(r, d);
                continue;
            }
            vfs::WalkOptions wo;
            vfs::walk(v, wo, [&](const std::string& p, const vfs::Entry& e) {
                if (e.is_dir) return e.name != ".git";
                std::string d;
                vfs::read_file(p, d);
                std::string shown = p.substr(v.size() + (v == "/" ? 0 : 1));
                search_file(r == "." ? shown : vfs::join(r, shown), d);
                return true;
            });
        }
        c.out += out;
        return matched_any ? 0 : 1;
    }
    // Paths to search: under the cwd (or the pathspecs).
    std::vector<std::string> specs;
    for (auto& p : paths) {
        std::string r;
        if (!repo_path(p, r)) return 128;
        specs.push_back(r);
    }
    auto wanted = [&](const std::string& path) {
        if (specs.empty()) return prefix.empty() || starts(path, prefix.c_str());
        for (auto& s : specs) {
            if (s.empty() || path == s || starts(path, (s + "/").c_str())) return true;
            if (s.find_first_of("*?[") != std::string::npos && fnmatch_case(s, path, false, 0)) return true;
        }
        return false;
    };
    auto shown_of = [&](const std::string& path) { return full_name ? path : rel(path); };
    if (!tree_revs.empty()) {
        for (auto& r : tree_revs) {
            G<git_object> t(rev(r, GIT_OBJECT_TREE));
            git_tree_walk((git_tree*)t.get(), GIT_TREEWALK_PRE, [](const char*, const git_tree_entry*, void*) { return 0; }, nullptr);
            std::vector<std::pair<std::string, git_oid>> files;
            struct P {
                std::vector<std::pair<std::string, git_oid>>* files;
            } pl{&files};
            git_tree_walk((git_tree*)t.get(), GIT_TREEWALK_PRE,
                          [](const char* root, const git_tree_entry* e, void* p) {
                              if (git_tree_entry_type(e) == GIT_OBJECT_BLOB)
                                  ((P*)p)->files->push_back({std::string(root) + git_tree_entry_name(e), *git_tree_entry_id(e)});
                              return 0;
                          },
                          &pl);
            for (auto& f : files) {
                if (!wanted(f.first)) continue;
                G<git_blob> b;
                if (git_blob_lookup(b.out(), repo, &f.second) < 0) continue;
                std::string d((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
                search_file(r + ":" + shown_of(f.first), d);
                if (quiet && matched_any) break;
            }
        }
        c.out += out;
        return matched_any ? 0 : 1;
    }
    G<git_index> idx;
    if (git_repository_index(idx.out(), repo) < 0) return gfail();
    std::set<std::string> done;
    size_t n = git_index_entrycount(idx.get());
    for (size_t k = 0; k < n && c.alive(); k++) {
        const git_index_entry* e = git_index_get_byindex(idx.get(), k);
        if (done.count(e->path) || !wanted(e->path)) continue;
        done.insert(e->path);
        if ((e->mode & 0170000) == 0160000) continue;   // submodule
        std::string d;
        if (cached) {
            G<git_blob> b;
            if (git_blob_lookup(b.out(), repo, &e->id) < 0) continue;
            d.assign((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
        } else if (!vfs::read_file(workdir + "/" + e->path, d)) {
            continue;
        }
        search_file(shown_of(e->path), d);
        if (quiet && matched_any) break;
    }
    if (untracked && !workdir.empty()) {
        git_status_options so = GIT_STATUS_OPTIONS_INIT;
        so.show = GIT_STATUS_SHOW_WORKDIR_ONLY;
        so.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS;
        G<git_status_list> sl;
        if (git_status_list_new(sl.out(), repo, &so) == 0) {
            for (size_t k = 0; k < git_status_list_entrycount(sl.get()); k++) {
                const git_status_entry* e = git_status_byindex(sl.get(), k);
                if (!(e->status & GIT_STATUS_WT_NEW)) continue;
                std::string p = e->index_to_workdir->new_file.path;
                if (!wanted(p)) continue;
                std::string d;
                if (vfs::read_file(workdir + "/" + p, d)) search_file(shown_of(p), d);
            }
        }
    }
    c.out += out;
    return matched_any ? 0 : 1;
}

// ── format-patch ──

namespace {

// Word-wraps text at `width` columns, the way git lays out mail headers and
// shortlog lines. A negative ind1 says the first line already holds that many
// columns; a positive one starts it with that many spaces. Later lines start
// with ind2 spaces. Lines break at whitespace only: a long word stays whole.
std::string wrap_words(const std::string& t, int width, int ind1, int ind2) {
    std::string out;
    int col = ind1 < 0 ? -ind1 : ind1, pad = ind1 < 0 ? 0 : ind1;
    const size_t none = std::string::npos;
    size_t bol = 0, ws = none, i = 0;
    for (;;) {
        char ch = i < t.size() ? t[i] : '\0';
        if (ch && !isspace((unsigned char)ch)) {
            size_t j = i + 1;
            while (j < t.size() && ((unsigned char)t[j] & 0xc0) == 0x80) j++;
            col += std::max(0, oc::utf8_width(std::string_view(t).substr(i, j - i)));
            i = j;
            continue;
        }
        if (col <= width || ws == none) {
            if (!ch && i == bol) return out;
            if (ws == none) out.append((size_t)pad, ' ');
            size_t from = ws == none ? bol : ws;
            out.append(t, from, i - from);
            if (!ch) return out;
            ws = i;
            if (ch == '\t') col |= 7;
            col++;
            i++;
        } else {
            out += '\n';
            i = bol = ws + 1;
            ws = none;
            col = pad = ind2;
        }
    }
}

// Mail headers want ASCII: anything else, a newline or "=?" is Q-encoded.
bool needs_q(const std::string& s) {
    for (size_t i = 0; i < s.size(); i++) {
        unsigned char u = (unsigned char)s[i];
        if (u >= 0x80 || u == '\n' || (u == '=' && i + 1 < s.size() && s[i + 1] == '?')) return true;
    }
    return false;
}

// RFC 2047 Q-encoding in words of at most 76 columns, `col` of them already
// used on the first line. A name in an address ("phrase") keeps fewer
// characters as they are. A UTF-8 character is never split between words.
std::string q_encode(const std::string& s, size_t col, bool phrase) {
    static const char hx[] = "0123456789ABCDEF";
    const std::string open = "=?UTF-8?q?";
    std::string out = open;
    col += open.size();
    for (size_t i = 0; i < s.size();) {
        unsigned char u = (unsigned char)s[i];
        size_t n = u < 0xc0 ? 1 : u < 0xe0 ? 2 : u < 0xf0 ? 3 : 4;
        for (size_t k = 1; k < n; k++)
            if (i + k >= s.size() || ((unsigned char)s[i + k] & 0xc0) != 0x80) { n = 1; break; }
        bool keep = n == 1 && u < 0x80 && isprint(u) && !isspace(u) && u != '=' && u != '?' && u != '_' &&
                    (!phrase || isalnum(u) || strchr("!*+-/", u));
        size_t len = keep ? 1 : 3 * n;
        if (col + len + 2 > 76) {
            out += "?=\n " + open;
            col = open.size() + 1;
        }
        for (size_t k = 0; k < n; k++) {
            unsigned char b = (unsigned char)s[i + k];
            if (keep) out += (char)b;
            else out += {'=', hx[b >> 4], hx[b & 15]};
        }
        col += len;
        i += n;
    }
    return out + "?=";
}

size_t last_line_len(const std::string& s) {
    size_t nl = s.rfind('\n');
    return nl == std::string::npos ? s.size() : s.size() - nl - 1;
}

// "From: Name <mail>": the name Q-encoded when it is not ASCII, quoted when it
// has RFC 822 specials, wrapped at 78 columns.
std::string mail_from(const std::string& name, const std::string& mail) {
    std::string out = "From: ";
    size_t max = 78;
    if (needs_q(name)) {
        out += q_encode(name, out.size(), true);
        max = 76;
    } else if (name.find_first_of("()<>@,;:\\\".[]") != std::string::npos) {
        std::string q = "\"";
        for (char ch : name) {
            if (ch == '"' || ch == '\\') q += '\\';
            q += ch;
        }
        out += wrap_words(q + "\"", 78, -6, 1);
    } else {
        out += wrap_words(name, 78, -6, 1);
    }
    if (max < last_line_len(out) + 3 + mail.size()) out += '\n';
    return out + " <" + mail + ">\n";
}

bool blank_line(const std::string& l) {
    for (char ch : l)
        if (!isspace((unsigned char)ch)) return false;
    return true;
}

// A commit message as a mail has it: the title (its first paragraph on one
// line) and the body lines, with trailing whitespace and blank lines gone.
void mail_parts(const std::string& msg, std::string& title, std::vector<std::string>& body) {
    std::vector<std::string> lines = split(msg, '\n');
    if (!lines.empty() && lines.back().empty()) lines.pop_back();
    auto rtrim = [](std::string l) {
        while (!l.empty() && isspace((unsigned char)l.back())) l.pop_back();
        return l;
    };
    size_t i = 0;
    while (i < lines.size() && blank_line(lines[i])) i++;
    for (bool first = true; i < lines.size() && !blank_line(lines[i]); i++, first = false)
        title += (first ? "" : " ") + rtrim(lines[i]);
    while (i < lines.size() && blank_line(lines[i])) i++;
    for (; i < lines.size(); i++) body.push_back(rtrim(lines[i]));
    while (!body.empty() && body.back().empty()) body.pop_back();
}

bool has_8bit(const std::string& s) {
    for (unsigned char ch : s)
        if (ch >= 0x80) return true;
    return false;
}

// "Name <mail>" from --from.
bool split_ident(const std::string& s, std::string& name, std::string& mail) {
    size_t lt = s.find('<'), gt = s.rfind('>');
    if (lt == std::string::npos || gt == std::string::npos || gt < lt) return false;
    name = trim(s.substr(0, lt));
    mail = s.substr(lt + 1, gt - lt - 1);
    return true;
}

}   // namespace

int Git::cmd_format_patch(std::vector<std::string> a) {
    if (!open(false)) return 128;
    std::string outdir = cfg_str("format.outputDirectory"), suffix = cfg_str("format.suffix", ".patch");
    std::string subject_prefix = cfg_str("format.subjectPrefix", "PATCH"), reroll, base, from, in_reply_to;
    std::string sig_str = cfg_str("format.signature", "2.43.0"), sig_file = cfg_str("format.signatureFile");
    std::vector<std::string> revs, headers, to = cfg_multi("format.to"), cc = cfg_multi("format.cc");
    for (auto& h : cfg_multi("format.headers")) {
        std::string t = h;
        while (!t.empty() && t.back() == '\n') t.pop_back();
        if (!t.empty()) headers.push_back(t);
    }
    bool to_stdout = false, numbered_files = false, show_stat = true, keep_subject = false, quiet = false, rfc = false;
    bool signoff = cfg_bool("format.signOff", false), cover = cfg_bool("format.coverLetter", false), root = false;
    bool zero_commit = false, from_given = false, subject_prefix_given = false;
    int numbered = -1;   // -1: when there is more than one patch
    int thread = 0;      // 1 shallow, 2 deep
    long count = -1;
    int start_number = 1;
    {
        std::string n = cfg_str("format.numbered");
        if (n == "true") numbered = 1;
        else if (n == "false") numbered = 0;
        std::string t = cfg_str("format.thread");
        if (t == "deep") thread = 2;
        else if (t == "shallow" || t == "true") thread = 1;
        std::string f = cfg_str("format.from");
        if (!f.empty() && f != "false") {
            from_given = true;
            if (f != "true") from = f;
        }
    }
    LogOpts lo, nlo;   // the diff; --notes
    lo.binary = true;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash) lo.paths.push_back(s);
        else if (s == "--") dashdash = true;
        else if (s == "--notes" || s == "--no-notes" || starts(s, "--notes=")) notes_option(nlo, s);
        else if (take_value(a, i, "-o", "--output-directory", v)) outdir = v;
        else if (s == "--stdout") to_stdout = true;
        else if (s == "--numbered-files") numbered_files = true;
        else if (s == "--no-stat" || s == "-p") show_stat = false;
        else if (s == "--stat" || starts(s, "--stat=") || starts(s, "--stat-")) show_stat = true;
        else if (take_value(a, i, "", "--start-number", v)) start_number = atoi(v.c_str());
        else if (take_value(a, i, "", "--suffix", v)) suffix = v;
        else if (take_value(a, i, "", "--subject-prefix", v)) { subject_prefix = v; subject_prefix_given = true; }
        else if (s == "--rfc") rfc = true;
        else if (take_value(a, i, "-v", "--reroll-count", v)) reroll = v;
        else if (s == "-n" || s == "--numbered") numbered = 1;
        else if (s == "-N" || s == "--no-numbered") numbered = 0;
        else if (s == "-k" || s == "--keep-subject") keep_subject = true;
        else if (s == "-s" || s == "--signoff") signoff = true;
        else if (s == "--no-signoff") signoff = false;
        else if (s == "-q" || s == "--quiet") quiet = true;
        else if (s == "--cover-letter") cover = true;
        else if (s == "--no-cover-letter") cover = false;
        else if (starts(s, "--cover-from-description")) {}
        else if (take_value(a, i, "", "--signature", v)) sig_str = v;
        else if (s == "--no-signature") sig_str.clear();
        else if (take_value(a, i, "", "--signature-file", v)) sig_file = v;
        else if (s == "--zero-commit") zero_commit = true;
        else if (s == "--from") { from_given = true; from.clear(); }
        else if (starts(s, "--from=")) { from_given = true; from = s.substr(7); }
        else if (s == "--no-from") { from_given = false; from.clear(); }
        else if (take_value(a, i, "", "--add-header", v)) headers.push_back(v);
        else if (s == "--no-add-header") headers.clear();
        else if (take_value(a, i, "", "--to", v)) to.push_back(v);
        else if (s == "--no-to") to.clear();
        else if (take_value(a, i, "", "--cc", v)) cc.push_back(v);
        else if (s == "--no-cc") cc.clear();
        else if (take_value(a, i, "", "--in-reply-to", v)) in_reply_to = v;
        else if (s == "--thread" || s == "--thread=shallow") thread = 1;
        else if (s == "--thread=deep") thread = 2;
        else if (s == "--no-thread") thread = 0;
        else if (take_value(a, i, "", "--base", v)) base = v;
        else if (s == "--no-base") base.clear();
        else if (s == "--root") root = true;
        else if (s == "--binary") lo.binary = true;
        else if (s == "--no-binary") lo.binary = false;
        else if (s == "--full-index") lo.full_index = true;
        else if (take_value(a, i, "-U", "--unified", v)) lo.context = atoi(v.c_str());
        else if (s == "-M" || starts(s, "-M") || starts(s, "--find-renames")) lo.find_renames = true;
        else if (s == "--no-renames") lo.find_renames = false;
        else if (s == "-w" || s == "--ignore-all-space") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE;
        else if (s == "-b" || s == "--ignore-space-change") lo.ws |= GIT_DIFF_IGNORE_WHITESPACE_CHANGE;
        else if (s.size() > 1 && s[0] == '-' && isdigit((unsigned char)s[1])) count = atol(s.c_str() + 1);
        else if (s == "--ignore-if-in-upstream" || s == "--minimal" || s == "--patience" || s == "--histogram" ||
                 s == "--no-prefix" || starts(s, "--cover-") || s == "--progress" || s == "--no-progress") {}
        else if (!s.empty() && s[0] != '-') revs.push_back(s);
        else return fatal("unrecognized argument: " + s);
    }
    if (keep_subject && numbered == 1) return fatal("options '-n' and '-k' cannot be used together");
    if (keep_subject && (rfc || subject_prefix_given)) return fatal("options '--subject-prefix/--rfc' and '-k' cannot be used together");
    if (to_stdout && !outdir.empty() && std::find(a.begin(), a.end(), "--stdout") != a.end() &&
        (std::find(a.begin(), a.end(), "-o") != a.end() || std::any_of(a.begin(), a.end(), [](const std::string& s) { return starts(s, "--output-directory"); })))
        return fatal("options '--stdout' and '--output-directory' cannot be used together");
    if (!sig_file.empty()) {
        std::string t;
        if (!c.read_input(vfs::normalize(cwd, sig_file), t)) return fatal("unable to read signature file '" + sig_file + "'");
        sig_str = t;
    }

    // Which commits, and the one before them (the cover letter's diffstat).
    Revs rv;
    std::string origin;
    if (count >= 0) {
        if (revs.empty()) revs.push_back("HEAD");
        for (auto& r : revs) rv.push.push_back(r);
    } else if (revs.size() == 1 && revs[0].find("..") == std::string::npos && revs[0][0] != '^') {
        if (root) {
            rv.push.push_back(revs[0]);
        } else {
            rv.hide.push_back(revs[0]);
            rv.push.push_back("HEAD");
            origin = revs[0];
        }
    } else if (revs.empty()) {
        std::string up, br = head_name();
        size_t ahead = 0, behind = 0;
        bool gone = false;
        if (br.empty() || !tracking(br, up, ahead, behind, gone) || up.empty()) return 0;
        rv.hide.push_back(up);
        rv.push.push_back("HEAD");
        origin = up;
    } else {
        int hidden = 0;
        for (auto& r : revs) {
            size_t dots = r.find("..");
            if (dots != std::string::npos) {
                std::string l = r.substr(0, dots), rr = r.substr(dots + 2);
                if (!rr.empty() && rr[0] == '.') rr = rr.substr(1);
                rv.hide.push_back(l.empty() ? "HEAD" : l);
                rv.push.push_back(rr.empty() ? "HEAD" : rr);
                origin = l.empty() ? "HEAD" : l;
                hidden++;
            } else if (r[0] == '^') {
                rv.hide.push_back(r.substr(1));
                origin = r.substr(1);
                hidden++;
            } else {
                rv.push.push_back(r);
            }
        }
        if (hidden != 1) origin.clear();
    }
    for (auto& r : rv.push) {
        G<git_object> o(rev(r, GIT_OBJECT_COMMIT));
        if (!o) return fatal("ambiguous argument '" + r + "': unknown revision or path not in the working tree.\n"
                             "Use '--' to separate paths from revisions, like this:\n"
                             "'git <command> [<revision>...] -- [<file>...]'");
    }
    Filters fl;
    fl.no_merges = true;
    LogOpts wl;
    notes_display_setup(*this, nlo, false);
    std::vector<git_oid> ids;
    walk_commits(*this, rv, fl, wl, count, 0, false, false, [&](git_commit* cm) {
        ids.push_back(*git_commit_id(cm));
        return true;
    });
    std::reverse(ids.begin(), ids.end());
    if (ids.empty()) return 0;
    std::vector<G<git_commit>> list(ids.size());
    for (size_t k = 0; k < ids.size(); k++) git_commit_lookup(list[k].out(), repo, &ids[k]);
    if (count >= 0 && git_commit_parentcount(list[0].get()) > 0) {
        G<git_commit> p;
        git_commit_parent(p.out(), list[0].get(), 0);
        origin = hex(git_commit_id(p.get()));
    }

    // --base: the commit the series applies to, and the patches between it
    // and the series.
    std::string base_text;
    if (!base.empty()) {
        G<git_commit> bc;
        if (base == "auto") {
            std::string up, br = head_name();
            size_t ahead = 0, behind = 0;
            bool gone = false;
            git_oid mb;
            G<git_commit> uc;
            if (br.empty() || !tracking(br, up, ahead, behind, gone) || up.empty() || !commit_of(up, uc, false))
                return fatal("failed to get upstream, if you want to record base commit automatically,\n"
                             "please use git branch --set-upstream-to to track a remote branch.\n"
                             "Or you could specify base commit by --base=<base-commit-id> manually");
            if (git_merge_base(&mb, repo, git_commit_id(uc.get()), &ids.back()) < 0 || git_commit_lookup(bc.out(), repo, &mb) < 0)
                return fatal("could not find exact merge base");
        } else if (!commit_of(base, bc, false)) {
            return fatal("unknown commit " + base);
        }
        const git_oid* b = git_commit_id(bc.get());
        for (auto& id : ids)
            if (git_oid_equal(&id, b)) return fatal("base commit shouldn't be in revision list");
        for (auto& cm : list) {
            if (git_commit_parentcount(cm.get()) == 0) return fatal("base commit should be the ancestor of revision list");
            const git_oid* p = git_commit_parent_id(cm.get(), 0);
            if (!git_oid_equal(p, b) && git_graph_descendant_of(repo, p, b) != 1)
                return fatal("base commit should be the ancestor of revision list");
        }
        base_text = "\nbase-commit: " + hex(b) + "\n";
        // Commits between the base and the series: their patch ids.
        G<git_revwalk> w;
        git_revwalk_new(w.out(), repo);
        git_revwalk_sorting(w.get(), GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);
        git_revwalk_push(w.get(), git_commit_parent_id(list[0].get(), 0));
        git_revwalk_hide(w.get(), b);
        git_oid id;
        while (git_revwalk_next(&id, w.get()) == 0) {
            G<git_commit> pc;
            std::string pid;
            if (git_commit_lookup(pc.out(), repo, &id) == 0 && git_commit_parentcount(pc.get()) <= 1 &&
                commit_patch_id(*this, pc.get(), pid))
                base_text += "prerequisite-patch-id: " + pid + "\n";
        }
    }

    G<git_signature> me;
    bool have_me = signature(true, me);
    std::string from_name, from_mail;
    if (from_given) {
        if (from.empty()) {
            if (!have_me) return 128;
            from_name = me->name;
            from_mail = me->email;
        } else if (!split_ident(from, from_name, from_mail)) {
            return fatal("invalid ident line: " + from);
        }
    }

    size_t total = ids.size() + (size_t)start_number - 1;
    bool numbering = numbered == 1 || (numbered == -1 && (ids.size() > 1 || cover));
    auto prefix_for = [&](const std::string& nr) {
        if (keep_subject) return std::string();
        std::string in = subject_prefix;
        if (rfc) in = in.empty() ? "RFC" : "RFC " + in;
        if (!reroll.empty()) in += (in.empty() ? "v" : " v") + reroll;
        if (numbering) in += (in.empty() ? "" : " ") + nr + "/" + std::to_string(total);
        return in.empty() ? std::string() : "[" + in + "] ";
    };
    std::string extra;   // --add-header, --to and --cc
    for (auto& h : headers) extra += h + "\n";
    auto list_header = [&](const char* name, const std::vector<std::string>& v) {
        for (size_t k = 0; k < v.size(); k++)
            extra += (k ? "    " : std::string(name) + ": ") + v[k] + (k + 1 < v.size() ? "," : "") + "\n";
    };
    list_header("To", to);
    list_header("Cc", cc);
    const char* mime = "MIME-Version: 1.0\nContent-Type: text/plain; charset=UTF-8\nContent-Transfer-Encoding: 8bit\n";
    std::string sig_text;
    if (!sig_str.empty()) sig_text = "-- \n" + sig_str + (sig_str.back() == '\n' ? "" : "\n") + "\n";

    // Threads: Message-ID, In-Reply-To and References.
    std::vector<std::string> refs;
    if (!in_reply_to.empty()) {
        std::string r = trim(in_reply_to);
        if (r[0] != '<') r = "<" + r;
        if (r.back() != '>') r += ">";
        refs.push_back(r);
    }
    std::string prev_id;
    int emitted = 0;
    std::string stamp = std::to_string((long long)time(nullptr)), my_mail = have_me ? me->email : "";
    auto thread_headers = [&](const std::string& id_base) {
        std::string h;
        if (thread) {
            if (!prev_id.empty()) {
                bool skip = thread == 1 && !refs.empty() && (!cover || emitted > 1);
                if (!skip) refs.push_back(prev_id);
            }
            prev_id = "<" + id_base + "." + stamp + ".git." + my_mail + ">";
            h += "Message-ID: " + prev_id + "\n";
        }
        if (!refs.empty()) {
            h += "In-Reply-To: " + refs.back() + "\nReferences: ";
            for (size_t k = 0; k < refs.size(); k++) h += (k ? "\n\t" : "") + refs[k];
            h += "\n";
        }
        emitted++;
        return h;
    };

    std::vector<std::pair<std::string, std::string>> files;   // name, text
    auto file_name = [&](size_t nr, const std::string& title) {
        if (numbered_files) return std::to_string(nr);
        std::string n;
        if (!reroll.empty()) n = sanitize_subject("v" + reroll) + "-";
        char nb[16];
        snprintf(nb, sizeof nb, "%04zu-", nr);
        n += nb + sanitize_subject(title);
        size_t max = 64 - (suffix.size() + 1);
        if (n.size() > max) n.resize(max);
        return n + suffix;
    };

    if (cover) {
        const git_oid* head = &ids.back();
        std::string p = "From " + hex(head) + " Mon Sep 17 00:00:00 2001\n" + thread_headers("cover");
        if (!have_me) return 128;
        p += mail_from(me->name, me->email) + "Date: " + date(me->when, "rfc") + "\n";
        p += "Subject: " + prefix_for("0") + "*** SUBJECT HERE ***\n";
        bool eight = false;
        for (auto& cm : list)
            if (has_8bit(git_commit_raw_header(cm.get())) || has_8bit(git_commit_message(cm.get()))) eight = true;
        if (eight) p += mime;
        p += extra + "\n*** BLURB HERE ***\n\n";
        std::map<std::string, std::vector<std::string>> by_author;
        for (auto& cm : list) {
            std::string title;
            std::vector<std::string> body;
            mail_parts(git_commit_message(cm.get()), title, body);
            by_author[git_commit_author(cm.get())->name].push_back(title);
        }
        for (auto& kv : by_author) {
            p += kv.first + " (" + std::to_string(kv.second.size()) + "):\n";
            for (auto& t : kv.second) p += wrap_words(t, 72, 2, 4) + "\n";
            p += "\n";
        }
        G<git_commit> oc;
        if (!origin.empty() && commit_of(origin, oc, false)) {
            G<git_tree> ta, tb;
            git_commit_tree(ta.out(), oc.get());
            git_commit_tree(tb.out(), list.back().get());
            G<git_diff> d(diff_trees(ta.get(), tb.get(), lo, true));
            std::vector<FileStat> fs;
            if (d) stats(d.get(), fs);
            p += stat_text(fs, 72) + summary_text(fs) + "\n";
        }
        p += base_text + sig_text;
        files.push_back({file_name(0, "cover-letter"), p});
    }

    for (size_t k = 0; k < list.size(); k++) {
        git_commit* cm = list[k].get();
        const git_signature* au = git_commit_author(cm);
        const char* raw = git_commit_message(cm) ? git_commit_message(cm) : "";
        std::string title;
        std::vector<std::string> body;
        mail_parts(raw, title, body);
        if (signoff && have_me) {
            std::string sob = std::string("Signed-off-by: ") + me->name + " <" + me->email + ">";
            std::string msg = title + "\n";
            if (!body.empty()) msg += "\n" + join(body, "\n") + "\n";
            std::string block = format_trailers(msg, TrailerFormat{});
            bool there = false;
            for (auto& l : split(block, '\n'))
                if (l == sob) there = true;
            if (!there) {
                if (block.empty()) body.push_back("");
                body.push_back(sob);
            }
            if (body.size() > 1 && body[0].empty()) body.erase(body.begin());
        }
        std::string in_body;
        bool other = from_given && (from_name != au->name || from_mail != au->email);
        if (other) in_body = std::string("From: ") + au->name + " <" + au->email + ">\n\n";
        std::string p = "From " + (zero_commit ? std::string(40, '0') : hex(&ids[k])) + " Mon Sep 17 00:00:00 2001\n";
        p += thread_headers(hex(&ids[k]));
        p += other ? mail_from(from_name, from_mail) : mail_from(au->name, au->email);
        p += "Date: " + date(au->when, "rfc") + "\n";
        std::string subj = "Subject: " + prefix_for(std::to_string(k + start_number));
        subj += needs_q(title) ? q_encode(title, subj.size(), false) : wrap_words(title, 78, -(int)subj.size(), 1);
        p += subj + "\n";
        if (has_8bit(raw) || has_8bit(in_body)) p += mime;
        p += extra + "\n" + in_body;
        for (auto& l : body) p += l + "\n";
        G<git_diff> d(commit_diff(*this, cm, lo));
        std::vector<FileStat> fs;
        if (d) stats(d.get(), fs);
        if (!fs.empty()) {
            p += show_stat ? "---\n" : "\n";
            std::string notes = notes_display(*this, &ids[k], nlo, false);
            if (!notes.empty()) p += notes + "\n";
            if (show_stat) p += stat_text(fs, 72) + summary_text(fs) + "\n";
            p += patch_text(d.get());
        }
        if (k + 1 == list.size() && !cover) p += base_text;
        p += sig_text;
        files.push_back({file_name(k + (size_t)start_number, title), p});
    }

    if (to_stdout) {
        // A blank line between patches (none after the cover letter).
        for (size_t k = 0; k < files.size(); k++) c.out += (k > (cover ? 1u : 0u) ? "\n" : "") + files[k].second;
        return 0;
    }
    std::string dir = outdir.empty() ? cwd : vfs::normalize(cwd, outdir);
    if (!outdir.empty()) vfs::mkdirs(dir);
    for (auto& f : files) {
        std::string path = vfs::join(dir, f.first);
        c.before_write(path);
        if (!vfs::write_file(path, f.second)) return fatal("could not open '" + (outdir.empty() ? f.first : outdir + "/" + f.first) + "' for writing: No such file or directory");
        if (!quiet) c.out += (outdir.empty() ? f.first : (outdir.back() == '/' ? outdir : outdir + "/") + f.first) + "\n";
    }
    return 0;
}

}   // namespace oc::nxsh::git
