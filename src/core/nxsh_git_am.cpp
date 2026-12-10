// git am, like git 2.43's: mailboxes from git format-patch (or any mail with
// a patch in it) split into patches, each mail's author, date and subject
// read as git mailinfo reads them (RFC 2047 words, quoted-printable and
// base64 bodies, in-body headers, scissors), applied to the index and the
// work tree and committed. -3 falls back on a three-way merge from the blobs
// the patch names. A patch that fails stops it, with git's messages, and
// --continue, --skip, --abort, --quit, --allow-empty and
// --show-current-patch pick it up. The state is where git keeps it
// (.git/rebase-apply), in git's files, so git status and host git see it.

#include <algorithm>
#include <cstring>
#include <ctime>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "nxsh.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_git.hpp"
#include "nxsh_git_internal.hpp"
#include "util.hpp"
#include "vfs.hpp"

namespace oc::nxsh::git {

namespace {

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

// ── reading mail ──

std::string lower(std::string s) {
    for (char& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}

std::string latin1_to_utf8(const std::string& s) {
    std::string o;
    for (unsigned char ch : s) {
        if (ch < 0x80) {
            o += (char)ch;
        } else {
            o += (char)(0xc0 | (ch >> 6));
            o += (char)(0x80 | (ch & 0x3f));
        }
    }
    return o;
}

// Text in a charset, as UTF-8 (only Latin-1 needs converting here).
std::string to_utf8(const std::string& s, const std::string& charset) {
    std::string cs = lower(charset);
    if (cs == "iso-8859-1" || cs == "latin1" || cs == "iso8859-1" || cs == "latin-1" || cs == "us-ascii-latin1")
        return latin1_to_utf8(s);
    return s;
}

int hexval(char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
}

std::string unbase64(const std::string& in) {
    std::string o;
    int bits = 0, n = 0;
    for (char ch : in) {
        int v;
        if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
        else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
        else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
        else if (ch == '+') v = 62;
        else if (ch == '/') v = 63;
        else continue;
        bits = (bits << 6) | v;
        n += 6;
        if (n >= 8) {
            n -= 8;
            o += (char)((bits >> n) & 0xff);
        }
    }
    return o;
}

// Quoted-printable: =XX bytes and "=" at the end of a line joins it with the
// next. In a header word, "_" is a space.
std::string unqp(const std::string& in, bool header) {
    std::string o;
    for (size_t i = 0; i < in.size(); i++) {
        char ch = in[i];
        if (ch == '=') {
            if (i + 1 < in.size() && in[i + 1] == '\n') {
                i++;
                continue;
            }
            if (i + 2 < in.size() && hexval(in[i + 1]) >= 0 && hexval(in[i + 2]) >= 0) {
                o += (char)(hexval(in[i + 1]) * 16 + hexval(in[i + 2]));
                i += 2;
                continue;
            }
        }
        o += header && ch == '_' ? ' ' : ch;
    }
    return o;
}

// A header's RFC 2047 words ("=?UTF-8?q?caf=C3=A9?="), decoded; the space
// between two words goes.
std::string decode_header(const std::string& s, const std::string& charset) {
    std::string o, gap;
    bool last_word = false;
    size_t i = 0;
    while (i < s.size()) {
        size_t st = s.find("=?", i);
        if (st == std::string::npos) {
            o += gap + to_utf8(s.substr(i), charset);
            gap.clear();
            break;
        }
        size_t q1 = s.find('?', st + 2);
        size_t q2 = q1 == std::string::npos ? q1 : s.find('?', q1 + 1);
        size_t end = q2 == std::string::npos ? q2 : s.find("?=", q2 + 1);
        if (end == std::string::npos || q2 != q1 + 2) {
            o += gap + to_utf8(s.substr(i), charset);
            gap.clear();
            break;
        }
        std::string before = s.substr(i, st - i);
        bool blank = before.find_first_not_of(" \t\n") == std::string::npos;
        if (!(last_word && blank)) o += to_utf8(before, charset);
        std::string cs = s.substr(st + 2, q1 - st - 2);
        size_t star = cs.find('*');   // RFC 2231 language
        if (star != std::string::npos) cs = cs.substr(0, star);
        char enc = (char)tolower((unsigned char)s[q1 + 1]);
        std::string text = s.substr(q2 + 1, end - q2 - 1);
        std::string raw = enc == 'b' ? unbase64(text) : unqp(text, true);
        o += to_utf8(raw, cs);
        last_word = true;
        i = end + 2;
    }
    return o;
}

// Runs of whitespace as one space, none at either end.
std::string squeeze(const std::string& s) {
    std::string o;
    bool sp = false;
    for (char ch : s) {
        if (isspace((unsigned char)ch)) {
            sp = !o.empty();
            continue;
        }
        if (sp) o += ' ';
        sp = false;
        o += ch;
    }
    return o;
}

// "Re: [PATCH v2 1/3] [foo] Fix" -> "Fix" (with keep_non_patch, brackets
// without "PATCH" in them stay: "[foo] Fix").
std::string cleanup_subject(std::string s, bool keep_non_patch) {
    for (;;) {
        size_t k = 0;
        while (k < s.size() && (isspace((unsigned char)s[k]) || s[k] == ':')) k++;
        s.erase(0, k);
        if (s.size() >= 3 && lower(s.substr(0, 3)) == "re:") {
            s.erase(0, 3);
            continue;
        }
        if (!s.empty() && s[0] == '[') {
            size_t e = s.find(']');
            if (e == std::string::npos) break;
            if (keep_non_patch && s.substr(0, e).find("PATCH") == std::string::npos) break;
            s.erase(0, e + 1);
            continue;
        }
        break;
    }
    return squeeze(s);
}

// "Name <mail>", "mail (Name)" or "mail".
void parse_from(const std::string& in, std::string& name, std::string& mail) {
    std::string s = trim(in);
    size_t lt = s.rfind('<'), gt = s.rfind('>');
    if (lt != std::string::npos && gt != std::string::npos && gt > lt) {
        mail = trim(s.substr(lt + 1, gt - lt - 1));
        name = trim(s.substr(0, lt));
    } else if (s.find('(') != std::string::npos && s.back() == ')') {
        size_t p = s.find('(');
        mail = trim(s.substr(0, p));
        name = trim(s.substr(p + 1, s.size() - p - 2));
    } else {
        mail = s;
        name.clear();
    }
    if (name.size() >= 2 && name.front() == '"' && name.back() == '"') {
        std::string u;
        for (size_t i = 1; i + 1 < name.size(); i++) {
            if (name[i] == '\\' && i + 2 < name.size()) i++;
            u += name[i];
        }
        name = u;
    }
    name = squeeze(name);
    if (name.empty()) name = mail;
}

bool blank(const std::string& l) { return l.find_first_not_of(" \t\r\n") == std::string::npos; }

// "Name: value", the name printable ASCII without spaces or colons.
bool header_like(const std::string& l) {
    size_t i = 0;
    while (i < l.size() && l[i] > ' ' && l[i] < 127 && l[i] != ':') i++;
    return i > 0 && i < l.size() && l[i] == ':';
}

// Where a patch starts: "diff -", "Index: ", "--- file" or a "---" line.
bool patch_break(const std::string& l) {
    if (starts(l, "diff -") || starts(l, "Index: ")) return true;
    if (l.size() < 3 || !starts(l, "---")) return false;
    if (l.size() > 4 && l[3] == ' ' && !isspace((unsigned char)l[4])) return true;
    return blank(l.substr(3));
}

// A "-- >8 --" line: at least 8 characters from the first mark to the last,
// with scissors in it; dashes, scissors and the spaces between them make
// more than a third of it, and the spaces less than half of those.
bool scissors_line(const std::string& l) {
    size_t first = l.find_first_not_of(" \t"), last = l.find_last_not_of(" \t\r");
    if (first == std::string::npos) return false;
    int perf = 0, gap = 0, cuts = 0;
    bool in = false;
    for (size_t i = first; i <= last; i++) {
        char ch = l[i];
        if (ch == ' ' || ch == '\t') {
            if (in) {
                perf++;
                gap++;
            }
            continue;
        }
        if (ch == '-') {
            in = true;
            perf++;
            continue;
        }
        std::string two = l.substr(i, 2);
        if (two == ">8" || two == "8<" || two == ">%" || two == "%<") {
            in = true;
            perf += 2;
            cuts += 2;
            i++;
            continue;
        }
        in = false;
    }
    int visible = (int)(last - first + 1);
    return cuts && visible >= 8 && visible < perf * 3 && gap * 2 < perf;
}

// git's stripspace: no trailing whitespace, one blank line at most between
// paragraphs, none at either end.
std::string stripspace(const std::vector<std::string>& lines) {
    std::string o;
    bool gap = false;
    for (auto l : lines) {
        while (!l.empty() && isspace((unsigned char)l.back())) l.pop_back();
        if (l.empty()) {
            gap = !o.empty();
            continue;
        }
        if (gap) o += "\n";
        gap = false;
        o += l + "\n";
    }
    return o;
}

struct Mail {
    std::string name, email, date, subject, message_id;
    std::vector<std::string> body;   // the message after the subject
    std::string patch;               // from the line the patch starts at
};

struct Opts {
    bool sign = false, keep = false, keep_non_patch = false, message_id = false, threeway = false, quiet = false;
    bool utf8 = true, scissors = false, keep_cr = false, ignore_date = false, cdate_is_adate = false;
    int strip = 1;
};

// git mailinfo: the author, date and subject of a mail, its message and its
// patch.
Mail parse_mail(const std::string& text, const Opts& o) {
    Mail m;
    std::vector<std::string> lines = split(text, '\n');
    if (!lines.empty() && lines.back().empty()) lines.pop_back();
    size_t i = 0;
    if (i < lines.size() && starts(lines[i], "From ") && !header_like(lines[i])) i++;
    // The headers, unfolded.
    std::vector<std::pair<std::string, std::string>> hdrs;
    for (; i < lines.size(); i++) {
        std::string l = lines[i];
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.empty()) {
            i++;
            break;
        }
        if ((l[0] == ' ' || l[0] == '\t') && !hdrs.empty()) {
            hdrs.back().second += l;
            continue;
        }
        size_t colon = l.find(':');
        if (colon == std::string::npos || !header_like(l)) break;
        hdrs.push_back({lower(l.substr(0, colon)), trim(l.substr(colon + 1))});
    }
    std::string charset, cte;
    for (auto& h : hdrs) {
        if (h.first == "content-type") {
            std::string v = lower(h.second);
            size_t p = v.find("charset=");
            if (p != std::string::npos) {
                std::string cs = h.second.substr(p + 8);
                size_t e = cs.find_first_of("; \t");
                cs = cs.substr(0, e);
                if (cs.size() >= 2 && cs.front() == '"') cs = cs.substr(1, cs.size() - 2);
                charset = cs;
            }
        } else if (h.first == "content-transfer-encoding") {
            cte = lower(trim(h.second));
        }
    }
    std::string from, subject, date, msgid;
    for (auto& h : hdrs) {
        if (h.first == "from") from = h.second;
        else if (h.first == "subject") subject = h.second;
        else if (h.first == "date") date = h.second;
        else if (h.first == "message-id") msgid = h.second;
    }
    // The body, decoded.
    std::string body;
    for (size_t k = i; k < lines.size(); k++) body += lines[k] + "\n";
    if (cte == "quoted-printable") body = unqp(body, false);
    else if (cte == "base64") body = unbase64(body);
    body = to_utf8(body, charset);
    std::vector<std::string> bl = split(body, '\n');
    if (!bl.empty() && bl.back().empty()) bl.pop_back();
    if (!o.keep_cr)
        for (auto& l : bl)
            if (!l.empty() && l.back() == '\r') l.pop_back();

    auto set_from = [&](const std::string& v) { from = v; };
    // In-body headers at the top of the message (and after scissors).
    std::vector<std::string> msg;
    size_t k = 0;
    auto inbody = [&]() {
        std::string* last = nullptr;
        for (; k < bl.size(); k++) {
            const std::string& l = bl[k];
            if (last && !l.empty() && (l[0] == ' ' || l[0] == '\t')) {
                *last += l;
                continue;
            }
            last = nullptr;
            if (blank(l)) continue;
            if (starts(l, "From:")) {
                set_from(trim(l.substr(5)));
                last = &from;
            } else if (starts(l, "Subject:")) {
                subject = trim(l.substr(8));
                last = &subject;
            } else if (starts(l, "Date:")) {
                date = trim(l.substr(5));
                last = &date;
            } else {
                break;
            }
        }
    };
    inbody();
    for (; k < bl.size(); k++) {
        const std::string& l = bl[k];
        if (patch_break(l)) break;
        if (o.scissors && scissors_line(l)) {
            msg.clear();
            k++;
            inbody();
            k--;
            continue;
        }
        msg.push_back(l);
    }
    for (; k < bl.size(); k++) m.patch += bl[k] + "\n";

    parse_from(decode_header(from, charset), m.name, m.email);
    std::string subj = decode_header(subject, charset);
    m.subject = o.keep ? subj : cleanup_subject(subj, o.keep_non_patch);
    m.date = squeeze(date);
    m.message_id = trim(msgid);
    std::string clean = stripspace(msg);
    if (!clean.empty()) {
        m.body = split(clean, '\n');
        m.body.pop_back();
    }
    if (o.message_id && !m.message_id.empty()) m.body.push_back("Message-ID: " + m.message_id);
    return m;
}

// A mailbox, split into its mails at the "From " lines (a file without one
// is a single mail).
bool from_line(const std::string& l) {
    return starts(l, "From ") && l.size() >= 20 && l.find(':') != std::string::npos;
}

std::vector<std::string> split_mbox(const std::string& text) {
    std::vector<std::string> mails;
    std::string cur;
    size_t p = 0;
    bool first = true;
    while (p < text.size()) {
        size_t nl = text.find('\n', p);
        size_t e = nl == std::string::npos ? text.size() : nl + 1;
        std::string l = text.substr(p, e - p);
        if (from_line(l) && !first) {
            mails.push_back(cur);
            cur.clear();
        }
        first = false;
        cur += l;
        p = e;
    }
    if (!cur.empty()) mails.push_back(cur);
    return mails;
}

// A mail git am takes: a "From " line or headers at the top.
bool looks_like_mail(const std::string& text) {
    size_t nl = text.find('\n');
    std::string l = text.substr(0, nl);
    if (!l.empty() && l.back() == '\r') l.pop_back();
    return starts(l, "From ") || header_like(l);
}

// "Tue, 1 Dec 2026 10:02:00 +0100" as "@<seconds> +0100", which git's own
// date parsing takes; "" when it isn't a mail date.
std::string mail_date(const std::string& in) {
    static const char* mons[] = {"jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    std::vector<std::string> w;
    for (auto& t : split(in, ' '))
        if (!t.empty()) w.push_back(t);
    size_t i = 0;
    if (i < w.size() && w[i].back() == ',') i++;
    if (w.size() < i + 4) return "";
    int day = atoi(w[i].c_str()), mon = -1;
    for (int k = 0; k < 12; k++)
        if (lower(w[i + 1]).compare(0, 3, mons[k]) == 0) mon = k;
    int year = atoi(w[i + 2].c_str());
    if (year < 100) year += year < 70 ? 2000 : 1900;
    int hh = 0, mm = 0, ss = 0;
    if (sscanf(w[i + 3].c_str(), "%d:%d:%d", &hh, &mm, &ss) < 2 || mon < 0 || day < 1) return "";
    int off = 0;
    if (w.size() > i + 4) {
        const std::string& z = w[i + 4];
        if ((z[0] == '+' || z[0] == '-') && z.size() == 5) {
            int v = atoi(z.c_str() + 1);
            off = (v / 100) * 60 + v % 100;
            if (z[0] == '-') off = -off;
        }
    }
    // Days from 1970-01-01: whole years, their leap days, then this year's.
    static const int cum[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    auto leaps_before = [](long long yr) { return (yr - 1) / 4 - (yr - 1) / 100 + (yr - 1) / 400; };
    bool leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    long long days = (long long)(year - 1970) * 365 + leaps_before(year) - leaps_before(1970) + cum[mon] +
                     (mon > 1 && leap ? 1 : 0) + day - 1;
    long long t = days * 86400 + hh * 3600 + mm * 60 + ss - off * 60;
    char buf[64];
    snprintf(buf, sizeof buf, "@%lld %c%02d%02d", t, off < 0 ? '-' : '+', abs(off) / 60, abs(off) % 60);
    return buf;
}

std::string sq(const std::string& s) {
    std::string o = "'";
    for (char ch : s) {
        if (ch == '\'') o += "'\\''";
        else o += ch;
    }
    return o + "'";
}

// The value of NAME='...' in an author-script.
std::string unsq_value(const std::string& script, const std::string& key) {
    size_t p = script.find(key + "='");
    if (p == std::string::npos) return "";
    std::string o;
    for (size_t i = p + key.size() + 2; i < script.size(); i++) {
        if (script.compare(i, 4, "'\\''") == 0) {
            o += '\'';
            i += 3;
            continue;
        }
        if (script[i] == '\'') break;
        o += script[i];
    }
    return o;
}

struct Am {
    Git& g;
    Opts o;
    std::string dir;   // virtual .git/rebase-apply
    bool allow_empty = false;
    // git rebase --apply: each mail is a commit of the branch, made again
    // with its own message and author (the "rebasing" file says so).
    bool rebasing = false;
    bool via_rebase = false;        // run by git rebase: its messages
    std::string action = "am";      // the reflog's "am: subject"

    explicit Am(Git& git) : g(git), dir(git.gitdir + "/rebase-apply") {}

    std::string path(const std::string& f) const { return dir + "/" + f; }
    std::string rd(const std::string& f) const {
        std::string s;
        vfs::read_file(path(f), s);
        return s;
    }
    void wr(const std::string& f, const std::string& s) {
        g.c.before_write(path(f));
        vfs::write_file(path(f), s);
    }
    static std::string num(int n) {
        char b[16];
        snprintf(b, sizeof b, "%04d", n);
        return b;
    }
    bool flag(const std::string& f) const { return trim(rd(f)) == "t"; }

    void save_opts() {
        wr("sign", o.sign ? "t\n" : "f\n");
        wr("keep", o.keep ? "t\n" : o.keep_non_patch ? "b\n" : "f\n");
        wr("messageid", o.message_id ? "t\n" : "f\n");
        wr("quiet", o.quiet ? "t\n" : "f\n");
        wr("threeway", o.threeway ? "t\n" : "f\n");
        wr("utf8", o.utf8 ? "t\n" : "f\n");
        wr("scissors", o.scissors ? "t" : "");
        wr("quoted-cr", "");
        wr("apply-opt", o.strip != 1 ? "-p" + std::to_string(o.strip) : "");
        wr(rebasing ? "rebasing" : "applying", "");
        if (o.keep_cr) wr("keepcr", "t\n");
    }
    void load_opts() {
        o.sign = flag("sign");
        std::string k = trim(rd("keep"));
        o.keep = k == "t";
        o.keep_non_patch = k == "b";
        o.message_id = flag("messageid");
        o.quiet = flag("quiet");
        o.threeway = flag("threeway");
        o.utf8 = flag("utf8");
        o.scissors = flag("scissors");
        std::string ao = trim(rd("apply-opt"));
        if (starts(ao, "-p")) o.strip = atoi(ao.c_str() + 2);
        o.keep_cr = flag("keepcr");
        rebasing = vfs::exists(path("rebasing"));
    }

    void say(const std::string& s) {
        if (!o.quiet) g.c.out += s;
    }
    void resolve_text(bool empty_patch) {
        if (via_rebase) {
            g.c.out += "Resolve all conflicts manually, mark them as resolved with\n"
                       "\"git add/rm <conflicted_files>\", then run \"git rebase --continue\".\n"
                       "You can instead skip this commit: run \"git rebase --skip\".\n"
                       "To abort and get back to the state before \"git rebase\", run \"git rebase --abort\".\n";
            return;
        }
        g.c.out += "When you have resolved this problem, run \"git am --continue\".\n"
                   "If you prefer to skip this patch, run \"git am --skip\" instead.\n";
        if (empty_patch) g.c.out += "To record the empty patch as an empty commit, run \"git am --allow-empty\".\n";
        g.c.out += "To restore the original branch and stop patching, run \"git am --abort\".\n";
    }
    std::string head_hex() {
        G<git_commit> h;
        return g.head_commit(h) ? g.hex(git_commit_id(h.get())) : "";
    }
    // Stops at a patch: git's messages, and where HEAD was.
    int stop(const std::string& subject) {
        wr("abort-safety", head_hex() + "\n");
        g.c.err += "hint: Use 'git am --show-current-patch=diff' to see the failed patch\n";
        g.c.out += "Patch failed at " + num(atoi(rd("next").c_str())) + " " + subject + "\n";
        resolve_text(false);
        return 128;
    }
    void destroy() {
        std::vector<vfs::Entry> es;
        if (vfs::list_dir(dir, es))
            for (auto& e : es) vfs::remove_file(path(e.name));
        vfs::remove_tree(dir);
    }

    // The tree of the index, and whether it has conflicts.
    bool index_tree(git_oid& out, bool& conflicts) {
        G<git_index> idx;
        if (git_repository_index(idx.out(), g.repo) < 0) return false;
        git_index_read(idx.get(), 0);
        conflicts = git_index_has_conflicts(idx.get());
        if (conflicts) return true;
        return git_index_write_tree(&out, idx.get()) == 0;
    }
    bool head_tree(git_oid& out) {
        G<git_commit> h;
        if (!g.head_commit(h)) {
            // The empty tree.
            G<git_treebuilder> tb;
            git_treebuilder_new(tb.out(), g.repo, nullptr);
            return git_treebuilder_write(&out, tb.get()) == 0;
        }
        out = *git_commit_tree_id(h.get());
        return true;
    }
    std::string subject_now() { return first_line(rd("final-commit")); }

    // The paths whose index entries differ from HEAD, put back as HEAD has
    // them in the index and the work tree (git am --skip and --abort).
    void clean_index() {
        G<git_index> idx;
        git_repository_index(idx.out(), g.repo);
        git_index_read(idx.get(), 0);
        G<git_commit> h;
        bool born = g.head_commit(h);
        G<git_tree> t;
        if (born) git_commit_tree(t.out(), h.get());
        std::set<std::string> paths;
        G<git_diff> d;
        if (git_diff_tree_to_index(d.out(), g.repo, t.get(), idx.get(), nullptr) == 0)
            for (size_t k = 0; k < git_diff_num_deltas(d.get()); k++) {
                const git_diff_delta* dl = git_diff_get_delta(d.get(), k);
                if (dl->old_file.path) paths.insert(dl->old_file.path);
                if (dl->new_file.path) paths.insert(dl->new_file.path);
            }
        for (size_t k = 0; k < git_index_entrycount(idx.get()); k++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), k);
            if (GIT_INDEX_ENTRY_STAGE(e)) paths.insert(e->path);
        }
        if (paths.empty()) return;
        g.c.before_write(g.gitdir + "/index");
        for (auto& p : paths) {
            std::string v = g.workdir == "/" ? "/" + p : g.workdir + "/" + p;
            g.c.before_write(v);
            const git_tree_entry* te = nullptr;
            G<git_tree_entry> owned;
            if (born && git_tree_entry_bypath(owned.out(), t.get(), p.c_str()) == 0) te = owned.get();
            git_index_conflict_remove(idx.get(), p.c_str());
            if (!te) {
                git_index_remove_bypath(idx.get(), p.c_str());
                vfs::remove_file(v);
                continue;
            }
            G<git_blob> b;
            git_blob_lookup(b.out(), g.repo, git_tree_entry_id(te));
            std::string data((const char*)git_blob_rawcontent(b.get()), (size_t)git_blob_rawsize(b.get()));
            vfs::mkdirs(vfs::dirname(v));
            vfs::write_file(v, data);
            git_index_add_bypath(idx.get(), p.c_str());
        }
        git_index_write(idx.get());
    }

    // Commits the index with the patch's author and message.
    int commit(bool empty_ok) {
        std::string script = rd("author-script");
        std::string name = unsq_value(script, "GIT_AUTHOR_NAME"), mail = unsq_value(script, "GIT_AUTHOR_EMAIL");
        std::string adate = unsq_value(script, "GIT_AUTHOR_DATE");
        std::string at = mail_date(adate);
        G<git_commit> orig;
        if (rebasing && orig_commit(orig)) {   // the commit's own author date
            const git_time& t = git_commit_author(orig.get())->when;
            int off = t.offset;
            char b[64];
            snprintf(b, sizeof b, "@%lld %c%02d%02d", (long long)t.time, off < 0 ? '-' : '+', abs(off) / 60, abs(off) % 60);
            at = b;
        }
        if (o.ignore_date || trim(adate).empty()) {   // no date: now, as git takes it
            int64_t now = (int64_t)time(nullptr);
            struct tm tmv;
            int off = 0;
            broken_down(now, false, tmv, off);
            off /= 60;
            char b[64];
            snprintf(b, sizeof b, "@%lld %c%02d%02d", (long long)now, off < 0 ? '-' : '+', abs(off) / 60, abs(off) % 60);
            at = b;
        }
        G<git_signature> author, committer;
        if (!g.signature(false, author, name + " <" + mail + ">", at.empty() ? adate : at)) return 128;
        if (!g.signature(true, committer, "", o.cdate_is_adate ? (at.empty() ? adate : at) : "")) return 128;
        git_oid tree_id;
        bool conflicts = false;
        if (!index_tree(tree_id, conflicts)) return g.gfail();
        G<git_tree> tree;
        git_tree_lookup(tree.out(), g.repo, &tree_id);
        G<git_commit> head;
        bool born = g.head_commit(head);
        (void)empty_ok;
        std::string msg = rd("final-commit");
        std::vector<const git_commit*> parents;
        if (born) parents.push_back(head.get());
        git_oid id;
        if (git_commit_create(&id, g.repo, nullptr, author.get(), committer.get(), nullptr, msg.c_str(), tree.get(),
                              parents.size(), parents.data()) < 0)
            return g.gfail();
        if (!move_head(g, &id, action + ": " + first_line(msg))) return g.gfail();
        if (rebasing && orig) wr("rewritten", rd("rewritten") + g.hex(git_commit_id(orig.get())) + " " + g.hex(&id) + "\n");
        return 0;
    }

    // The commit being made again (git rebase --apply).
    bool orig_commit(G<git_commit>& out) {
        git_oid id;
        std::string h = trim(rd("original-commit"));
        return !h.empty() && git_oid_fromstr(&id, h.c_str()) == 0 && git_commit_lookup(out.out(), g.repo, &id) == 0;
    }

    // msg with the user's Signed-off-by (-s), unless it ends with it.
    std::string signed_off(const std::string& msg) {
        G<git_signature> me;
        if (!g.signature(true, me)) return msg;
        std::string sob = std::string("Signed-off-by: ") + me->name + " <" + me->email + ">";
        std::vector<std::string> lines = split(msg, '\n');
        while (!lines.empty() && lines.back().empty()) lines.pop_back();
        std::string block = format_trailers(msg, TrailerFormat{});
        std::vector<std::string> bl = split(block, '\n');
        while (!bl.empty() && bl.back().empty()) bl.pop_back();
        if (!bl.empty() && bl.back() == sob) return msg;
        if (block.empty()) lines.push_back("");
        lines.push_back(sob);
        return join(lines, "\n") + "\n";
    }

    // git rebase --apply: the patch from the mail, the message and author
    // from the commit its "From <id>" line names.
    void prepare_rebase(int n) {
        std::string mail = rd(num(n));
        Mail m = parse_mail(mail, o);
        wr("patch", m.patch);
        git_oid id;
        G<git_commit> cm;
        if (mail.size() < 45 || !starts(mail, "From ") || git_oid_fromstr(&id, mail.substr(5, 40).c_str()) < 0 ||
            git_commit_lookup(cm.out(), g.repo, &id) < 0) {
            wr("final-commit", m.subject + "\n");
            return;
        }
        std::string msg = git_commit_message_raw(cm.get());
        if (o.sign) msg = signed_off(msg);
        wr("final-commit", msg);
        const git_signature* a = git_commit_author(cm.get());
        wr("author-script", "GIT_AUTHOR_NAME=" + sq(a->name) + "\nGIT_AUTHOR_EMAIL=" + sq(a->email) +
                                "\nGIT_AUTHOR_DATE=" + sq(g.date(a->when, "default")) + "\n");
        wr("original-commit", g.hex(&id) + "\n");
        g.c.before_write(g.gitdir + "/REBASE_HEAD");
        g.write_git_file("REBASE_HEAD", g.hex(&id) + "\n");
    }

    // Reads the mail for the current patch into git's files: info, msg,
    // patch, final-commit and author-script.
    void prepare(int n) {
        if (rebasing) return prepare_rebase(n);
        Mail m = parse_mail(rd(num(n)), o);
        std::string info = "Author: " + m.name + "\nEmail: " + m.email + "\nSubject: " + m.subject + "\nDate: " + m.date + "\n\n";
        wr("info", info);
        std::string body;
        for (auto& l : m.body) body += l + "\n";
        wr("msg", body);
        wr("patch", m.patch);
        std::string msg = m.subject + "\n";
        std::vector<std::string> lines = m.body;
        if (o.sign) {
            G<git_signature> me;
            if (g.signature(true, me)) {
                std::string sob = std::string("Signed-off-by: ") + me->name + " <" + me->email + ">";
                std::string full = msg + (lines.empty() ? "" : "\n" + join(lines, "\n") + "\n");
                std::string block = format_trailers(full, TrailerFormat{});
                std::vector<std::string> bl = split(block, '\n');
                while (!bl.empty() && bl.back().empty()) bl.pop_back();
                if (bl.empty() || bl.back() != sob) {
                    if (block.empty()) lines.push_back("");
                    lines.push_back(sob);
                    if (lines.size() > 1 && lines[0].empty()) lines.erase(lines.begin());
                }
            }
        }
        if (!lines.empty()) msg += "\n" + join(lines, "\n") + "\n";
        wr("final-commit", msg);
        wr("author-script", "GIT_AUTHOR_NAME=" + sq(m.name) + "\nGIT_AUTHOR_EMAIL=" + sq(m.email) +
                                "\nGIT_AUTHOR_DATE=" + sq(m.date) + "\n");
    }

    // -3: the blobs the patch was made from, patched, merged into HEAD.
    // 0 merged, 1 conflicts (stopped), -1 could not.
    int threeway(git_diff* diff, const std::string& subject) {
        G<git_index> base;
        git_index_new(base.out());
        for (size_t k = 0; k < git_diff_num_deltas(diff); k++) {
            const git_diff_delta* dl = git_diff_get_delta(diff, k);
            if (dl->status == GIT_DELTA_ADDED) continue;
            G<git_object> blob;
            size_t len = dl->old_file.id_abbrev ? dl->old_file.id_abbrev : GIT_OID_SHA1_HEXSIZE;
            if (git_oid_is_zero(&dl->old_file.id) ||
                git_object_lookup_prefix(blob.out(), g.repo, &dl->old_file.id, len, GIT_OBJECT_BLOB) < 0) {
                g.c.err += std::string("error: sha1 information is lacking or useless (") + dl->old_file.path + ").\n"
                           "error: could not build fake ancestor\n";
                return -1;
            }
            git_index_entry e;
            memset(&e, 0, sizeof e);
            e.path = dl->old_file.path;
            e.mode = dl->old_file.mode ? dl->old_file.mode : (uint32_t)GIT_FILEMODE_BLOB;
            e.id = *git_object_id(blob.get());
            git_index_add(base.get(), &e);
        }
        git_oid base_tree_id;
        if (git_index_write_tree_to(&base_tree_id, base.get(), g.repo) < 0) {
            g.c.err += "error: Repository lacks necessary blobs to fall back on 3-way merge.\n";
            return -1;
        }
        say("Using index info to reconstruct a base tree...\n");
        G<git_tree> base_tree, head_tree;
        git_tree_lookup(base_tree.out(), g.repo, &base_tree_id);
        G<git_commit> head;
        bool born = g.head_commit(head);
        if (born) git_commit_tree(head_tree.out(), head.get());
        if (!o.quiet) {
            for (size_t k = 0; k < git_index_entrycount(base.get()); k++) {
                const git_index_entry* e = git_index_get_byindex(base.get(), k);
                G<git_tree_entry> te;
                if (!born || git_tree_entry_bypath(te.out(), head_tree.get(), e->path) < 0) g.c.out += std::string("A\t") + e->path + "\n";
                else if (!git_oid_equal(git_tree_entry_id(te.get()), &e->id)) g.c.out += std::string("M\t") + e->path + "\n";
            }
        }
        G<git_index> theirs_idx;
        git_apply_options ao = GIT_APPLY_OPTIONS_INIT;
        if (git_apply_to_tree(theirs_idx.out(), g.repo, base_tree.get(), diff, &ao) < 0) {
            g.c.err += "error: Did you hand edit your patch?\nIt does not apply to blobs recorded in its index.\n";
            return -1;
        }
        git_oid their_tree_id;
        if (git_index_write_tree_to(&their_tree_id, theirs_idx.get(), g.repo) < 0) return -1;
        say("Falling back to patching base and 3-way merge...\n");
        // Two commits only this merge sees: the base, and the patch on it.
        G<git_signature> me;
        if (!g.signature(true, me)) return -1;
        G<git_tree> their_tree;
        git_tree_lookup(their_tree.out(), g.repo, &their_tree_id);
        git_oid bc_id, tc_id;
        if (git_commit_create(&bc_id, g.repo, nullptr, me.get(), me.get(), nullptr, "base\n", base_tree.get(), 0, nullptr) < 0)
            return -1;
        G<git_commit> bc, tc;
        git_commit_lookup(bc.out(), g.repo, &bc_id);
        const git_commit* bp[] = {bc.get()};
        if (git_commit_create(&tc_id, g.repo, nullptr, me.get(), me.get(), nullptr, (subject + "\n").c_str(), their_tree.get(), 1, bp) < 0)
            return -1;
        git_commit_lookup(tc.out(), g.repo, &tc_id);
        git_checkout_options co = GIT_CHECKOUT_OPTIONS_INIT;
        co.checkout_strategy = GIT_CHECKOUT_SAFE | GIT_CHECKOUT_ALLOW_CONFLICTS;
        co.our_label = "HEAD";
        co.their_label = subject.c_str();
        CoCtx x{&g};
        co_setup(co, x);
        g.c.before_write(g.gitdir + "/index");
        git_cherrypick_options po = GIT_CHERRYPICK_OPTIONS_INIT;
        po.checkout_opts = co;
        int rc = git_cherrypick(g.repo, tc.get(), &po);
        g.rethrow();
        g.remove_git_file("CHERRY_PICK_HEAD");
        g.remove_git_file("MERGE_MSG");
        if (rc < 0) {
            g.finish_merge_state();
            g.c.err += "error: " + g.lasterr() + "\n";
            return -1;
        }
        if (!o.quiet) g.c.out += merge_report(g, &bc_id, born ? git_commit_id(head.get()) : nullptr, &tc_id, subject);
        G<git_index> idx;
        git_repository_index(idx.out(), g.repo);
        if (idx && git_index_has_conflicts(idx.get())) {
            live_out(g.c);   // git's merge report is out before its error
            g.c.err += "error: Failed to merge in the changes.\n";
            return 1;
        }
        return 0;
    }

    // Applies the current patch to the index and the work tree.
    // 0 applied, 128 stopped.
    int apply_current(const std::string& subject) {
        std::string patch = rd("patch");
        std::string text = gitify_patch(patch, o.strip);
        G<git_diff> d;
        if (git_diff_from_buffer(d.out(), text.data(), text.size()) < 0) {
            g.c.err += "error: " + g.lasterr() + "\n";
            return stop(subject);
        }
        std::vector<FileStat> fs;
        g.stats(d.get(), fs);
        size_t mark = g.c.err.size();
        int rc = apply_diff(g, d.get(), fs, GIT_APPLY_LOCATION_BOTH, false, false);
        if (rc == 0) return 0;
        if (!o.threeway) return stop(subject);
        g.c.err.resize(mark);
        int t = threeway(d.get(), subject);
        if (t == 0) return 0;
        return stop(subject);
    }

    // Applies and commits the patches left, from `next` on. `resume`: the
    // current patch's files are already there (git am with no arguments).
    // git am refreshes the index first, which names each conflicted path.
    bool refreshed = false;
    void needs_merge() {
        if (refreshed) return;
        refreshed = true;
        G<git_index> idx;
        if (git_repository_index(idx.out(), g.repo) != 0) return;
        std::string prev;
        for (size_t k = 0; k < git_index_entrycount(idx.get()); k++) {
            const git_index_entry* e = git_index_get_byindex(idx.get(), k);
            if (!e || !git_index_entry_is_conflict(e) || prev == e->path) continue;
            prev = e->path;
            g.c.out += prev + ": needs merge\n";
        }
    }

    int run(bool resume) {
        needs_merge();
        int last = atoi(rd("last").c_str());
        for (;;) {
            int next = atoi(rd("next").c_str());
            if (next > last) break;
            if (!vfs::exists(path(num(next)))) {
                wr("next", std::to_string(next + 1) + "\n");
                resume = false;
                continue;
            }
            if (!resume) prepare(next);
            resume = false;
            std::string subject = subject_now();
            if (trim(rd("patch")).empty()) {
                wr("abort-safety", head_hex() + "\n");
                g.c.out += "Patch is empty.\n";
                resolve_text(true);
                return 128;
            }
            say("Applying: " + subject + "\n");
            int rc = apply_current(subject);
            if (rc) return rc;
            git_oid it, ht;
            bool conflicts = false;
            if (index_tree(it, conflicts) && !conflicts && head_tree(ht) && git_oid_equal(&it, &ht)) {
                say("No changes -- Patch already applied.\n");
            } else if ((rc = commit(false)) != 0) {
                return rc;
            }
            wr("next", std::to_string(next + 1) + "\n");
        }
        if (rebasing) {
            // The notes go with the commits; git rebase cleans up.
            std::string list = rd("rewritten");
            if (!list.empty()) notes_copy_for_rewrite(g, "rebase", list);
            return 0;
        }
        destroy();
        return 0;
    }

    // --continue (and --allow-empty): the current patch, as the index has it now.
    int resolved(bool empty_ok) {
        if (!vfs::exists(path("final-commit")))
            return g.fatal("cannot resume: .git/rebase-apply/final-commit does not exist.");
        std::string subject = subject_now();
        say("Applying: " + subject + "\n");
        git_oid it, ht;
        bool conflicts = false;
        if (!index_tree(it, conflicts)) return g.gfail();
        if (conflicts) {
            g.c.out += "You still have unmerged paths in your index.\n"
                       "You should 'git add' each file with resolved conflicts to mark them as such.\n"
                       "You might run `git rm` on a file to accept \"deleted by them\" for it.\n";
            resolve_text(false);
            return 128;
        }
        head_tree(ht);
        if (git_oid_equal(&it, &ht)) {
            if (!empty_ok) {
                g.c.out += "No changes - did you forget to use 'git add'?\n"
                           "If there is nothing left to stage, chances are that something else\n"
                           "already introduced the same changes; you might want to skip this patch.\n";
                resolve_text(false);
                return 128;
            }
            say("No changes - recorded it as an empty commit.\n");
        }
        int rc = commit(true);
        if (rc) return rc;
        wr("next", std::to_string(atoi(rd("next").c_str()) + 1) + "\n");
        return run(false);
    }
};

}   // namespace

namespace {
void rebase_opts(Am& am, const AmRebase& o) {
    am.via_rebase = true;
    am.action = o.action;
    if (o.quiet) am.o.quiet = true;
    am.o.cdate_is_adate = o.cdate;
    am.o.ignore_date = o.ignore_date;
}
}   // namespace

int am_rebase_start(Git& g, const std::vector<std::string>& mails, const AmRebase& o) {
    Am am(g);
    am.rebasing = true;
    am.o.sign = o.signoff;
    am.o.threeway = true;
    rebase_opts(am, o);
    for (size_t k = 0; k < mails.size(); k++) am.wr(Am::num((int)k + 1), mails[k]);
    am.wr("next", "1\n");
    am.wr("last", std::to_string(mails.size()) + "\n");
    am.save_opts();
    am.wr("abort-safety", am.head_hex() + "\n");
    return am.run(false) ? 1 : 0;
}

int am_rebase_resume(Git& g, const std::string& mode, const AmRebase& o) {
    Am am(g);
    am.load_opts();
    rebase_opts(am, o);
    if (mode == "skip") {
        am.clean_index();
        am.wr("next", std::to_string(atoi(am.rd("next").c_str()) + 1) + "\n");
        return am.run(false) ? 1 : 0;
    }
    return am.resolved(false) ? 1 : 0;
}

int am_rebase_show(Git& g) {
    Am am(g);
    std::string h = trim(am.rd("original-commit"));
    if (h.empty()) return g.fatal("could not read .git/rebase-apply/original-commit");
    return g.cmd_log({h, "--"}, true);
}

int Git::cmd_am(std::vector<std::string> a) {
    if (!open()) return 128;
    Am am(*this);
    std::string mode;   // continue skip abort quit show allow-empty
    std::string show = "raw";
    std::vector<std::string> files;
    Opts& o = am.o;
    o.threeway = cfg_bool("am.threeWay", false);
    o.keep_cr = cfg_bool("am.keepcr", false);
    o.message_id = cfg_bool("am.messageid", false);
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& s = a[i];
        std::string v;
        if (dashdash || s.empty() || s[0] != '-' || s == "-") files.push_back(s);
        else if (s == "--") dashdash = true;
        else if (s == "-s" || s == "--signoff") o.sign = true;
        else if (s == "--no-signoff") o.sign = false;
        else if (s == "-k" || s == "--keep") o.keep = true;
        else if (s == "--keep-non-patch") o.keep_non_patch = true;
        else if (s == "--no-keep") o.keep = o.keep_non_patch = false;
        else if (s == "-m" || s == "--message-id") o.message_id = true;
        else if (s == "--no-message-id") o.message_id = false;
        else if (s == "-3" || s == "--3way") o.threeway = true;
        else if (s == "--no-3way") o.threeway = false;
        else if (s == "-q" || s == "--quiet") o.quiet = true;
        else if (s == "-u" || s == "--utf8") o.utf8 = true;
        else if (s == "--no-utf8") o.utf8 = false;
        else if (s == "-c" || s == "--scissors") o.scissors = true;
        else if (s == "--no-scissors") o.scissors = false;
        else if (s == "--keep-cr") o.keep_cr = true;
        else if (s == "--no-keep-cr") o.keep_cr = false;
        else if (s == "--ignore-date") o.ignore_date = true;
        else if (s == "--committer-date-is-author-date") o.cdate_is_adate = true;
        else if (starts(s, "-p") && s.size() > 2) o.strip = atoi(s.c_str() + 2);
        else if (s == "--continue" || s == "-r" || s == "--resolved") mode = "continue";
        else if (s == "--skip") mode = "skip";
        else if (s == "--abort") mode = "abort";
        else if (s == "--quit") mode = "quit";
        else if (s == "--allow-empty") mode = "allow-empty";
        else if (s == "--show-current-patch") mode = "show";
        else if (starts(s, "--show-current-patch=")) {
            mode = "show";
            show = s.substr(21);
            if (show != "raw" && show != "diff") {
                c.err += "error: invalid value for '--show-current-patch': '" + show + "'\n";
                return 129;
            }
        } else if (s == "-i" || s == "--interactive") {
            return fatal("'git am --interactive' is not available in OpenCodeNX's git");
        } else if (starts(s, "--whitespace") || starts(s, "-C") || starts(s, "--directory") || starts(s, "--exclude") ||
                   starts(s, "--include") || s == "--reject" || s == "--ignore-space-change" ||
                   s == "--ignore-whitespace" || starts(s, "--patch-format") || starts(s, "--resolvemsg") ||
                   starts(s, "--quoted-cr") || starts(s, "--empty") || s == "--rerere-autoupdate" ||
                   s == "--no-rerere-autoupdate" || starts(s, "-S") || starts(s, "--gpg-sign") || s == "--no-gpg-sign") {
        } else {
            c.err += "error: unknown option `" + s.substr(s.find_first_not_of('-')) + "'\n";
            return 129;
        }
    }
    bool in_progress = vfs::is_dir(am.dir);
    if (!mode.empty()) {
        if (!in_progress) return fatal("Resolve operation not in progress, we are not resuming.");
        Opts given = o;
        am.load_opts();
        if (given.quiet) o.quiet = true;
        if (mode == "show") {
            if (am.rebasing && show == "raw") return am_rebase_show(*this);
            c.out += show == "diff" ? am.rd("patch") : am.rd(Am::num(atoi(am.rd("next").c_str())));
            return 0;
        }
        if (mode == "quit") {
            am.destroy();
            return 0;
        }
        if (mode == "abort") {
            std::string safety = trim(am.rd("abort-safety")), head = am.head_hex();
            if (!safety.empty() && safety != head) {
                c.err += "warning: You seem to have moved HEAD since the last 'am' failure.\nNot rewinding to ORIG_HEAD\n";
                am.destroy();
                return 0;
            }
            am.clean_index();
            std::string orig = trim(read_git_file("ORIG_HEAD"));
            git_oid oid;
            if (!orig.empty() && git_oid_fromstr(&oid, orig.c_str()) == 0 && orig != head) {
                G<git_object> target;
                if (git_object_lookup(target.out(), repo, &oid, GIT_OBJECT_COMMIT) == 0) {
                    if (!checkout_to(*this, target.get(), true, "am --abort")) return 128;
                    move_head(*this, &oid, "am --abort");
                }
            }
            am.destroy();
            return 0;
        }
        if (mode == "skip") {
            am.clean_index();
            am.wr("next", std::to_string(atoi(am.rd("next").c_str()) + 1) + "\n");
            return am.run(false);
        }
        return am.resolved(mode == "allow-empty");
    }
    if (in_progress) {
        if (!files.empty()) return fatal("previous rebase directory .git/rebase-apply still exists but mbox given.");
        am.load_opts();
        return am.run(true);
    }
    // A new session: the mails, split, then each patch in turn.
    if (files.empty()) files.push_back("-");
    std::vector<std::string> mails;
    for (auto& f : files) {
        std::string t;
        if ((f != "-" && !vfs::exists(vfs::normalize(cwd, f))) || !c.read_input(f == "-" ? "-" : vfs::normalize(cwd, f), t))
            return fatal("could not open '" + f + "' for reading: No such file or directory");
        if (!o.keep_cr) {
            std::string u;
            for (size_t k = 0; k < t.size(); k++)
                if (!(t[k] == '\r' && k + 1 < t.size() && t[k + 1] == '\n')) u += t[k];
            t = u;
        }
        if (t.empty()) continue;
        if (!looks_like_mail(t)) {
            c.err += "Patch format detection failed.\n";
            return 128;
        }
        for (auto& m : split_mbox(t)) mails.push_back(m);
    }
    c.before_write(am.dir);
    vfs::mkdirs(am.dir);
    for (size_t k = 0; k < mails.size(); k++) am.wr(Am::num((int)k + 1), mails[k]);
    am.wr("next", "1\n");
    am.wr("last", std::to_string(mails.size()) + "\n");
    am.save_opts();
    G<git_commit> head;
    if (head_commit(head)) {
        am.wr("abort-safety", hex(git_commit_id(head.get())) + "\n");
        write_orig_head(*this, git_commit_id(head.get()));
    }
    // git am wants an index that matches HEAD.
    am.needs_merge();
    {
        G<git_index> idx;
        git_repository_index(idx.out(), repo);
        G<git_tree> t;
        if (head) git_commit_tree(t.out(), head.get());
        G<git_diff> d;
        std::vector<std::string> dirty;
        if (idx && git_diff_tree_to_index(d.out(), repo, t.get(), idx.get(), nullptr) == 0)
            for (size_t k = 0; k < git_diff_num_deltas(d.get()); k++) {
                const git_diff_delta* dl = git_diff_get_delta(d.get(), k);
                std::string p = dl->new_file.path ? dl->new_file.path : dl->old_file.path;
                if (dirty.empty() || dirty.back() != p) dirty.push_back(p);
            }
        if (!dirty.empty()) return fatal("Dirty index: cannot apply patches (dirty: " + join(dirty, " ") + ")");
    }
    return am.run(false);
}

}   // namespace oc::nxsh::git
