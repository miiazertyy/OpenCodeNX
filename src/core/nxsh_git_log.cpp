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
#include <vector>

#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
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
static std::vector<size_t> delta_order(git_diff* d) {
    size_t n = git_diff_num_deltas(d);
    std::vector<size_t> idx;
    for (size_t i = 0; i < n; i++)
        if (git_diff_get_delta(d, i)->status != GIT_DELTA_CONFLICTED) idx.push_back(i);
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
            if (f.old_size || f.new_size) out += " " + std::to_string(f.old_size) + " -> " + std::to_string(f.new_size) + " bytes";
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
        out += std::string(add, '+') + std::string(del, '-') + "\n";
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
        if (!c.empty() && c[0] == '\n') c.erase(0, 1);
        s += c;
        break;
    }
    default:
        s.append(l->content, l->content_len);
    }
    return 0;
}

std::string Git::patch_text(git_diff* d, const std::vector<UnmergedPath>* um) {
    std::string out;
    size_t ui = 0;
    auto unmerged_upto = [&](const char* path) {
        for (; um && ui < um->size() && (!path || (*um)[ui].path <= path); ui++)
            out += "* Unmerged path " + (*um)[ui].path + "\n";
    };
    for (size_t i : delta_order(d)) {
        const git_diff_delta* dl = git_diff_get_delta(d, i);
        unmerged_upto(dl->new_file.path ? dl->new_file.path : dl->old_file.path);
        G<git_patch> p;
        if (git_patch_from_diff(p.out(), d, i) < 0 || !p) continue;
        git_patch_print(p.get(), print_line, &out);
    }
    unmerged_upto(nullptr);
    return out;
}

std::string Git::diff_output(git_diff* d, const LogOpts& lo, const std::vector<UnmergedPath>* um) {
    std::string out;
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
        std::string p = patch_text(d, um);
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
    std::sort(refs.begin(), refs.end());
    std::reverse(refs.begin(), refs.end());
    std::string headref;
    G<git_reference> h;
    bool detached = false;
    if (git_reference_lookup(h.out(), repo, "HEAD") == 0) {
        if (git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC) headref = git_reference_symbolic_target(h.get());
        else detached = true;
    }
    G<git_object> ho(rev("HEAD", GIT_OBJECT_COMMIT));
    std::string head_id = ho ? hex(git_object_id(ho.get())) : "";
    auto shortname = [&](const std::string& n) -> std::string {
        if (full == 2) return starts(n, "refs/tags/") ? "tag: " + n : n;
        if (starts(n, "refs/heads/")) return n.substr(11);
        if (starts(n, "refs/remotes/")) return n.substr(13);
        if (starts(n, "refs/tags/")) return "tag: " + n.substr(10);
        return n;
    };
    if (!head_id.empty()) {
        if (detached) m[head_id].push_back("HEAD");
        else if (!headref.empty()) {
            bool at = false;
            for (auto& p : refs)
                if (p.first == headref && p.second == head_id) at = true;
            m[head_id].push_back(at ? "HEAD -> " + shortname(headref) : "HEAD");
        }
    }
    for (auto& p : refs) {
        if (p.first == headref && p.second == head_id && !detached) continue;
        if (p.first == "refs/stash" && full != 2) {
            m[p.second].push_back("refs/stash");
            continue;
        }
        m[p.second].push_back(shortname(p.first));
    }
    return m;
}

std::string Git::decoration(const git_oid* id, int full, bool paren) {
    if (!decor_loaded) {
        decor_cache = decorations(full);
        decor_loaded = true;
    }
    auto it = decor_cache.find(hex(id));
    if (it == decor_cache.end()) return "";
    std::string s;
    for (auto& n : it->second) s += (s.empty() ? "" : ", ") + n;
    return paren ? " (" + s + ")" : s;
}

// ── commits ──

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
        case 'H': v = hex(id); break;
        case 'h': v = abbrev(id, lo.abbrev); break;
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
        case 'd': v = decoration(id, lo.decorate == 2 ? 2 : 1); break;
        case 'D': v = decoration(id, lo.decorate == 2 ? 2 : 1, false); break;
        case 'e': case 'N': case 'm': case 'G': break;
        case 'x':
            if (i + 2 < fmt.size() + 1 && i + 2 <= fmt.size()) {
                std::string hx = fmt.substr(i + 1, 2);
                v = std::string(1, (char)strtol(hx.c_str(), nullptr, 16));
                i += 2;
            }
            break;
        case 'C': {
            // %Cred %Cgreen %Cblue %Creset %C(...)
            static const std::pair<const char*, const char*> named[] = {
                {"reset", "\033[m"}, {"red", "\033[31m"}, {"green", "\033[32m"}, {"blue", "\033[34m"}};
            if (i + 1 < fmt.size() && fmt[i + 1] == '(') {
                size_t close = fmt.find(')', i);
                std::string spec = close == std::string::npos ? "" : fmt.substr(i + 2, close - i - 2);
                i = close == std::string::npos ? fmt.size() : close;
                bool always = starts(spec, "always,");
                if (always) spec = spec.substr(7);
                if (starts(spec, "auto,")) spec = spec.substr(5);
                if (color || always) {
                    std::string code;
                    for (auto& w : split(spec, ' ', false)) {
                        static const char* cols[] = {"black", "red", "green", "yellow", "blue", "magenta", "cyan", "white"};
                        for (int k = 0; k < 8; k++)
                            if (w == cols[k]) code += (code.empty() ? "" : ";") + std::to_string(30 + k);
                        if (w == "bold") code += (code.empty() ? "" : ";") + std::string("1");
                        if (w == "dim") code += (code.empty() ? "" : ";") + std::string("2");
                        if (w == "ul") code += (code.empty() ? "" : ";") + std::string("4");
                        if (w == "reset") code = "";
                    }
                    v = "\033[" + code + "m";
                }
            } else {
                for (auto& nm : named)
                    if (fmt.compare(i + 1, strlen(nm.first), nm.first) == 0) {
                        i += strlen(nm.first);
                        if (color) v = nm.second;
                        break;
                    }
            }
            break;
        }
        case 'g': {
            if (i + 1 < fmt.size()) i++;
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
    if (p == "oneline") return idt + decor + " " + subject + "\n";
    if (p == "reference") return abbrev(id, lo.abbrev) + " (" + subject + ", " + date(co->when, "short") + ")\n";
    if (p == "format") return format_commit(cm, lo, lo.format);
    std::string out;
    if (p == "email") {
        out += "From " + hex(id) + " Mon Sep 17 00:00:00 2001\n";
        out += "From: " + std::string(au->name) + " <" + au->email + ">\n";
        out += "Date: " + date(au->when, "rfc") + "\n";
        out += "Subject: [PATCH] " + subject + "\n\n";
        if (!body.empty()) out += body;
        return out;
    }
    if (p == "raw") {
        out += "commit " + hex(id) + decor + "\n";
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
        out += "\n" + indent_message(msg);
        return out;
    }
    out += "commit " + idt + decor + "\n";
    if (git_commit_parentcount(cm) > 1) {
        out += "Merge:";
        for (unsigned k = 0; k < git_commit_parentcount(cm); k++) out += " " + abbrev(git_commit_parent_id(cm, k), lo.abbrev);
        out += "\n";
    }
    std::string an = std::string(au->name) + " <" + au->email + ">";
    std::string cn = std::string(co->name) + " <" + co->email + ">";
    if (p == "short") {
        out += "Author: " + an + "\n\n";
        out += "    " + subject + "\n";
        return out;
    }
    if (p == "full") {
        out += "Author: " + an + "\nCommit: " + cn + "\n\n" + indent_message(msg);
        return out;
    }
    if (p == "fuller") {
        out += "Author:     " + an + "\nAuthorDate: " + date(au->when, lo.date) + "\nCommit:     " + cn +
               "\nCommitDate: " + date(co->when, lo.date) + "\n\n" + indent_message(msg);
        return out;
    }
    out += "Author: " + an + "\nDate:   " + date(au->when, lo.date) + "\n\n" + indent_message(msg);
    return out;
}

// ── log and show ──

namespace {

// What the revision arguments ask for.
struct Revs {
    std::vector<std::string> push, hide;
    bool all = false, branches = false, tags = false, remotes = false;
    bool any() const { return !push.empty() || all || branches || tags || remotes; }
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
        else if (s == "--oneline") { lo.pretty = "oneline"; lo.abbrev_commit = true; }
        else if (s == "--pretty") lo.pretty = "medium";
        else if (starts(s, "--pretty=") || starts(s, "--format=")) {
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
        else if (starts(s, "--date=")) lo.date = s.substr(7);
        else if (s == "--relative-date") lo.date = "relative";
        else if (s == "--decorate" || s == "--decorate=short") lo.decorate = 1;
        else if (s == "--decorate=full") lo.decorate = 2;
        else if (s == "--decorate=auto") lo.decorate = g.c.tty && g.c.sh->opt.terminal ? 1 : 0;
        else if (s == "--no-decorate" || s == "--decorate=no") lo.decorate = 0;
        else if (s == "--graph") lo.graph = true;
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
        else if (s == "--binary") { lo.binary = true; lo.patch = true; }
        else if (s == "--all") rv.all = true;
        else if (s == "--branches") rv.branches = true;
        else if (s == "--tags") rv.tags = true;
        else if (s == "--remotes") rv.remotes = true;
        else if (s == "--reverse") reverse = true;
        else if (s == "--topo-order" || s == "--date-order" || s == "--author-date-order") topo = s == "--topo-order";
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
            if (parse_date(v, (int64_t)time(nullptr), false, t)) fl.since = t;
        } else if (take_value(a, i, "", "--until", v) || take_value(a, i, "", "--before", v)) {
            int64_t t;
            if (parse_date(v, (int64_t)time(nullptr), false, t)) fl.until = t;
        } else if (s == "-g" || s == "--walk-reflogs") lo.reflog = true;
        else if (s == "--follow" || s == "--source" || s == "--use-mailmap" || s == "--no-use-mailmap" ||
                 s == "--mailmap" || s == "--no-mailmap" || s == "--show-signature" || s == "--no-walk" ||
                 s == "--do-walk" || s == "--full-history" || s == "--simplify-merges" || s == "--sparse" ||
                 s == "--left-right" || s == "--boundary" || s == "--no-expand-tabs" || s == "--expand-tabs" ||
                 s == "--no-notes" || s == "--notes" || s == "--no-ext-diff" || s == "--ext-diff" ||
                 s == "--no-textconv" || s == "--textconv" || s == "--no-prefix" || s == "--count" ||
                 s == "--parents" || s == "--children" || s == "--timestamp" || s == "--objects" ||
                 s == "--cherry-pick" || s == "--cherry-mark" || s == "--right-only" || s == "--left-only" ||
                 s == "--quiet" || s == "-q" || s == "--exit-code" || s == "--ancestry-path" || s == "--minimal" ||
                 s == "--patience" || s == "--histogram" || starts(s, "--diff-algorithm") ||
                 starts(s, "--diff-merges") || s == "--no-standard-notes" || starts(s, "--notes=") ||
                 s == "--clear-decorations" || starts(s, "--decorate-refs") || starts(s, "--diff-filter") ||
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

// Walks the commits the revisions name, in log's order, calling f for each
// that passes the filters (f returns false to stop).
static int walk_commits(Git& g, Revs& rv, Filters& fl, const LogOpts& lo, long max_count, long skip, bool reverse,
                        bool topo, const std::function<bool(git_commit*)>& f, bool no_walk = false) {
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
        for (auto& p : got) tips.push_back(p.second);
    };
    if (rv.all) {
        G<git_object> h(g.rev("HEAD", GIT_OBJECT_COMMIT));
        if (h) tips.push_back(*git_object_id(h.get()));
        add_glob("refs/*");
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
    if (hidden && !topo) {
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
    if (!topo)
        for (auto& t : tips) qpush(t);
    auto next_id = [&](git_oid& out) -> bool {
        if (topo) return git_revwalk_next(&out, w.get()) == 0;
        if (heap.empty()) return false;
        std::pop_heap(heap.begin(), heap.end(), qcmp);
        out = heap.back().id;
        heap.pop_back();
        G<git_commit> cm;
        if (git_commit_lookup(cm.out(), g.repo, &out) == 0) {
            unsigned np = git_commit_parentcount(cm.get());
            for (unsigned k = 0; k < np && (k == 0 || !lo.first_parent); k++) qpush(*git_commit_parent_id(cm.get(), k));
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
    if (no_walk) {
        ids = singles;
    } else {
        git_oid id;
        while (next_id(id)) {
            if (!g.c.alive()) break;
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), g.repo, &id) < 0) continue;
            if (!pass(cm.get())) continue;
            if (skipped < skip) {
                skipped++;
                continue;
            }
            if (max_count >= 0 && shown >= max_count) break;
            shown++;
            ids.push_back(id);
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

    auto emit_commit = [&](git_commit* cm) -> bool {
        std::string head = pretty_commit(cm, lo);
        std::string diff;
        if (has_diff) {
            G<git_diff> d(commit_diff(*this, cm, lo));
            if (d) diff = diff_output(d.get(), lo);
        }
        std::string block;
        if (fmt) {
            if (!lo.tformat && !first) block += "\n";
            block += head;
            if (lo.tformat) block += "\n";
            if (!diff.empty()) {
                if (!lo.tformat) block += "\n";
                block += (lo.format.empty() ? "" : "\n") + diff;
            }
        } else if (oneline) {
            block += head + diff;
        } else {
            if (!first) block += "\n";
            block += head;
            if (!diff.empty()) block += "\n" + diff;
        }
        if (lo.graph) {
            // Linear history: "* " on a commit's first line, "| " on the rest.
            std::string gb;
            std::vector<std::string> ls = split(block, '\n');
            if (!ls.empty() && ls.back().empty()) ls.pop_back();
            bool firstline = true;
            for (auto& l : ls) {
                if (firstline && l.empty() && !first) {
                    gb += "|\n";
                    continue;
                }
                gb += (firstline ? "* " : "| ") + l + "\n";
                firstline = false;
            }
            block = gb;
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
        G<git_reflog> rl;
        if (git_reflog_read(rl.out(), repo, ref.c_str()) < 0) return gfail();
        size_t n = git_reflog_entrycount(rl.get());
        for (size_t i = 0; i < n && (max_count < 0 || (long)i < max_count); i++) {
            const git_reflog_entry* e = git_reflog_entry_byindex(rl.get(), i);
            G<git_commit> cm;
            if (git_commit_lookup(cm.out(), repo, git_reflog_entry_id_new(e)) < 0) continue;
            std::string sel = ref + "@{" + std::to_string(i) + "}";
            const char* m = git_reflog_entry_message(e);
            if (oneline) {
                out += abbrev(git_commit_id(cm.get()), lo.abbrev) + " " + sel + ": " + (m ? m : "") + "\n";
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
                out += "tag " + std::string(git_tag_name(tg)) + "\n";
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
            if (t == GIT_OBJECT_COMMIT) emit_commit((git_commit*)o.get());
        }
        if (rv.all || rv.branches || rv.tags) {}
        c.out += out;
        return 0;
    }

    if (!rv.any()) {
        if (unborn()) {
            std::string b = head_name();
            return fatal("your current branch '" + b + "' does not have any commits yet");
        }
        rv.push.push_back("HEAD");
    }
    rc = walk_commits(*this, rv, fl, lo, max_count, skip, reverse, topo, emit_commit);
    if (fmt && !lo.tformat && !first) {}
    c.out += out;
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
    // The header.
    std::string out = "diff --cc " + g.quote(path) + "\n";
    std::string zero(7, '0');
    out += "index " + g.abbrev(&side[0]->id) + "," + g.abbrev(&side[1]->id) + ".." + zero + "\n";
    char m[32];
    if (mode_differs) {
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
        out += "\n";
    }
    out += "--- " + g.quote("a/" + path) + "\n";
    out += deleted ? "+++ /dev/null\n" : "+++ " + g.quote("b/" + path) + "\n";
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
        out += "@@@";
        for (int k = 0; k < 2; k++)
            out += " -" + std::to_string(plno[k][lno]) + "," + std::to_string(plno[k][hunk_end] - plno[k][lno] - null_context);
        out += " +" + std::to_string(lno + 1) + "," + std::to_string(rlines) + " @@@";
        if (comment >= 0) {
            // git shows at most 40 characters, and one fewer than it means to.
            const std::string& hc = R[comment];
            size_t end = 0;
            for (size_t i = 0; i < 40 && i < hc.size(); i++)
                if (!isspace((unsigned char)hc[i])) end = i;
            if (end) out += " " + hc.substr(0, end);
        }
        out += "\n";
        while (lno < hunk_end) {
            SLine& sl = s[lno++];
            if (!(sl.flag & kNoPreDelete))
                for (auto& l : sl.lost) {
                    for (int k = 0; k < 2; k++) out += (l.map & (1u << k)) ? '-' : ' ';
                    out += l.text + "\n";
                }
            if (cnt < lno) break;
            if (!(sl.flag & kAll) && !context) continue;
            for (int k = 0; k < 2; k++) out += (sl.flag & (1u << k)) ? '+' : ' ';
            out += R[lno - 1] + "\n";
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
                 starts(s, "--diff-algorithm") || s == "--no-prefix" || s == "--no-textconv" || s == "--text" ||
                 s == "-a" || starts(s, "--word-diff") || starts(s, "--relative") || s == "--ita-invisible-in-index" ||
                 starts(s, "--diff-filter") || starts(s, "--src-prefix") || starts(s, "--dst-prefix") || s == "--check")
            ;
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
    if (sub == "expire" || sub == "delete") return 0;
    std::string ref = "HEAD";
    long max = -1;
    std::string fmt;
    for (size_t i = 0; i < a.size(); i++) {
        std::string v;
        if (take_value(a, i, "-n", "--max-count", v)) max = atol(v.c_str());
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

int Git::cmd_describe(std::vector<std::string> a) {
    if (!open(false)) return 128;
    git_describe_options o = GIT_DESCRIBE_OPTIONS_INIT;
    git_describe_format_options fo = GIT_DESCRIBE_FORMAT_OPTIONS_INIT;
    std::string dirty_mark, match;
    bool dirty = false, exact = false;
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
        else if (take_value(a, i, "", "--match", v)) match = v;
        else if (take_value(a, i, "", "--candidates", v)) o.max_candidates_tags = (unsigned)atoi(v.c_str());
        else if (s == "--first-parent") o.only_follow_first_parent = 1;
        else if (s == "--contains" || starts(s, "--exclude")) {}
        else revs.push_back(s);
    }
    if (!match.empty()) o.pattern = match.c_str();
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
            if (exact) {
                G<git_object> obj(rev(r, GIT_OBJECT_COMMIT));
                return fatal("no tag exactly matches '" + (obj ? hex(git_object_id(obj.get())) : r) + "'");
            }
            if (e.find("no reference found") != std::string::npos || e.find("cannot describe") != std::string::npos) {
                // Lightweight tags exist but only annotated ones count.
                G<git_reference_iterator> it;
                bool tags = false;
                if (git_reference_iterator_glob_new(it.out(), repo, "refs/tags/*") == 0) {
                    git_reference* ref;
                    if (git_reference_next(&ref, it.get()) == 0) {
                        tags = true;
                        git_reference_free(ref);
                    }
                }
                if (tags && o.describe_strategy == GIT_DESCRIBE_DEFAULT) {
                    G<git_object> obj(rev(r, GIT_OBJECT_COMMIT));
                    return fatal("No annotated tags can describe '" + (obj ? hex(git_object_id(obj.get())) : r) +
                                 "'.\nHowever, there were unannotated tags: try --tags.");
                }
                return fatal("No names found, cannot describe anything.");
            }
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

int Git::cmd_format_patch(std::vector<std::string> a) {
    if (!open(false)) return 128;
    std::string outdir, since;
    bool to_stdout = false, numbered_files = false, no_stat = false;
    long count = -1;
    int start_number = 1;
    std::string subject_prefix = "PATCH";
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (take_value(a, i, "-o", "--output-directory", v)) outdir = v;
        else if (s == "--stdout") to_stdout = true;
        else if (s == "--numbered-files") numbered_files = true;
        else if (s == "--no-stat" || s == "-p") no_stat = true;
        else if (take_value(a, i, "", "--start-number", v)) start_number = atoi(v.c_str());
        else if (take_value(a, i, "", "--subject-prefix", v)) subject_prefix = v;
        else if (s == "-n" || s == "--numbered" || s == "-N" || s == "--no-numbered" || s == "-k" || s == "--signoff" || s == "-s") {}
        else if (s.size() > 1 && s[0] == '-' && isdigit((unsigned char)s[1])) count = atol(s.c_str() + 1);
        else if (!s.empty() && s[0] != '-') since = s;
    }
    Revs rv;
    if (count >= 0) {
        rv.push.push_back(since.empty() ? "HEAD" : since);
    } else if (since.find("..") != std::string::npos) {
        size_t dots = since.find("..");
        rv.hide.push_back(since.substr(0, dots));
        std::string r = since.substr(dots + 2);
        rv.push.push_back(r.empty() ? "HEAD" : r);
    } else if (!since.empty()) {
        rv.hide.push_back(since);
        rv.push.push_back("HEAD");
    } else {
        return 0;
    }
    Filters fl;
    LogOpts lo;
    std::vector<git_oid> ids;
    walk_commits(*this, rv, fl, lo, count, 0, false, false, [&](git_commit* cm) {
        if (git_commit_parentcount(cm) <= 1) ids.push_back(*git_commit_id(cm));
        return true;
    });
    std::reverse(ids.begin(), ids.end());
    std::string listing, all;
    size_t total = ids.size();
    for (size_t k = 0; k < total; k++) {
        G<git_commit> cm;
        git_commit_lookup(cm.out(), repo, &ids[k]);
        const git_signature* au = git_commit_author(cm.get());
        std::string subject, body;
        split_message(git_commit_message(cm.get()) ? git_commit_message(cm.get()) : "", subject, body);
        std::string num = total > 1 ? " " + std::to_string(k + start_number) + "/" + std::to_string(total) : "";
        std::string p = "From " + hex(&ids[k]) + " Mon Sep 17 00:00:00 2001\n";
        p += "From: " + std::string(au->name) + " <" + au->email + ">\n";
        p += "Date: " + date(au->when, "rfc") + "\n";
        p += "Subject: [" + subject_prefix + num + "] " + subject + "\n\n";
        if (!body.empty()) p += body + "\n";
        p += "---\n";
        G<git_diff> d(commit_diff(*this, cm.get(), lo));
        if (d) {
            std::vector<FileStat> fs;
            stats(d.get(), fs);
            if (!no_stat) p += stat_text(fs, 72) + summary_text(fs) + "\n";
            p += patch_text(d.get());
        }
        p += "-- \n2.43.0\n\n";
        if (to_stdout) {
            all += p;
            continue;
        }
        std::string slug;
        for (char x : subject) {
            if (isalnum((unsigned char)x) || x == '.' || x == '_') slug += x;
            else if (slug.empty() || slug.back() != '-') slug += '-';
        }
        while (!slug.empty() && (slug.back() == '-' || slug.back() == '.')) slug.pop_back();
        if (slug.size() > 52) slug = slug.substr(0, 52);
        while (!slug.empty() && (slug.back() == '-' || slug.back() == '.')) slug.pop_back();
        char nb[16];
        snprintf(nb, sizeof nb, "%04zu", k + start_number);
        std::string name = numbered_files ? std::to_string(k + start_number) : std::string(nb) + "-" + slug + ".patch";
        std::string dir = outdir.empty() ? cwd : vfs::normalize(cwd, outdir);
        std::string path = vfs::join(dir, name);
        c.before_write(path);
        vfs::mkdirs(dir);
        vfs::write_file(path, p);
        listing += (outdir.empty() ? name : vfs::join(outdir, name)) + "\n";
    }
    c.out += to_stdout ? all : listing;
    return 0;
}

}   // namespace oc::nxsh::git
