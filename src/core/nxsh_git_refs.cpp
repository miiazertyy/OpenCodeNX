// nxsh_git_refs.cpp — git for-each-ref and the ref formats it shares with
// git branch and git tag (what git calls ref-filter): the %(atoms) with their
// options, %(if)/%(then)/%(else)/%(end) and %(align), quoting for shells,
// Perl, Python and Tcl, --sort keys, the pattern, --points-at, --merged and
// --contains filters, and .mailmap for the :mailmap options. Behaviour and
// messages follow git 2.43's output; none of git's code is used.
#include <algorithm>
#include <cstdio>
#include <cstring>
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

// libgit2's own wildmatch (src/util/wildmatch.c), which matches git's.
extern "C" int wildmatch(const char* pattern, const char* text, unsigned int flags);

namespace oc::nxsh::git {

namespace {

constexpr unsigned kWmCasefold = 1, kWmPathname = 2;

bool starts(const std::string& s, const char* p) { return s.compare(0, strlen(p), p) == 0; }

const char kUsage[] =
    "usage: git for-each-ref [<options>] [<pattern>]\n"
    "   or: git for-each-ref [--points-at <object>]\n"
    "   or: git for-each-ref [--merged [<commit>]] [--no-merged [<commit>]]\n"
    "   or: git for-each-ref [--contains [<commit>]] [--no-contains [<commit>]]\n"
    "\n"
    "    -s, --[no-]shell      quote placeholders suitably for shells\n"
    "    -p, --[no-]perl       quote placeholders suitably for perl\n"
    "    --[no-]python         quote placeholders suitably for python\n"
    "    --[no-]tcl            quote placeholders suitably for Tcl\n"
    "    --[no-]omit-empty     do not output a newline after empty formatted refs\n"
    "\n"
    "    --[no-]count <n>      show only <n> matched refs\n"
    "    --[no-]format <format>\n"
    "                          format to use for the output\n"
    "    --[no-]color[=<when>] respect format colors\n"
    "    --[no-]exclude <pattern>\n"
    "                          exclude refs which match pattern\n"
    "    --[no-]sort <key>     field name to sort on\n"
    "    --[no-]points-at <object>\n"
    "                          print only refs which points at the given object\n"
    "    --merged <commit>     print only refs that are merged\n"
    "    --no-merged <commit>  print only refs that are not merged\n"
    "    --contains <commit>   print only refs which contain the commit\n"
    "    --no-contains <commit>\n"
    "                          print only refs which don't contain the commit\n"
    "    --[no-]ignore-case    sorting and filtering are case insensitive\n"
    "    --[no-]stdin          read reference patterns from stdin\n"
    "\n";

// ── atoms ──

enum At {
    REFNAME, OBJECTTYPE, OBJECTSIZE, OBJECTNAME, DELTABASE, TREE, PARENT, NUMPARENT, OBJECT, TYPE, TAG,
    AUTHOR, AUTHORNAME, AUTHOREMAIL, AUTHORDATE, COMMITTER, COMMITTERNAME, COMMITTEREMAIL, COMMITTERDATE,
    TAGGER, TAGGERNAME, TAGGEREMAIL, TAGGERDATE, CREATOR, CREATORDATE, DESCRIBE, SUBJECT, BODY, TRAILERS,
    CONTENTS, SIGNATURE, RAW, UPSTREAM, PUSH, SYMREF, FLAG, HEAD, COLOR, WORKTREEPATH, ALIGN, END, IF, THEN,
    ELSE, REST, AHEADBEHIND, AT_COUNT
};

const char* const kAtomNames[AT_COUNT] = {
    "refname", "objecttype", "objectsize", "objectname", "deltabase", "tree", "parent", "numparent", "object",
    "type", "tag", "author", "authorname", "authoremail", "authordate", "committer", "committername",
    "committeremail", "committerdate", "tagger", "taggername", "taggeremail", "taggerdate", "creator",
    "creatordate", "describe", "subject", "body", "trailers", "contents", "signature", "raw", "upstream", "push",
    "symref", "flag", "HEAD", "color", "worktreepath", "align", "end", "if", "then", "else", "rest",
    "ahead-behind"};

// What a person atom is about: 0 the whole line, 1 the name, 2 the email, 3 the date.
int person_part(At t) {
    switch (t) {
    case AUTHORNAME: case COMMITTERNAME: case TAGGERNAME: return 1;
    case AUTHOREMAIL: case COMMITTEREMAIL: case TAGGEREMAIL: return 2;
    case AUTHORDATE: case COMMITTERDATE: case TAGGERDATE: case CREATORDATE: return 3;
    default: return 0;
    }
}
// "author", "committer", "tagger" or "creator" for the person atoms, else "".
const char* person_of(At t) {
    if (t >= AUTHOR && t <= AUTHORDATE) return "author";
    if (t >= COMMITTER && t <= COMMITTERDATE) return "committer";
    if (t >= TAGGER && t <= TAGGERDATE) return "tagger";
    if (t == CREATOR || t == CREATORDATE) return "creator";
    return "";
}
// Atoms that sort by number: sizes, parent counts and dates.
bool numeric_atom(At t) { return t == OBJECTSIZE || t == NUMPARENT || person_part(t) == 3; }

enum Contents { C_BARE, C_BODY, C_BODY_DEP, C_SIG, C_SUB, C_SUB_SANITIZE, C_LINES, C_LENGTH, C_TRAILERS };

struct TrailerOpts {
    bool only = false, unfold = false, key_only = false, value_only = false;
    bool filter = false, has_sep = false, has_kvsep = false;
    std::vector<std::string> keys;
    std::string sep, kvsep;
};

struct Atom {
    At type = REFNAME;
    std::string text;            // inside %( ), as written
    bool deref = false;          // "*": what a tag points at
    bool has_arg = false;
    std::string arg;
    int rmode = 0, strip = 0;    // refname, symref, upstream, push: 0 as is, 1 short, 2 lstrip, 3 rstrip
    int rr = 0;                  // upstream, push: 0 the ref, 1 track, 2 trackshort, 3 remotename, 4 remoteref
    bool nobracket = false;
    int abbrev = 0;              // objectname, tree, parent: 0 the full hex, -1 the default abbreviation
    bool disk = false;           // objectsize:disk
    int contents = C_BARE, lines = 0;
    TrailerOpts tr;
    bool trim = false, localpart = false, mailmap = false;
    std::string color;
    int width = 0, pos = 0;      // align: pos 0 left, 1 middle, 2 right
    int cmp = 0;                 // if: 0 non-empty, 1 equals, 2 notequals
    std::string cmpstr;
    std::vector<std::string> describe;
    bool raw_size = false;
    int sig = 0;                 // signature: 0 bare, 1 grade, 2 signer, 3 key, 4 fingerprint, 5 primary, 6 trust
    git_oid base{};              // ahead-behind
};

// git's yes/no words ("" is no); -1 when it is neither.
int parse_bool(const std::string& v) {
    std::string l = v;
    for (auto& ch : l) ch = (char)tolower((unsigned char)ch);
    if (l == "true" || l == "yes" || l == "on") return 1;
    if (l.empty() || l == "false" || l == "no" || l == "off") return 0;
    char* e = nullptr;
    long n = strtol(l.c_str(), &e, 10);
    if (e && !*e) return n != 0;
    return -1;
}

// "key", "key=value": whether `s` from `p` starts with the option `name`,
// ended by one of `ends` or the end. `p` moves past it (and its comma).
bool take_opt(const std::string& s, size_t& p, const char* name, const char* ends, bool& has_val, std::string& val) {
    size_t n = strlen(name);
    if (s.compare(p, n, name) != 0) return false;
    size_t q = p + n;
    if (q < s.size() && s[q] == '=') {
        size_t e = s.find_first_of(ends, q + 1);
        if (e == std::string::npos) e = s.size();
        has_val = true;
        val = s.substr(q + 1, e - q - 1);
        q = e;
    } else {
        if (q < s.size() && !strchr(ends, s[q])) return false;
        has_val = false;
        val.clear();
    }
    if (q < s.size() && s[q] == ',') q++;
    p = q;
    return true;
}
// A yes/no option; false (with `p` moved all the same) when its value is neither.
bool take_bool(const std::string& s, size_t& p, const char* name, const char* ends, bool& out) {
    bool hv;
    std::string v;
    if (!take_opt(s, p, name, ends, hv, v)) return false;
    if (!hv) {
        out = true;
        return true;
    }
    int b = parse_bool(v);
    if (b < 0) return false;
    out = b != 0;
    return true;
}

// %xNN, %n and %% in the separators of %(trailers).
std::string expand_literal(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '%' || i + 1 >= s.size()) {
            o += s[i];
            continue;
        }
        if (s[i + 1] == '%') {
            o += '%';
            i++;
        } else if (s[i + 1] == 'n') {
            o += '\n';
            i++;
        } else if (s[i + 1] == 'x' && i + 3 < s.size() + 0 && isxdigit((unsigned char)s[i + 2]) &&
                   isxdigit((unsigned char)s[i + 3])) {
            o += (char)strtol(s.substr(i + 2, 2).c_str(), nullptr, 16);
            i += 3;
        } else {
            o += '%';
        }
    }
    return o;
}

// The options of %(trailers:...); false with the message in err.
bool parse_trailer_opts(const std::string& s, TrailerOpts& t, std::string& err) {
    size_t p = 0;
    const char* ends = ",)";
    while (p < s.size() && s[p] != ')') {
        bool hv;
        std::string v;
        if (take_opt(s, p, "key", ends, hv, v)) {
            if (!hv) {
                err = "expected %(trailers:key=<value>)";
                return false;
            }
            if (!v.empty() && v.back() == ':') v.pop_back();
            t.keys.push_back(v);
            t.filter = true;
            t.only = true;
        } else if (take_opt(s, p, "separator", ends, hv, v)) {
            if (hv) t.sep = expand_literal(v), t.has_sep = true;
        } else if (take_opt(s, p, "key_value_separator", ends, hv, v)) {
            if (hv) t.kvsep = expand_literal(v), t.has_kvsep = true;
        } else if (!take_bool(s, p, "only", ends, t.only) && !take_bool(s, p, "unfold", ends, t.unfold) &&
                   !take_bool(s, p, "keyonly", ends, t.key_only) &&
                   !take_bool(s, p, "valueonly", ends, t.value_only)) {
            size_t e = s.find_first_of(ends, p);
            err = "unknown %(trailers) argument: " + s.substr(p, e == std::string::npos ? std::string::npos : e - p);
            return false;
        }
    }
    return true;
}

// strtoul_ui: digits only (no sign).
bool parse_uint(const std::string& s, unsigned& out) {
    if (s.empty() || s.find('-') != std::string::npos) return false;
    char* e = nullptr;
    unsigned long v = strtoul(s.c_str(), &e, 10);
    if (!e || *e || e == s.c_str() || v > 0xffffffffUL) return false;
    out = (unsigned)v;
    return true;
}
bool parse_int(const std::string& s, int& out) {
    if (s.empty()) return false;
    char* e = nullptr;
    long v = strtol(s.c_str(), &e, 10);
    if (!e || *e) return false;
    out = (int)v;
    return true;
}

// :short, :lstrip=N, :rstrip=N of refname, symref, upstream and push.
bool parse_refname_opt(Atom& a, const std::string& arg, const std::string& name, std::string& err) {
    std::string v;
    if (arg == "short") a.rmode = 1;
    else if (starts(arg, "lstrip=") || starts(arg, "strip=")) {
        v = arg.substr(arg.find('=') + 1);
        if (!parse_int(v, a.strip)) {
            err = "Integer value expected refname:lstrip=" + v;
            return false;
        }
        a.rmode = 2;
    } else if (starts(arg, "rstrip=")) {
        v = arg.substr(7);
        if (!parse_int(v, a.strip)) {
            err = "Integer value expected refname:rstrip=" + v;
            return false;
        }
        a.rmode = 3;
    } else {
        err = "unrecognized %(" + name + ") argument: " + arg;
        return false;
    }
    return true;
}

}   // namespace

// ── formats ──

struct RefFormat::Impl {
    std::vector<Atom> atoms;
    struct Seg {
        bool atom;
        std::string lit;
        int idx;
    };
    std::vector<Seg> segs;
    bool reset_at_eol = false;
};

namespace {

// An object of a ref, as the formats read it.
struct Obj {
    bool ok = false;
    git_object_t type = GIT_OBJECT_INVALID;
    git_oid id{};
    uint64_t size = 0;
    std::string data;        // read for commits, tags and %(raw)
    bool have_data = false;
};

// ── values ──

// git's shorten_unambiguous_ref: the shortest name that still means `ref`.
std::string shorten_ref(Git& g, const std::string& ref) {
    static const char* rules[] = {"%s", "refs/%s", "refs/tags/%s", "refs/heads/%s", "refs/remotes/%s",
                                  "refs/remotes/%s/HEAD"};
    const int n = 6;
    auto exists = [&](const std::string& name) {
        G<git_reference> r, res;
        if (git_reference_lookup(r.out(), g.repo, name.c_str()) < 0) return false;
        return git_reference_resolve(res.out(), r.get()) == 0;
    };
    for (int i = n - 1; i > 0; i--) {
        std::string rule = rules[i];
        size_t ph = rule.find("%s");
        std::string pre = rule.substr(0, ph), suf = rule.substr(ph + 2);
        if (ref.size() <= pre.size() + suf.size() || ref.compare(0, pre.size(), pre) != 0 ||
            ref.compare(ref.size() - suf.size(), suf.size(), suf) != 0)
            continue;
        std::string shortname = ref.substr(pre.size(), ref.size() - pre.size() - suf.size());
        int j = 0;
        for (; j < n; j++) {
            if (j == i) continue;
            std::string r2 = rules[j];
            size_t p2 = r2.find("%s");
            if (exists(r2.substr(0, p2) + shortname + r2.substr(p2 + 2))) break;
        }
        if (j == n) return shortname;
    }
    return ref;
}

size_t count_slashes(const std::string& s) { return (size_t)std::count(s.begin(), s.end(), '/'); }

std::string lstrip_ref(const std::string& ref, int len) {
    long remaining = len;
    if (len < 0) remaining = (long)count_slashes(ref) + len + 1;
    size_t p = 0;
    while (remaining > 0) {
        if (p >= ref.size()) return "";
        if (ref[p++] == '/') remaining--;
    }
    return ref.substr(p);
}

std::string rstrip_ref(const std::string& ref, int len) {
    long remaining = len;
    if (len < 0) remaining = (long)count_slashes(ref) + len + 1;
    std::string s = ref;
    while (remaining-- > 0) {
        size_t sl = s.rfind('/');
        if (sl == std::string::npos) return "";
        s.resize(sl);
    }
    return s;
}

std::string show_ref(Git& g, const Atom& a, const std::string& ref) {
    switch (a.rmode) {
    case 1: return shorten_ref(g, ref);
    case 2: return lstrip_ref(ref, a.strip);
    case 3: return rstrip_ref(ref, a.strip);
    }
    return ref;
}

// The remote's fetch (or push) refspecs applied to a ref: the first that matches.
bool apply_refspecs(Git& g, const std::string& remote, const std::string& ref, bool push, std::string& out) {
    G<git_remote> rm;
    if (remote.empty() || remote == "." || git_remote_lookup(rm.out(), g.repo, remote.c_str()) < 0) return false;
    size_t n = git_remote_refspec_count(rm.get());
    for (size_t i = 0; i < n; i++) {
        const git_refspec* rs = git_remote_get_refspec(rm.get(), i);
        if (git_refspec_direction(rs) != (push ? GIT_DIRECTION_PUSH : GIT_DIRECTION_FETCH)) continue;
        if (!git_refspec_src_matches(rs, ref.c_str())) continue;
        Buf b;
        if (git_refspec_transform(&b.b, rs, ref.c_str()) < 0) continue;
        out = b.str();
        return true;
    }
    return false;
}
bool has_refspecs(Git& g, const std::string& remote, bool push) {
    G<git_remote> rm;
    if (remote.empty() || remote == "." || git_remote_lookup(rm.out(), g.repo, remote.c_str()) < 0) return false;
    size_t n = git_remote_refspec_count(rm.get());
    for (size_t i = 0; i < n; i++)
        if (git_refspec_direction(git_remote_get_refspec(rm.get(), i)) == (push ? GIT_DIRECTION_PUSH : GIT_DIRECTION_FETCH))
            return true;
    return false;
}

// A branch's upstream as a ref here (refs/remotes/origin/main, or the local
// branch when its remote is "."); false when it has none.
bool upstream_of(Git& g, const std::string& branch, std::string& out) {
    std::string remote = g.cfg_str("branch." + branch + ".remote"), merge = g.cfg_str("branch." + branch + ".merge");
    if (remote.empty() || merge.empty()) return false;
    if (remote == ".") {
        out = starts(merge, "refs/") ? merge : "refs/heads/" + merge;
        return true;
    }
    return apply_refspecs(g, remote, merge, false, out);
}

std::string push_remote_of(Git& g, const std::string& branch, bool& explicit_) {
    explicit_ = true;
    std::string r = g.cfg_str("branch." + branch + ".pushRemote");
    if (r.empty()) r = g.cfg_str("remote.pushDefault");
    if (r.empty()) r = g.cfg_str("branch." + branch + ".remote");
    if (!r.empty()) return r;
    explicit_ = false;
    StrArray names;
    if (git_remote_list(&names.a, g.repo) == 0 && names.a.count == 1) return names.a.strings[0];
    return "origin";
}

// Where git push would send the branch, as the remote-tracking ref that
// follows it there (git's branch_get_push); false when it has none.
bool push_of(Git& g, const std::string& branch, std::string& out) {
    bool ex;
    std::string remote = push_remote_of(g, branch, ex);
    std::string ref = "refs/heads/" + branch;
    if (has_refspecs(g, remote, true)) {
        std::string dst;
        if (!apply_refspecs(g, remote, ref, true, dst)) return false;
        return apply_refspecs(g, remote, dst, false, out);
    }
    if (g.cfg_bool("remote." + remote + ".mirror", false)) return apply_refspecs(g, remote, ref, false, out);
    std::string mode = g.cfg_str("push.default", "simple");
    if (mode == "nothing") return false;
    if (mode == "matching" || mode == "current") return apply_refspecs(g, remote, ref, false, out);
    if (mode == "upstream" || mode == "tracking") return upstream_of(g, branch, out);
    std::string up, cur;
    if (!upstream_of(g, branch, up) || !apply_refspecs(g, remote, ref, false, cur) || cur != up) return false;
    out = cur;
    return true;
}

// [ahead N, behind M] and the like for a branch and the ref it follows.
std::string track_text(Git& g, const Atom& a, const std::string& branch, const std::string& base) {
    git_oid up, local;
    bool gone = git_reference_name_to_id(&up, g.repo, base.c_str()) < 0;
    size_t ah = 0, bh = 0;
    if (!gone && git_reference_name_to_id(&local, g.repo, ("refs/heads/" + branch).c_str()) == 0)
        git_graph_ahead_behind(&ah, &bh, g.repo, &local, &up);
    if (a.rr == 2) return gone ? "" : ah && bh ? "<>" : ah ? ">" : bh ? "<" : "=";
    std::string s;
    if (gone) s = "gone";
    else if (ah && bh) s = "ahead " + std::to_string(ah) + ", behind " + std::to_string(bh);
    else if (ah) s = "ahead " + std::to_string(ah);
    else if (bh) s = "behind " + std::to_string(bh);
    if (!s.empty() && !a.nobracket) s = "[" + s + "]";
    return s;
}

std::string remote_value(RefContext& x, const Atom& a, const RefItem& it) {
    Git& g = x.g;
    if (!starts(it.name, "refs/heads/")) return "";
    std::string branch = it.name.substr(11);
    bool push = a.type == PUSH;
    if (a.rr == 3) {
        bool ex = false;
        std::string r;
        if (push) r = push_remote_of(g, branch, ex);
        else {
            r = g.cfg_str("branch." + branch + ".remote");
            ex = !r.empty();
        }
        return ex ? r : "";
    }
    if (a.rr == 4) {
        if (!push) return g.cfg_str("branch." + branch + ".merge").empty() || g.cfg_str("branch." + branch + ".remote").empty()
                              ? ""
                              : g.cfg_str("branch." + branch + ".merge");
        bool ex;
        std::string remote = push_remote_of(g, branch, ex), dst;
        if (has_refspecs(g, remote, true) && apply_refspecs(g, remote, it.name, true, dst)) return dst;
        return "";
    }
    std::string ref;
    if (!(push ? push_of(g, branch, ref) : upstream_of(g, branch, ref))) return "";
    if (a.rr == 1 || a.rr == 2) return track_text(g, a, branch, ref);
    return show_ref(g, a, ref);
}

// The work trees and their checked-out branches.
void read_worktrees(RefContext& x) {
    if (x.wt_read) return;
    x.wt_read = true;
    for (auto& w : list_worktrees(x.g))
        if (!w.branch.empty()) x.wt.emplace(w.branch, w.path);
}

// .mailmap in the work tree, mailmap.file, and mailmap.blob (HEAD:.mailmap in a bare repository).
void read_mailmap(RefContext& x) {
    if (x.mm_read) return;
    x.mm_read = true;
    Git& g = x.g;
    auto parse = [&](const std::string& text) {
        for (auto& line : split(text, '\n')) {
            if (line.empty() || line[0] == '#') continue;
            auto take = [&](size_t& p, std::string& name, std::string& email) -> bool {
                size_t lt = line.find('<', p);
                if (lt == std::string::npos) return false;
                size_t gt = line.find('>', lt);
                if (gt == std::string::npos) return false;
                name = trim(line.substr(p, lt - p));
                email = line.substr(lt + 1, gt - lt - 1);
                p = gt + 1;
                return true;
            };
            size_t p = 0;
            RefContext::MM m;
            std::string n2, e2;
            if (!take(p, m.new_name, m.new_email)) continue;
            if (take(p, n2, e2)) {
                m.old_name = n2;
                m.old_email = e2;
            } else {
                m.old_email = m.new_email;
                m.new_email.clear();
            }
            x.mailmap.push_back(m);
        }
    };
    std::string text;
    if (!g.workdir.empty() && vfs::read_file(g.workdir + "/.mailmap", text)) parse(text);
    std::string blob = g.cfg_str("mailmap.blob", g.workdir.empty() ? "HEAD:.mailmap" : "");
    if (!blob.empty()) {
        G<git_object> o(g.rev(blob, GIT_OBJECT_BLOB));
        if (o) parse(std::string((const char*)git_blob_rawcontent((git_blob*)o.get()), git_blob_rawsize((git_blob*)o.get())));
    }
    std::string file = g.cfg_str("mailmap.file");
    if (!file.empty()) {
        if (starts(file, "~/")) file = vfs::home() + file.substr(1);
        if (vfs::read_file(vfs::normalize(g.workdir.empty() ? g.cwd : g.workdir, file), text)) parse(text);
    }
}

// "Name <email> 1700000000 +0100" with .mailmap's names and emails.
std::string apply_mailmap(RefContext& x, const std::string& line) {
    read_mailmap(x);
    size_t lt = line.find('<'), gt = line.find('>', lt == std::string::npos ? 0 : lt);
    if (lt == std::string::npos || gt == std::string::npos) return line;
    std::string name = lt && line[lt - 1] == ' ' ? line.substr(0, lt - 1) : line.substr(0, lt);
    std::string email = line.substr(lt + 1, gt - lt - 1);
    std::string nn = name, ne = email;
    auto ieq = [](const std::string& a, const std::string& b) { return strcasecmp(a.c_str(), b.c_str()) == 0; };
    bool named = false;
    for (auto& m : x.mailmap) {
        if (!ieq(m.old_email, email)) continue;
        if (!m.old_name.empty()) {
            if (!ieq(m.old_name, name)) continue;
            named = true;
        } else if (named) {
            continue;
        }
        if (!m.new_name.empty()) nn = m.new_name;
        if (!m.new_email.empty()) ne = m.new_email;
    }
    return nn + " <" + ne + ">" + line.substr(gt + 1);
}

// The header line of `who` ("author ...") in a commit or tag, after "who ".
std::string find_wholine(const std::string& data, const std::string& who) {
    size_t p = 0;
    while (p < data.size() && data[p] != '\n') {
        size_t eol = data.find('\n', p);
        if (eol == std::string::npos) eol = data.size();
        if (data.compare(p, who.size(), who) == 0 && p + who.size() < data.size() && data[p + who.size()] == ' ')
            return data.substr(p + who.size() + 1, eol - p - who.size() - 1);
        p = eol + 1;
    }
    return "";
}

// git's date modes: false (and git's message) when `mode` is not one.
bool date_mode(const std::string& in, std::string& mode, std::string& err) {
    mode = in;
    if (starts(mode, "auto:")) mode = "default";   // no terminal here
    if (mode == "local") mode = "default-local";
    if (starts(mode, "format")) {
        if (mode.size() == 6 || mode[6] != ':') {
            err = "date format missing colon separator: " + in;
            return false;
        }
        return true;
    }
    if (starts(mode, "format-local")) {
        if (mode.size() == 12 || mode[12] != ':') {
            err = "date format missing colon separator: " + in;
            return false;
        }
        mode = "format:" + mode.substr(13);   // TZ is UTC-like on the console anyway
        return true;
    }
    static const char* kinds[] = {"relative", "iso8601-strict", "iso-strict", "iso8601", "iso", "rfc2822", "rfc",
                                  "short", "default", "human", "raw", "unix"};
    for (const char* k : kinds) {
        size_t n = strlen(k);
        if (mode.compare(0, n, k) != 0) continue;
        std::string rest = mode.substr(n);
        if (rest.empty() || rest == "-local") return true;
        break;
    }
    err = "unknown date format " + in;
    return false;
}

std::string date_value(Git& g, const std::string& wholine, const std::string& mode, uint64_t& num) {
    num = 0;
    size_t gt = wholine.find("> ");
    if (gt == std::string::npos) return "";
    const char* p = wholine.c_str() + gt + 2;
    char* e = nullptr;
    unsigned long long ts = strtoull(p, &e, 10);
    if (!e || e == p) return "";
    long tz = strtol(e, nullptr, 10);
    git_time t{};
    t.time = (git_time_t)ts;
    long atz = tz < 0 ? -tz : tz;
    t.offset = (int)((atz / 100) * 60 + atz % 100) * (tz < 0 ? -1 : 1);
    t.sign = tz < 0 ? '-' : '+';
    num = ts;
    return g.date(t, mode);
}

std::string email_of(const std::string& line, const Atom& a) {
    size_t lt = line.find('<');
    if (lt == std::string::npos) return "";
    size_t b = lt, e;
    if (a.localpart) {
        b = lt + 1;
        e = line.find('@', b);
        if (e == std::string::npos) e = line.find('>', b);
    } else if (a.trim) {
        b = lt + 1;
        e = line.find('>', b);
    } else {
        e = line.find('>', b);
        if (e != std::string::npos) e++;
    }
    if (e == std::string::npos) return "";
    return line.substr(b, e - b);
}

std::string name_of(const std::string& line) {
    size_t p = line.find(" <");
    return p == std::string::npos ? "" : line.substr(0, p);
}

// Where a signature starts in a message: its last "-----BEGIN ..." line.
size_t signature_start(const std::string& m, size_t from) {
    static const char* marks[] = {"-----BEGIN PGP SIGNATURE-----", "-----BEGIN PGP MESSAGE-----",
                                  "-----BEGIN SSH SIGNATURE-----", "-----BEGIN SIGNED MESSAGE-----"};
    size_t match = m.size(), p = from;
    while (p < m.size()) {
        for (const char* mk : marks)
            if (m.compare(p, strlen(mk), mk) == 0) match = p;
        size_t nl = m.find('\n', p);
        p = nl == std::string::npos ? m.size() : nl + 1;
    }
    return match;
}

// A commit or tag's message, the way git's ref formats cut it.
struct Parts {
    std::string all;          // from the subject on (signature included)
    size_t sub = 0, sublen = 0, body = 0, bodylen = 0, nonsiglen = 0;
    std::string sig;
};

Parts split_message(const std::string& data) {
    Parts r;
    size_t p = 0;
    while (p < data.size() && data[p] != '\n') {
        size_t nl = data.find('\n', p);
        p = nl == std::string::npos ? data.size() : nl + 1;
    }
    while (p < data.size() && data[p] == '\n') p++;
    r.all = data.substr(p);
    const std::string& m = r.all;
    size_t sigstart = signature_start(m, 0);
    if (sigstart < m.size()) r.sig = m.substr(sigstart);
    size_t eol = m.find("\n\n");
    if (eol == std::string::npos) eol = m.find("\r\n\r\n");
    if (eol == std::string::npos || eol > sigstart) eol = sigstart;
    r.sub = 0;
    r.sublen = eol;
    while (r.sublen && (m[r.sublen - 1] == '\n' || m[r.sublen - 1] == '\r')) r.sublen--;
    size_t b = eol;
    while (b < m.size() && (m[b] == '\n' || m[b] == '\r')) b++;
    r.body = b;
    r.bodylen = m.size() - b;
    r.nonsiglen = sigstart > b ? sigstart - b : 0;
    return r;
}

std::string join_subject(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n') continue;
        o += s[i] == '\n' ? ' ' : s[i];
    }
    return o;
}

// ── trailers ──

// "Key: value" (the key letters, digits and dashes, maybe spaces before the
// colon): where the colon is, or -1.
long trailer_sep(const std::string& line) {
    bool ws = false;
    for (size_t i = 0; i < line.size(); i++) {
        char c = line[i];
        if (c == ':') return (long)i;
        if (!ws && (isalnum((unsigned char)c) || c == '-')) continue;
        if (i && (c == ' ' || c == '\t')) {
            ws = true;
            continue;
        }
        break;
    }
    return -1;
}

}   // namespace

std::string format_trailers(const std::string& msg, const TrailerFormat& o) {
    // The message without its trailing blank lines and comments.
    std::vector<std::pair<size_t, size_t>> lines;   // start, length with the newline
    for (size_t p = 0; p < msg.size();) {
        size_t nl = msg.find('\n', p);
        size_t e = nl == std::string::npos ? msg.size() : nl + 1;
        lines.push_back({p, e - p});
        p = e;
    }
    auto blank = [&](size_t i) {
        for (size_t k = lines[i].first; k < lines[i].first + lines[i].second; k++)
            if (!isspace((unsigned char)msg[k])) return false;
        return true;
    };
    size_t end = lines.size();
    while (end > 0 && (blank(end - 1) || msg[lines[end - 1].first] == '#')) end--;
    // The first paragraph is the title and never trailers.
    size_t title = 0;
    while (title < end && !blank(title)) title++;
    static const char* generated[] = {"Signed-off-by: ", "(cherry picked from commit "};
    size_t start = end;
    int trailer_lines = 0, non_trailer = 0, cont = 0;
    bool recognized = false, only_spaces = true;
    for (size_t i = end; i-- > title;) {
        std::string l = msg.substr(lines[i].first, lines[i].second);
        if (!l.empty() && l[0] == '#') {
            non_trailer += cont;
            cont = 0;
            continue;
        }
        if (blank(i)) {
            if (only_spaces) continue;
            non_trailer += cont;
            if ((recognized && trailer_lines * 3 >= non_trailer) || (trailer_lines && !non_trailer)) start = i + 1;
            break;
        }
        only_spaces = false;
        bool gen = false;
        for (const char* p : generated)
            if (starts(l, p)) gen = true;
        if (gen) {
            trailer_lines++;
            cont = 0;
            recognized = true;
            continue;
        }
        long sp = trailer_sep(l);
        if (sp >= 1 && !isspace((unsigned char)l[0])) {
            trailer_lines++;
            cont = 0;
        } else if (isspace((unsigned char)l[0])) {
            cont++;
        } else {
            non_trailer += 1 + cont;
            cont = 0;
        }
    }
    if (start >= end) return "";
    std::string out;
    bool plain = !o.only && !o.unfold && !o.filter && !o.has_sep && !o.key_only && !o.value_only && !o.has_kvsep;
    if (plain) {
        for (size_t i = start; i < end; i++) out += msg.substr(lines[i].first, lines[i].second);
        return out;
    }
    // Each trailer with its continuation lines.
    std::vector<std::string> items;
    bool last_is_trailer = false;
    for (size_t i = start; i < end; i++) {
        std::string l = msg.substr(lines[i].first, lines[i].second);
        if (!l.empty() && l[0] == '#') continue;
        if (last_is_trailer && !l.empty() && isspace((unsigned char)l[0])) {
            items.back() += l;
            continue;
        }
        items.push_back(l);
        last_is_trailer = trailer_sep(l) >= 1;
    }
    auto trimws = [](std::string s) {
        size_t b = 0, e = s.size();
        while (b < e && isspace((unsigned char)s[b])) b++;
        while (e > b && isspace((unsigned char)s[e - 1])) e--;
        return s.substr(b, e - b);
    };
    for (auto& t : items) {
        long sp = trailer_sep(t);
        if (sp >= 1) {
            std::string tok = trimws(t.substr(0, (size_t)sp)), val = trimws(t.substr((size_t)sp + 1));
            if (o.filter) {
                bool m = false;
                for (auto& k : o.keys)
                    if (k.size() == tok.size() && strncasecmp(k.c_str(), tok.c_str(), tok.size()) == 0) m = true;
                if (!m) continue;
            }
            if (o.unfold) {
                std::string u;
                for (size_t i = 0; i < val.size(); i++) {
                    if (val[i] == '\n') {
                        while (i + 1 < val.size() && isspace((unsigned char)val[i + 1])) i++;
                        u += ' ';
                    } else {
                        u += val[i];
                    }
                }
                val = trimws(u);
            }
            if (o.has_sep && !out.empty()) out += o.sep;
            if (!o.value_only) out += tok;
            if (!o.key_only && !o.value_only) out += o.has_kvsep ? o.kvsep : ": ";
            if (!o.key_only) out += val;
            if (!o.has_sep) out += '\n';
        } else if (!o.only) {
            if (o.has_sep && !out.empty()) out += o.sep;
            out += t;
            if (o.has_sep) {
                while (!out.empty() && isspace((unsigned char)out.back())) out.pop_back();
            } else if (out.empty() || out.back() != '\n') {
                out += '\n';
            }
        }
    }
    return out;
}

std::string sanitize_subject(const std::string& s) {
    std::string o;
    int space = 2;
    for (size_t i = 0; i < s.size(); i++) {
        char c = s[i] == '\n' ? ' ' : s[i];
        bool title = isalnum((unsigned char)c) || c == '.' || c == '_';
        if (!title) {
            space |= 1;
            continue;
        }
        if (space == 1) o += '-';
        space = 0;
        o += c;
        if (c == '.')
            while (i + 1 < s.size() && s[i + 1] == '.') i++;
    }
    while (!o.empty() && (o.back() == '.' || o.back() == '-')) o.pop_back();
    return o;
}

namespace {

// ── objects ──

bool load_obj(Git& g, const git_oid* id, Obj& o, bool data) {
    G<git_odb> odb;
    if (git_repository_odb(odb.out(), g.repo) < 0) return false;
    o.id = *id;
    size_t len = 0;
    if (git_odb_read_header(&len, &o.type, odb.get(), id) < 0) return false;
    o.size = len;
    o.ok = true;
    if (data || o.type == GIT_OBJECT_COMMIT || o.type == GIT_OBJECT_TAG) {
        G<git_odb_object> oo;
        if (git_odb_read(oo.out(), odb.get(), id) == 0) {
            o.data.assign((const char*)git_odb_object_data(oo.get()), git_odb_object_size(oo.get()));
            o.have_data = true;
        }
    }
    return true;
}

std::string header_value(const std::string& data, const char* key) {
    std::string k = std::string(key) + " ";
    size_t p = 0;
    while (p < data.size() && data[p] != '\n') {
        size_t eol = data.find('\n', p);
        if (eol == std::string::npos) eol = data.size();
        if (data.compare(p, k.size(), k) == 0) return data.substr(p + k.size(), eol - p - k.size());
        p = eol + 1;
    }
    return "";
}

std::vector<std::string> header_values(const std::string& data, const char* key) {
    std::vector<std::string> v;
    std::string k = std::string(key) + " ";
    size_t p = 0;
    while (p < data.size() && data[p] != '\n') {
        size_t eol = data.find('\n', p);
        if (eol == std::string::npos) eol = data.size();
        if (data.compare(p, k.size(), k) == 0) v.push_back(data.substr(p + k.size(), eol - p - k.size()));
        p = eol + 1;
    }
    return v;
}

// The packs' indexes (version 2), for where objects sit in them.
void read_packs(RefContext& x) {
    if (x.packs_read) return;
    x.packs_read = true;
    const char* common = git_repository_commondir(x.g.repo);
    std::string dir = x.g.vp(common ? common : git_repository_path(x.g.repo));
    if (!dir.empty() && dir.back() == '/') dir.pop_back();
    dir += "/objects/pack";
    std::vector<vfs::Entry> ents;
    vfs::list_dir(dir, ents);
    for (auto& e : ents) {
        if (e.name.size() < 5 || e.name.compare(e.name.size() - 4, 4, ".idx") != 0) continue;
        std::string idx;
        if (!vfs::read_file(dir + "/" + e.name, idx) || idx.size() < 8 + 256 * 4) continue;
        auto u32 = [&](size_t o) {
            return (uint32_t)(uint8_t)idx[o] << 24 | (uint32_t)(uint8_t)idx[o + 1] << 16 |
                   (uint32_t)(uint8_t)idx[o + 2] << 8 | (uint32_t)(uint8_t)idx[o + 3];
        };
        if (u32(0) != 0xff744f63 || u32(4) != 2) continue;
        uint32_t n = u32(8 + 255 * 4);
        size_t names = 8 + 256 * 4, offs = names + (size_t)n * 20 + (size_t)n * 4, large = offs + (size_t)n * 4;
        if (idx.size() < large) continue;
        RefContext::Pack pk;
        pk.path = dir + "/" + e.name.substr(0, e.name.size() - 4) + ".pack";
        pk.size = vfs::stat(pk.path).size;
        for (uint32_t i = 0; i < n; i++) {
            uint64_t off = u32(offs + (size_t)i * 4);
            if (off & 0x80000000u) {
                size_t lo = large + (size_t)(off & 0x7fffffffu) * 8;
                if (lo + 8 > idx.size()) continue;
                off = (uint64_t)u32(lo) << 32 | u32(lo + 4);
            }
            git_oid id;
            git_oid_fromraw(&id, (const unsigned char*)idx.data() + names + (size_t)i * 20);
            pk.by_off.push_back({off, id});
        }
        std::sort(pk.by_off.begin(), pk.by_off.end(),
                  [](const std::pair<uint64_t, git_oid>& a, const std::pair<uint64_t, git_oid>& b) { return a.first < b.first; });
        x.packs.push_back(std::move(pk));
    }
}

// objectsize:disk and deltabase: the bytes an object takes where it is
// stored, and the object a packed delta is made against.
void disk_info(RefContext& x, const git_oid* id, uint64_t& disk, git_oid& base) {
    memset(&base, 0, sizeof base);
    disk = 0;
    std::string hx = x.g.hex(id);
    const char* common = git_repository_commondir(x.g.repo);
    std::string dir = x.g.vp(common ? common : git_repository_path(x.g.repo));
    if (!dir.empty() && dir.back() == '/') dir.pop_back();
    vfs::Stat st = vfs::stat(dir + "/objects/" + hx.substr(0, 2) + "/" + hx.substr(2));
    if (st.exists) {
        disk = st.size;
        return;
    }
    read_packs(x);
    for (auto& pk : x.packs) {
        for (size_t i = 0; i < pk.by_off.size(); i++) {
            if (!git_oid_equal(&pk.by_off[i].second, id)) continue;
            uint64_t off = pk.by_off[i].first;
            uint64_t next = i + 1 < pk.by_off.size() ? pk.by_off[i + 1].first : (pk.size >= 20 ? pk.size - 20 : off);
            disk = next > off ? next - off : 0;
            FILE* f = fopen(x.g.gp(pk.path).c_str(), "rb");
            if (!f) return;
            unsigned char hdr[64];
            size_t got = 0;
            if (fseek(f, (long)off, SEEK_SET) == 0) got = fread(hdr, 1, sizeof hdr, f);
            fclose(f);
            size_t p = 0;
            if (!got) return;
            int type = (hdr[0] >> 4) & 7;
            while (p < got && (hdr[p] & 0x80)) p++;
            p++;
            if (type == 7 && p + 20 <= got) {
                git_oid_fromraw(&base, hdr + p);
            } else if (type == 6 && p < got) {
                uint64_t rel = hdr[p] & 0x7f;
                while (p < got && (hdr[p] & 0x80)) {
                    p++;
                    rel = ((rel + 1) << 7) | (hdr[p] & 0x7f);
                }
                uint64_t boff = off - rel;
                for (auto& e : pk.by_off)
                    if (e.first == boff) base = e.second;
            }
            return;
        }
    }
}

// The values that come from an object (the ref's own, or with `deref` the
// one its tag points at) for every atom that wants them.
void object_values(RefContext& x, const RefFormat::Impl& f, RefItem& it, const Obj& o, bool deref, std::string& die) {
    Git& g = x.g;
    Parts parts;
    bool parted = false;
    auto msgparts = [&]() -> Parts& {
        if (!parted) parts = split_message(o.data), parted = true;
        return parts;
    };
    for (size_t i = 0; i < f.atoms.size(); i++) {
        const Atom& a = f.atoms[i];
        if (a.deref != deref) continue;
        std::string& v = it.vals[i];
        uint64_t& num = it.nums[i];
        bool commit = o.type == GIT_OBJECT_COMMIT, tag = o.type == GIT_OBJECT_TAG;
        switch (a.type) {
        case OBJECTTYPE: v = git_object_type2string(o.type); break;
        case OBJECTSIZE:
            if (a.disk) {
                git_oid b;
                disk_info(x, &o.id, num, b);
            } else {
                num = o.size;
            }
            v = std::to_string(num);
            break;
        case DELTABASE: {
            uint64_t d;
            git_oid b;
            disk_info(x, &o.id, d, b);
            v = g.hex(&b);
            break;
        }
        case OBJECTNAME:
            if (deref) v = a.abbrev ? g.abbrev(&o.id, a.abbrev > 0 ? a.abbrev : 7) : g.hex(&o.id);
            break;
        case TREE:
        case PARENT:
        case NUMPARENT: {
            if (!commit) break;
            std::vector<std::string> ids = a.type == TREE ? std::vector<std::string>{header_value(o.data, "tree")}
                                                          : header_values(o.data, "parent");
            if (a.type == NUMPARENT) {
                num = ids.size();
                v = std::to_string(num);
                break;
            }
            for (auto& h : ids) {
                git_oid id;
                if (git_oid_fromstr(&id, h.c_str()) < 0) continue;
                if (!v.empty()) v += " ";
                v += a.abbrev ? g.abbrev(&id, a.abbrev > 0 ? a.abbrev : 7) : h;
            }
            break;
        }
        case OBJECT: if (tag) v = header_value(o.data, "object"); break;
        case TYPE: if (tag) v = header_value(o.data, "type"); break;
        case TAG: if (tag) v = header_value(o.data, "tag"); break;
        case AUTHOR: case AUTHORNAME: case AUTHOREMAIL: case AUTHORDATE:
        case COMMITTER: case COMMITTERNAME: case COMMITTEREMAIL: case COMMITTERDATE:
        case TAGGER: case TAGGERNAME: case TAGGEREMAIL: case TAGGERDATE:
        case CREATOR: case CREATORDATE: {
            std::string who = person_of(a.type);
            if (who == "creator") who = tag ? "tagger" : "committer";
            if ((who == "tagger" && !tag) || ((who == "author" || who == "committer") && !commit)) break;
            int part = person_part(a.type);
            if (a.has_arg && part == 0 && a.type != CREATOR) break;   // git leaves %(author:x) empty
            std::string line = find_wholine(o.data, who);
            if (a.mailmap && part != 3) line = apply_mailmap(x, line);
            if (part == 0) v = line;
            else if (part == 1) v = name_of(line);
            else if (part == 2) v = email_of(line, a);
            else {
                std::string mode = "default", err;
                if (a.has_arg && !date_mode(a.arg, mode, err)) {
                    die = err;
                    return;
                }
                v = date_value(g, line, mode, num);
            }
            break;
        }
        case DESCRIBE: {
            if (!commit && !tag) break;
            std::vector<std::string> args = a.describe;
            args.push_back(g.hex(&o.id));
            size_t o0 = g.c.out.size(), e0 = g.c.err.size();
            int rc = g.cmd_describe(args);
            std::string d = g.c.out.substr(o0);
            g.c.out.resize(o0);
            g.c.err.resize(e0);
            if (rc == 0) {
                while (!d.empty() && isspace((unsigned char)d.back())) d.pop_back();
                v = d;
            }
            break;
        }
        case SUBJECT: case BODY: case TRAILERS: case CONTENTS: {
            if (!commit && !tag) break;
            Parts& p = msgparts();
            switch (a.contents) {
            case C_SUB: v = join_subject(p.all.substr(p.sub, p.sublen)); break;
            case C_SUB_SANITIZE: v = sanitize_subject(p.all.substr(p.sub, p.sublen)); break;
            case C_BODY_DEP: v = p.all.substr(p.body, p.bodylen); break;
            case C_LENGTH: v = std::to_string(p.all.size()); break;
            case C_BODY: v = p.all.substr(p.body, p.nonsiglen); break;
            case C_SIG: v = p.sig; break;
            case C_LINES: {
                std::string m = p.all.substr(0, p.body + p.nonsiglen);
                size_t s = 0;
                for (int n = 0; n < a.lines && s < m.size(); n++) {
                    if (n) v += "\n    ";
                    size_t nl = m.find('\n', s);
                    v += m.substr(s, nl == std::string::npos ? std::string::npos : nl - s);
                    if (nl == std::string::npos) break;
                    s = nl + 1;
                }
                break;
            }
            case C_TRAILERS: {
                TrailerFormat tf;
                tf.only = a.tr.only, tf.unfold = a.tr.unfold, tf.key_only = a.tr.key_only;
                tf.value_only = a.tr.value_only, tf.filter = a.tr.filter, tf.keys = a.tr.keys;
                tf.has_sep = a.tr.has_sep, tf.sep = a.tr.sep, tf.has_kvsep = a.tr.has_kvsep, tf.kvsep = a.tr.kvsep;
                v = format_trailers(p.all, tf);
                break;
            }
            default: v = p.all;
            }
            break;
        }
        case SIGNATURE:
            if (!commit) break;
            // No gpg on the console: an unsigned commit grades N, a signed one can't be checked (E).
            if (a.sig == 1) v = header_value(o.data, "gpgsig").empty() && header_value(o.data, "gpgsig-sha256").empty() ? "N" : "E";
            else if (a.sig == 6) v = "undefined";
            break;
        case RAW:
            if (a.raw_size) {
                num = o.size;
                v = std::to_string(o.size);
            } else if (o.have_data) {
                v = o.data;
            }
            break;
        default: break;
        }
    }
}

bool wants_data(const RefFormat::Impl& f, bool deref) {
    for (auto& a : f.atoms)
        if (a.deref == deref && a.type == RAW && !a.raw_size) return true;
    return false;
}
bool wants_object(const RefFormat::Impl& f, bool deref) {
    for (auto& a : f.atoms) {
        if (a.deref != deref) continue;
        switch (a.type) {
        case REFNAME: case SYMREF: case UPSTREAM: case PUSH: case FLAG: case HEAD: case COLOR: case WORKTREEPATH:
        case ALIGN: case END: case IF: case THEN: case ELSE: case REST: case AHEADBEHIND:
            break;
        case OBJECTNAME:
            if (deref) return true;
            break;
        default: return true;
        }
    }
    return false;
}

// Every atom's value for a ref (once); false with git's message in `die`.
bool fill_ref(RefContext& x, const RefFormat::Impl& f, RefItem& it, std::string& die) {
    if (it.filled) return true;
    it.filled = true;
    Git& g = x.g;
    it.vals.assign(f.atoms.size(), "");
    it.nums.assign(f.atoms.size(), 0);
    for (size_t i = 0; i < f.atoms.size(); i++) {
        const Atom& a = f.atoms[i];
        std::string& v = it.vals[i];
        switch (a.type) {
        case REFNAME:
            v = it.kind == 5 ? it.desc : show_ref(g, a, it.name);   // git branch's detached HEAD: its description
            if (a.deref) v += "^{}";
            break;
        case SYMREF:
            v = it.symref.empty() ? "" : show_ref(g, a, it.symref);
            if (a.deref) v += "^{}";
            break;
        case WORKTREEPATH:
            if (it.kind == 1) {
                read_worktrees(x);
                auto w = x.wt.find(it.name);
                if (w != x.wt.end()) v = w->second;
            }
            break;
        case UPSTREAM: case PUSH: v = remote_value(x, a, it); break;
        case COLOR: v = a.color; break;
        case FLAG:
            if (!it.symref.empty()) v = "symref";
            if (it.packed) v += v.empty() ? "packed" : ",packed";
            break;
        case OBJECTNAME:
            if (!a.deref) v = a.abbrev ? g.abbrev(&it.id, a.abbrev > 0 ? a.abbrev : 7) : g.hex(&it.id);
            break;
        case HEAD:
            if (!x.head_read) {
                x.head_read = true;
                G<git_reference> h;
                if (git_reference_lookup(h.out(), g.repo, "HEAD") == 0)
                    x.head = git_reference_type(h.get()) == GIT_REFERENCE_SYMBOLIC ? git_reference_symbolic_target(h.get())
                                                                                     : "HEAD";
            }
            v = x.head == it.name ? "*" : " ";
            break;
        case AHEADBEHIND: {
            G<git_object> o;
            if (git_object_lookup(o.out(), g.repo, &it.id, GIT_OBJECT_ANY) < 0) break;
            G<git_object> pc;
            if (git_object_peel(pc.out(), o.get(), GIT_OBJECT_COMMIT) < 0) break;
            size_t ah = 0, bh = 0;
            git_graph_ahead_behind(&ah, &bh, g.repo, git_object_id(pc.get()), &a.base);
            v = std::to_string(ah) + " " + std::to_string(bh);
            break;
        }
        default: break;
        }
    }
    if (!wants_object(f, false) && !wants_object(f, true)) return true;
    Obj o;
    if (!load_obj(g, &it.id, o, wants_data(f, false))) {
        die = "missing object " + g.hex(&it.id) + " for " + it.name;
        return false;
    }
    object_values(x, f, it, o, false, die);
    if (!die.empty()) return false;
    if (o.type != GIT_OBJECT_TAG || !wants_object(f, true)) return true;
    git_oid target;
    if (git_oid_fromstr(&target, header_value(o.data, "object").c_str()) < 0) return true;
    Obj d;
    if (!load_obj(g, &target, d, wants_data(f, true))) return true;
    object_values(x, f, it, d, true, die);
    return die.empty();
}

// ── output ──

std::string quote_value(const std::string& s, int style) {
    std::string o;
    switch (style) {
    case 1:   // shell
        o = "'";
        for (char c : s) {
            if (c == '\'' || c == '!') {
                o += "'\\";
                o += c;
                o += "'";
            } else {
                o += c;
            }
        }
        return o + "'";
    case 2:   // perl
    case 4:   // python
        o = "'";
        for (char c : s) {
            if (style == 4 && c == '\n') {
                o += "\\n";
                continue;
            }
            if (c == '\'' || c == '\\') o += '\\';
            o += c;
        }
        return o + "'";
    case 8:   // tcl
        o = "\"";
        for (char c : s) {
            switch (c) {
            case '[': case ']': case '{': case '}': case '$': case '\\': case '"': o += '\\'; o += c; break;
            case '\f': o += "\\f"; break;
            case '\r': o += "\\r"; break;
            case '\n': o += "\\n"; break;
            case '\t': o += "\\t"; break;
            case '\v': o += "\\v"; break;
            default: o += c;
            }
        }
        return o + "\"";
    }
    return s;
}

std::string align_text(const std::string& s, int width, int pos) {
    int w = utf8_width(s);
    if (w >= width) return s;
    int pad = width - w;
    if (pos == 0) return s + std::string((size_t)pad, ' ');
    if (pos == 2) return std::string((size_t)pad, ' ') + s;
    int left = pad / 2;
    return std::string((size_t)left, ' ') + s + std::string((size_t)(pad - left), ' ');
}

}   // namespace

// One ref through the format; false with git's message (die).
bool format_ref(RefContext& x, const RefFormat& fmt, RefItem& it, std::string& out, std::string& die) {
    const RefFormat::Impl& f = *fmt.p;
    if (!fill_ref(x, f, it, die)) return false;
    struct Ite {
        const Atom* a;
        bool then_seen = false, else_seen = false, ok = false;
    };
    struct Frame {
        std::string out;
        int kind = 0;   // 0 top, 1 align, 2 if (then part), 3 else part
        const Atom* a = nullptr;
        int ite = -1;
    };
    std::vector<Ite> ites;
    std::vector<Frame> st(1);
    for (auto& s : f.segs) {
        if (!s.atom) {
            st.back().out += s.lit;
            continue;
        }
        const Atom& a = f.atoms[(size_t)s.idx];
        switch (a.type) {
        case ALIGN: {
            Frame fr;
            fr.kind = 1;
            fr.a = &a;
            st.push_back(fr);
            break;
        }
        case IF: {
            ites.push_back(Ite{&a});
            Frame fr;
            fr.kind = 2;
            fr.ite = (int)ites.size() - 1;
            st.push_back(fr);
            break;
        }
        case THEN: {
            Frame& cur = st.back();
            if (cur.ite < 0) {
                die = "format: %(then) atom used without a %(if) atom";
                return false;
            }
            Ite& t = ites[(size_t)cur.ite];
            if (t.then_seen) {
                die = "format: %(then) atom used more than once";
                return false;
            }
            if (t.else_seen) {
                die = "format: %(then) atom used after %(else)";
                return false;
            }
            t.then_seen = true;
            if (t.a->cmp == 1) t.ok = cur.out == t.a->cmpstr;
            else if (t.a->cmp == 2) t.ok = cur.out != t.a->cmpstr;
            else t.ok = cur.out.find_first_not_of(" \t\n\r\f\v") != std::string::npos;
            cur.out.clear();
            break;
        }
        case ELSE: {
            Frame& cur = st.back();
            if (cur.ite < 0) {
                die = "format: %(else) atom used without a %(if) atom";
                return false;
            }
            Ite& t = ites[(size_t)cur.ite];
            if (!t.then_seen) {
                die = "format: %(else) atom used without a %(then) atom";
                return false;
            }
            if (t.else_seen) {
                die = "format: %(else) atom used more than once";
                return false;
            }
            t.else_seen = true;
            Frame fr;
            fr.kind = 3;
            fr.ite = cur.ite;
            st.push_back(fr);
            break;
        }
        case END: {
            if (st.size() == 1) {
                die = "format: %(end) atom used without corresponding atom";
                return false;
            }
            if (st.back().kind == 1) {
                st.back().out = align_text(st.back().out, st.back().a->width, st.back().a->pos);
            } else {
                Ite& t = ites[(size_t)st.back().ite];
                if (!t.then_seen) {
                    die = "format: %(if) atom used without a %(then) atom";
                    return false;
                }
                if (t.else_seen) {
                    // The else part sits on the then part: keep the one the condition picked.
                    std::string else_out = std::move(st.back().out);
                    st.pop_back();
                    if (!t.ok) st.back().out = std::move(else_out);
                } else if (!t.ok) {
                    st.back().out.clear();
                }
            }
            if (st.size() == 2) st.back().out = quote_value(st.back().out, x.quote);
            std::string done = std::move(st.back().out);
            st.pop_back();
            st.back().out += done;
            break;
        }
        default: {
            const std::string& v = it.vals[(size_t)s.idx];
            st.back().out += st.size() == 1 ? quote_value(v, x.quote) : v;
        }
        }
    }
    if (st.size() > 1) {
        die = "format: %(end) atom missing";
        return false;
    }
    out = st[0].out;
    if (f.reset_at_eol) out += "\033[m";
    return true;
}

namespace {

// One atom (the text inside %( )), parsed into the format's list; false
// with git's message in err (a bad color's error is printed already).
bool parse_atom(Git& g, RefFormat::Impl& f, const std::string& text, bool color_on, int& idx, std::string& err) {
    for (size_t i = 0; i < f.atoms.size(); i++)
        if (f.atoms[i].text == text) {
            idx = (int)i;
            return true;
        }
    Atom a;
    a.text = text;
    size_t p = 0;
    if (!text.empty() && text[0] == '*') a.deref = true, p = 1;
    size_t colon = text.find(':', p);
    std::string name = text.substr(p, colon == std::string::npos ? std::string::npos : colon - p);
    int t = -1;
    for (int k = 0; k < AT_COUNT; k++)
        if (name == kAtomNames[k]) t = k;
    if (t < 0) {
        err = "unknown field name: " + text;
        return false;
    }
    a.type = (At)t;
    if (colon != std::string::npos) {
        a.arg = text.substr(colon + 1);
        a.has_arg = !a.arg.empty();
    }
    const std::string& arg = a.arg;
    bool has = a.has_arg;
    auto no_args = [&]() {
        if (!has) return true;
        err = "%(" + name + ") does not take arguments";
        return false;
    };
    auto bad = [&](const std::string& what) {
        err = "unrecognized %(" + name + ") argument: " + what;
        return false;
    };
    switch (a.type) {
    case REFNAME:
    case SYMREF:
        if (has && !parse_refname_opt(a, arg, name, err)) return false;
        break;
    case OBJECTTYPE: case HEAD: case BODY: case DELTABASE:
        if (!no_args()) return false;
        if (a.type == BODY) a.contents = C_BODY_DEP;
        break;
    case REST:
        if (!no_args()) return false;
        break;
    case OBJECTSIZE:
        if (has) {
            if (arg == "disk") a.disk = true;
            else return bad(arg);
        }
        break;
    case OBJECTNAME: case TREE: case PARENT:
        if (has) {
            unsigned n = 0;
            if (arg == "short") a.abbrev = -1;
            else if (starts(arg, "short=")) {
                if (!parse_uint(arg.substr(6), n) || n == 0) {
                    err = "positive value expected '" + arg.substr(6) + "' in %(" + text + ")";
                    return false;
                }
                a.abbrev = (int)std::min(std::max(n, 4u), 40u);
            } else {
                return bad(arg);
            }
        }
        break;
    case AUTHORNAME: case COMMITTERNAME: case TAGGERNAME:
        if (has) {
            if (arg == "mailmap") a.mailmap = true;
            else return bad(arg);
        }
        break;
    case AUTHOREMAIL: case COMMITTEREMAIL: case TAGGEREMAIL:
        if (has) {
            for (auto& o : split(arg, ',')) {
                if (o == "trim") a.trim = true;
                else if (o == "localpart") a.localpart = true;
                else if (o == "mailmap") a.mailmap = true;
                else return bad(arg);
            }
        }
        break;
    case DESCRIBE: {
        size_t q = 0;
        const char* ends = ",";
        while (has && q < arg.size()) {
            size_t at = q;
            bool hv, b = false;
            std::string v;
            if (take_bool(arg, q, "tags", ends, b)) {
                if (b) a.describe.push_back("--tags");
            } else if (take_opt(arg, q, "abbrev", ends, hv, v)) {
                std::string rest = arg.substr(arg.find('=', at) == std::string::npos ? arg.size() : arg.find('=', at) + 1);
                if (v.empty()) {
                    err = "argument expected for describe:abbrev";
                    return false;
                }
                char* e = nullptr;
                long n = strtol(v.c_str(), &e, 10);
                if (n < 0) {
                    err = "positive value expected describe:abbrev=" + rest;
                    return false;
                }
                if (!e || *e) {
                    err = "cannot fully parse describe:abbrev=" + rest;
                    return false;
                }
                a.describe.push_back("--abbrev=" + v);
            } else if (take_opt(arg, q, "match", ends, hv, v)) {
                if (v.empty()) {
                    err = "value expected describe:match=";
                    return false;
                }
                a.describe.push_back("--match=" + v);
            } else if (take_opt(arg, q, "exclude", ends, hv, v)) {
                if (v.empty()) {
                    err = "value expected describe:exclude=";
                    return false;
                }
                a.describe.push_back("--exclude=" + v);
            } else {
                return bad(arg.substr(at));
            }
        }
        break;
    }
    case SUBJECT:
        a.contents = C_SUB;
        if (has) {
            if (arg == "sanitize") a.contents = C_SUB_SANITIZE;
            else return bad(arg);
        }
        break;
    case TRAILERS:
        a.contents = C_TRAILERS;
        if (has && !parse_trailer_opts(arg + ")", a.tr, err)) return false;
        break;
    case CONTENTS:
        if (has) {
            unsigned n = 0;
            if (arg == "body") a.contents = C_BODY;
            else if (arg == "size") a.contents = C_LENGTH;
            else if (arg == "signature") a.contents = C_SIG;
            else if (arg == "subject") a.contents = C_SUB;
            else if (arg == "trailers") a.contents = C_TRAILERS;
            else if (starts(arg, "trailers:")) {
                a.contents = C_TRAILERS;
                std::string to = arg.substr(9);
                if (!to.empty() && !parse_trailer_opts(to + ")", a.tr, err)) return false;
            } else if (starts(arg, "lines=")) {
                if (!parse_uint(arg.substr(6), n)) {
                    err = "positive value expected contents:lines=" + arg.substr(6);
                    return false;
                }
                a.contents = C_LINES;
                a.lines = (int)n;
            } else {
                return bad(arg);
            }
        }
        break;
    case SIGNATURE:
        if (has) {
            static const char* opts[] = {"grade", "signer", "key", "fingerprint", "primarykeyfingerprint", "trustlevel"};
            a.sig = 0;
            for (int k = 0; k < 6; k++)
                if (arg == opts[k]) a.sig = k + 1;
            if (!a.sig) return bad(arg);
        }
        break;
    case RAW:
        if (has) {
            if (arg == "size") a.raw_size = true;
            else return bad(arg);
        }
        break;
    case UPSTREAM:
    case PUSH:
        if (has) {
            for (auto& s : split(arg, ',')) {
                if (s == "track") a.rr = 1;
                else if (s == "trackshort") a.rr = 2;
                else if (s == "nobracket") a.nobracket = true;
                else if (s == "remotename") a.rr = 3;
                else if (s == "remoteref") a.rr = 4;
                else {
                    a.rr = 0;
                    if (!parse_refname_opt(a, arg, name, err)) return false;
                }
            }
        }
        break;
    case COLOR:
        if (!has) {
            err = "expected format: %(color:<color>)";
            return false;
        }
        if (!parse_color_spec(arg, a.color)) {
            g.c.err += "error: invalid color value: " + arg + "\n";
            err = "unrecognized color: %(color:" + arg + ")";
            return false;
        }
        if (!color_on) a.color.clear();
        break;
    case ALIGN: {
        if (!has) {
            err = "expected format: %(align:<width>,<position>)";
            return false;
        }
        bool have_width = false;
        auto position = [](const std::string& s, int& out) {
            if (s == "left") out = 0;
            else if (s == "middle") out = 1;
            else if (s == "right") out = 2;
            else return false;
            return true;
        };
        for (auto& s : split(arg, ',')) {
            unsigned w = 0;
            if (starts(s, "position=")) {
                if (!position(s.substr(9), a.pos)) {
                    err = "unrecognized position:" + s.substr(9);
                    return false;
                }
            } else if (starts(s, "width=")) {
                if (!parse_uint(s.substr(6), w)) {
                    err = "unrecognized width:" + s.substr(6);
                    return false;
                }
                a.width = (int)w;
                have_width = true;
            } else if (position(s, a.pos)) {
            } else if (parse_uint(s, w)) {
                a.width = (int)w;
                have_width = true;
            } else {
                return bad(s);
            }
        }
        if (!have_width) {
            err = "positive width expected with the %(align) atom";
            return false;
        }
        break;
    }
    case IF:
        if (has) {
            if (starts(arg, "equals=")) a.cmp = 1, a.cmpstr = arg.substr(7);
            else if (starts(arg, "notequals=")) a.cmp = 2, a.cmpstr = arg.substr(10);
            else return bad(arg);
        }
        break;
    case AHEADBEHIND: {
        if (!has) {
            err = "expected format: %(ahead-behind:<committish>)";
            return false;
        }
        G<git_object> o(g.rev(arg));
        G<git_object> pc;
        if (!o || git_object_peel(pc.out(), o.get(), GIT_OBJECT_COMMIT) < 0) {
            err = "failed to find '" + arg + "'";
            return false;
        }
        a.base = *git_object_id(pc.get());
        break;
    }
    default: break;   // the rest take no options (and ignore any)
    }
    f.atoms.push_back(a);
    idx = (int)f.atoms.size() - 1;
    return true;
}

}   // namespace

// ── RefFormat ──

RefFormat::RefFormat() : p(new Impl) {}
RefFormat::~RefFormat() { delete p; }

int RefFormat::parse(Git& g, const std::string& fmt, int quote, bool color_on, bool reject_rest) {
    std::string lit;
    bool color_last = false;
    for (size_t i = 0; i < fmt.size(); i++) {
        if (fmt[i] == '%' && i + 1 < fmt.size() && fmt[i + 1] == '%') {
            lit += '%';
            i++;
            continue;
        }
        if (fmt.compare(i, 2, "%(") != 0) {
            lit += fmt[i];
            continue;
        }
        size_t end = fmt.find(')', i);
        if (end == std::string::npos) {
            g.error("malformed format string " + fmt.substr(i));
            return 129;
        }
        if (!lit.empty()) p->segs.push_back({false, lit, -1}), lit.clear();
        std::string text = fmt.substr(i + 2, end - i - 2), err;
        int idx = -1;
        if (!parse_atom(g, *p, text, color_on, idx, err)) return g.fatal(err);
        const Atom& a = p->atoms[(size_t)idx];
        if (a.type == REST && reject_rest) return g.fatal("this command reject atom %(" + text + ")");
        if (a.type == RAW && !a.raw_size && (quote == 1 || quote == 4 || quote == 8))
            return g.fatal("--format=" + text + " cannot be used with --python, --shell, --tcl");
        if (a.type == COLOR) color_last = a.arg != "reset";
        p->segs.push_back({true, "", idx});
        i = end;
    }
    if (!lit.empty()) p->segs.push_back({false, lit, -1});
    p->reset_at_eol = color_last && color_on;
    return 0;
}

int RefFormat::add_atom(Git& g, const std::string& text, int& idx) {
    std::string err;
    if (!parse_atom(g, *p, text, false, idx, err)) return g.fatal(err);
    return 0;
}

bool RefFormat::numeric(int idx) const { return numeric_atom(p->atoms[(size_t)idx].type); }

// ── the refs ──

std::vector<WorktreeInfo> list_worktrees(Git& g, bool all) {
    std::vector<WorktreeInfo> v;
    const char* common = git_repository_commondir(g.repo);
    std::string cdir = g.vp(common ? common : git_repository_path(g.repo));
    while (cdir.size() > 1 && cdir.back() == '/') cdir.pop_back();
    auto head_of = [&](const std::string& gitdir, WorktreeInfo& w) {
        std::string h;
        if (!vfs::read_file(gitdir + "/HEAD", h)) return;
        h = trim(h);
        if (starts(h, "ref: ")) {
            w.branch = h.substr(5);
            git_oid id;
            if (git_reference_name_to_id(&id, g.repo, w.branch.c_str()) == 0) w.head = id, w.has_head = true;
        } else if (git_oid_fromstr(&w.head, h.c_str()) == 0) {
            w.detached = w.has_head = true;
        }
    };
    // The main work tree: the folder around the common git dir, or the repository itself when bare.
    WorktreeInfo m;
    m.gitdir = cdir;
    G<git_repository> main;
    bool bare = false;
    if (git_repository_open_ext(main.out(), g.gp(cdir).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) == 0) {
        bare = git_repository_is_bare(main.get());
        const char* wd = git_repository_workdir(main.get());
        m.path = wd ? g.vp(wd) : cdir;
    } else {
        m.path = cdir;
    }
    while (m.path.size() > 1 && m.path.back() == '/') m.path.pop_back();
    m.bare = bare;
    head_of(cdir, m);
    v.push_back(m);
    std::vector<vfs::Entry> ents;
    vfs::list_dir(cdir + "/worktrees", ents);
    std::sort(ents.begin(), ents.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
    for (auto& e : ents) {
        if (!e.is_dir) continue;
        WorktreeInfo w;
        w.name = e.name;
        w.gitdir = cdir + "/worktrees/" + e.name;
        std::string lk;
        if (vfs::read_file(w.gitdir + "/locked", lk)) {
            w.locked = true;
            w.lock_reason = trim(lk);
        }
        // git lists a linked work tree only when its gitdir file names a place.
        std::string gd;
        bool have = vfs::read_file(w.gitdir + "/gitdir", gd);
        gd = trim(gd);
        if (!have || gd.empty()) {
            if (!all) continue;
            w.prunable = !w.locked;
            w.prune_reason = have ? "invalid gitdir file" : "gitdir file does not exist";
        } else {
            std::string vg = g.vp(gd);
            w.path = vfs::dirname(vg);
            if (!w.locked && !vfs::exists(vg)) {
                w.prunable = true;
                w.prune_reason = "gitdir file points to non-existent location";
            }
        }
        head_of(w.gitdir, w);
        v.push_back(w);
    }
    return v;
}

std::string worktree_using(Git& g, const std::string& ref, bool skip_self) {
    for (auto& w : list_worktrees(g)) {
        if (w.bare || (skip_self && w.gitdir == g.gitdir)) continue;
        if (!w.detached && w.branch == ref) return w.path;
        // A rebase there works on the branch too.
        for (const char* d : {"/rebase-merge/head-name", "/rebase-apply/head-name"}) {
            std::string hn;
            if (w.detached && vfs::read_file(w.gitdir + d, hn) && trim(hn) == ref) return w.path;
        }
        // So does a bisect that started on it.
        std::string bs;
        if (vfs::exists(w.gitdir + "/BISECT_LOG") && vfs::read_file(w.gitdir + "/BISECT_START", bs)) {
            bs = trim(bs);
            if (!bs.empty() && (bs == ref || "refs/heads/" + bs == ref)) return w.path;
        }
    }
    return "";
}

std::string short_ref_name(Git& g, const std::string& ref) { return shorten_ref(g, ref); }

bool approxidate(const std::string& s, int64_t& out) {
    int64_t now = (int64_t)time(nullptr);
    if (parse_date(s, now, false, out)) return true;
    std::string sp = s;
    for (char& ch : sp)
        if (ch == '.' || ch == '_') ch = ' ';
    return sp != s && parse_date(sp, now, false, out);
}

namespace {

bool match_ref(const std::vector<std::string>& pats, const std::string& name, bool icase) {
    for (auto& p : pats) {
        size_t n = p.size();
        // The prefix is matched as typed; only the glob ignores case.
        if (n && n <= name.size() && strncmp(name.c_str(), p.c_str(), n) == 0 &&
            (n == name.size() || name[n] == '/' || p[n - 1] == '/'))
            return true;
        if (wildmatch(p.c_str(), name.c_str(), kWmPathname | (icase ? kWmCasefold : 0)) == 0) return true;
    }
    return false;
}

}   // namespace

bool list_refs(Git& g, const RefFilter& f, std::vector<RefItem>& out) {
    // Refs in packed-refs, for %(flag).
    std::set<std::string> packed;
    const char* common = git_repository_commondir(g.repo);
    std::string cdir = g.vp(common ? common : git_repository_path(g.repo));
    while (cdir.size() > 1 && cdir.back() == '/') cdir.pop_back();
    std::string pr;
    if (vfs::read_file(cdir + "/packed-refs", pr))
        for (auto& l : split(pr, '\n'))
            if (l.size() > 41 && l[0] != '#' && l[0] != '^') packed.insert(trim(l.substr(41)));
    G<git_reference_iterator> it;
    if (git_reference_iterator_new(it.out(), g.repo) < 0) return false;
    git_reference* r;
    while (git_reference_next(&r, it.get()) == 0) {
        G<git_reference> ref(r), res;
        RefItem item;
        item.name = git_reference_name(r);
        if (!starts(item.name, "refs/")) continue;
        if (git_reference_type(r) == GIT_REFERENCE_SYMBOLIC) {
            item.symref = git_reference_symbolic_target(r);
            if (git_reference_resolve(res.out(), r) < 0) continue;   // dangling: git leaves it out
            item.id = *git_reference_target(res.get());
        } else {
            if (!git_reference_target(r)) continue;
            item.id = *git_reference_target(r);
        }
        if (!f.patterns.empty() && !match_ref(f.patterns, item.name, f.icase)) continue;
        if (!f.excludes.empty() && match_ref(f.excludes, item.name, f.icase)) continue;
        if (!f.points_at.empty()) {
            bool hit = false;
            git_oid cur = item.id;
            for (int depth = 0; depth < 32 && !hit; depth++) {
                for (auto& p : f.points_at)
                    if (git_oid_equal(&p, &cur)) hit = true;
                G<git_object> o;
                if (hit || git_object_lookup(o.out(), g.repo, &cur, GIT_OBJECT_ANY) < 0 ||
                    git_object_type(o.get()) != GIT_OBJECT_TAG)
                    break;
                cur = *git_tag_target_id((git_tag*)o.get());
            }
            if (!hit) continue;
        }
        if (!f.merged.empty() || !f.no_merged.empty() || !f.contains.empty() || !f.no_contains.empty()) {
            G<git_object> o, pc;
            if (git_object_lookup(o.out(), g.repo, &item.id, GIT_OBJECT_ANY) < 0 ||
                git_object_peel(pc.out(), o.get(), GIT_OBJECT_COMMIT) < 0)
                continue;
            const git_oid* c = git_object_id(pc.get());
            auto reach = [&](const git_oid* from, const git_oid* to) {   // `to` is in from's history
                return git_oid_equal(from, to) || git_graph_descendant_of(g.repo, from, to) == 1;
            };
            bool keep = true;
            if (!f.merged.empty()) {
                bool any = false;
                for (auto& m : f.merged) any = any || reach(&m, c);
                keep = keep && any;
            }
            for (auto& m : f.no_merged) keep = keep && !reach(&m, c);
            if (!f.contains.empty()) {
                bool any = false;
                for (auto& m : f.contains) any = any || reach(c, &m);
                keep = keep && any;
            }
            for (auto& m : f.no_contains) keep = keep && !reach(c, &m);
            if (!keep) continue;
        }
        item.kind = starts(item.name, "refs/heads/") ? 1 : starts(item.name, "refs/remotes/") ? 2
                    : starts(item.name, "refs/tags/")  ? 3 : 4;
        item.packed = packed.count(item.name) && !vfs::exists(cdir + "/" + item.name);
        out.push_back(std::move(item));
    }
    return true;
}

namespace {

// Which of versionsort.suffix's suffixes a name has where two names part
// (`off`): the one starting first, the longer at the same place; -1 for none.
int suffix_rank(const std::string& name, const std::vector<std::string>& sfx, size_t off) {
    int best = -1;
    long best_start = (long)off, best_len = -1;
    for (size_t i = 0; i < sfx.size(); i++) {
        long n = (long)sfx[i].size();
        long from = n < (long)off ? (long)off - n : 0;
        long to = best_len < n ? best_start : best_start - 1;
        for (long q = from; q <= to; q++)
            if (name.compare((size_t)q, (size_t)n, sfx[i]) == 0) {
                best = (int)i;
                best_start = q;
                best_len = n;
                break;
            }
    }
    return best;
}

// glibc's strverscmp, which git's versioncmp builds on, with git's
// prerelease suffixes (v2.0-rc1 before v2.0 with versionsort.suffix=-rc).
int verscmp(const std::string& a, const std::string& b, const std::vector<std::string>* sfx = nullptr) {
    // States: S_N normal, S_I comparing integral part, S_F fractional, S_Z idem but with leading zeros.
    enum { S_N = 0x0, S_I = 0x3, S_F = 0x6, S_Z = 0x9 };
    enum { CMP = 2, LEN = 3 };
    static const unsigned char next_state[] = {
        /* S_N */ S_N, S_I, S_Z,
        /* S_I */ S_N, S_I, S_I,
        /* S_F */ S_N, S_F, S_F,
        /* S_Z */ S_N, S_F, S_Z};
    static const signed char result_type[] = {
        /* S_N */ CMP, CMP, CMP, CMP, LEN, CMP, CMP, CMP, CMP,
        /* S_I */ CMP, -1, -1, +1, LEN, LEN, +1, LEN, LEN,
        /* S_F */ CMP, CMP, CMP, CMP, CMP, CMP, CMP, CMP, CMP,
        /* S_Z */ CMP, +1, +1, -1, CMP, CMP, -1, CMP, CMP};
    const unsigned char* p1 = (const unsigned char*)a.c_str();
    const unsigned char* p2 = (const unsigned char*)b.c_str();
    if (p1 == p2) return 0;
    auto cls = [](unsigned char c) { return (c == '0') + (isdigit(c) != 0); };
    unsigned char c1 = *p1++, c2 = *p2++;
    int state = S_N + cls(c1);
    int diff;
    while ((diff = c1 - c2) == 0) {
        if (c1 == '\0') return diff;
        state = next_state[state];
        c1 = *p1++;
        c2 = *p2++;
        state += cls(c1);
    }
    if (sfx && !sfx->empty()) {
        size_t off = (size_t)(p1 - (const unsigned char*)a.c_str()) - 1;
        int r1 = suffix_rank(a, *sfx, off), r2 = suffix_rank(b, *sfx, off);
        if ((r1 >= 0 || r2 >= 0) && r1 != r2) return r1 >= 0 && r2 >= 0 ? r1 - r2 : r1 >= 0 ? -1 : 1;
    }
    state = result_type[state * 3 + cls(c2)];
    switch (state) {
    case CMP: return diff;
    case LEN:
        while (isdigit(*p1++))
            if (!isdigit(*p2++)) return 1;
        return isdigit(*p2) ? -1 : diff;
    default: return state;
    }
}

}   // namespace

int version_compare(const std::string& a, const std::string& b, const std::vector<std::string>* suffixes) {
    return verscmp(a, b, suffixes);
}

bool sort_refs(RefContext& x, const RefFormat& fmt, const std::vector<SortKey>& keys, bool icase,
               std::vector<RefItem>& items, std::string& die) {
    if (items.size() > 1)
        for (auto& it : items)
            if (!fill_ref(x, *fmt.p, it, die)) return false;
    std::vector<std::string> sfx = x.g.cfg_multi("versionsort.suffix");
    if (sfx.empty()) sfx = x.g.cfg_multi("versionsort.prereleaseSuffix");
    std::stable_sort(items.begin(), items.end(), [&](const RefItem& a, const RefItem& b) {
        if ((a.kind == 5) != (b.kind == 5)) return a.kind == 5;   // git branch: a detached HEAD first
        for (auto& k : keys) {
            int cmp;
            const std::string &va = a.vals[(size_t)k.atom], &vb = b.vals[(size_t)k.atom];
            if (k.version) cmp = verscmp(va, vb, &sfx);
            else if (!fmt.numeric(k.atom)) cmp = icase ? strcasecmp(va.c_str(), vb.c_str()) : va.compare(vb);
            else {
                uint64_t na = a.nums[(size_t)k.atom], nb = b.nums[(size_t)k.atom];
                cmp = na < nb ? -1 : na > nb ? 1 : 0;
            }
            if (cmp) return (k.reverse ? -cmp : cmp) < 0;
        }
        return (icase ? strcasecmp(a.name.c_str(), b.name.c_str()) : a.name.compare(b.name)) < 0;
    });
    return true;
}

int parse_sort_key(Git& g, RefFormat& fmt, const std::string& spec, SortKey& k) {
    std::string s = spec;
    k.reverse = k.version = false;
    if (starts(s, "-")) k.reverse = true, s = s.substr(1);
    if (starts(s, "version:")) k.version = true, s = s.substr(8);
    else if (starts(s, "v:")) k.version = true, s = s.substr(2);
    return fmt.add_atom(g, s, k.atom);
}

// ── git for-each-ref ──

int Git::cmd_for_each_ref(std::vector<std::string> a) {
    if (!open(false)) return 128;
    int quote = 0, count = 0, color = -1;
    bool omit_empty = false, icase = false, from_stdin = false;
    std::string format = "%(objectname) %(objecttype)\t%(refname)";
    std::vector<std::string> sorts, pats;
    RefFilter filt;
    struct Opt {
        const char* name;
        bool neg;   // takes --no-
    };
    static const Opt opts[] = {{"shell", true},       {"perl", true},          {"python", true},   {"tcl", true},
                               {"omit-empty", true},  {"count", true},         {"format", true},   {"color", true},
                               {"exclude", true},     {"sort", true},          {"points-at", true}, {"merged", false},
                               {"no-merged", false},  {"contains", false},     {"no-contains", false},
                               {"ignore-case", true}, {"stdin", true}};
    auto usage_err = [&](const std::string& msg) {
        c.err += "error: " + msg + "\n" + kUsage;
        return 129;
    };
    auto commit_arg = [&](const std::string& spec, const char* opt, bool must, std::vector<git_oid>& into) -> int {
        G<git_object> o(rev(spec));
        if (!o) {
            if (must) return fatal("malformed object name " + spec);
            return error("malformed object name " + spec, 129);
        }
        G<git_object> pc;
        if (git_object_peel(pc.out(), o.get(), GIT_OBJECT_COMMIT) < 0) {
            G<git_object> peeled;
            git_object_peel(peeled.out(), o.get(), GIT_OBJECT_ANY);
            git_object* fin = o.get();
            while (git_object_type(fin) == GIT_OBJECT_TAG) {
                G<git_object> t;
                if (git_tag_target(t.out(), (git_tag*)fin) < 0) break;
                peeled = std::move(t);
                fin = peeled.get();
            }
            c.err += "error: object " + hex(git_object_id(fin)) + " is a " + git_object_type2string(git_object_type(fin)) +
                     ", not a commit\n";
            if (must) return error(std::string("option `") + opt + "' must point to a commit", 129);
            return error("no such commit " + spec, 129);
        }
        into.push_back(*git_object_id(pc.get()));
        return 0;
    };
    std::vector<std::string> rest;
    bool dashdash = false;
    for (size_t i = 0; i < a.size(); i++) {
        std::string s = a[i];
        if (dashdash || s.size() < 2 || s[0] != '-') {
            rest.push_back(s);
            continue;
        }
        if (s == "--") {
            dashdash = true;
            continue;
        }
        if (s[1] != '-') {
            // Short options, bundled: -s, -p.
            for (size_t k = 1; k < s.size(); k++) {
                if (s[k] == 's') quote |= 1;
                else if (s[k] == 'p') quote |= 2;
                else if (s[k] == 'h') {
                    c.out += kUsage;
                    return 129;
                } else {
                    return usage_err(std::string("unknown switch `") + s[k] + "'");
                }
            }
            continue;
        }
        std::string body = s.substr(2), val;
        bool has_val = false;
        size_t eq = body.find('=');
        std::string key = eq == std::string::npos ? body : body.substr(0, eq);
        if (eq != std::string::npos) val = body.substr(eq + 1), has_val = true;
        if (key == "help") {
            c.out += kUsage;
            return 129;
        }
        // The option, its --no- form, or a unique abbreviation of either.
        std::string name;
        bool unset = false;
        const Opt *found = nullptr, *amb1 = nullptr, *amb2 = nullptr;
        bool f_unset = false, a1_unset = false, a2_unset = false;
        for (auto& o : opts) {
            if (key == o.name) {
                found = &o;
                f_unset = false;
                amb1 = amb2 = nullptr;
                break;
            }
            if (o.neg && starts(key, "no-") && key.substr(3) == o.name) {
                found = &o;
                f_unset = true;
                amb1 = amb2 = nullptr;
                break;
            }
            bool pre = strncmp(o.name, key.c_str(), key.size()) == 0;
            bool npre = o.neg && starts(key, "no-") && strncmp(o.name, key.c_str() + 3, key.size() - 3) == 0;
            if (pre || npre) {
                if (amb2) amb1 = amb2, a1_unset = a2_unset;
                amb2 = &o;
                a2_unset = !pre;
            }
        }
        if (!found && amb1)
            return usage_err("ambiguous option: " + body + " (could be --" + (a1_unset ? "no-" : "") + amb1->name +
                             " or --" + (a2_unset ? "no-" : "") + amb2->name + ")");
        if (!found && amb2) found = amb2, f_unset = a2_unset;
        if (!found) return usage_err("unknown option `" + body + "'");
        name = found->name;
        unset = f_unset;
        bool needs_val = !unset && (name == "count" || name == "format" || name == "exclude" || name == "sort" ||
                                    name == "points-at");
        bool lastarg_default = !unset && (name == "merged" || name == "no-merged" || name == "contains" ||
                                          name == "no-contains");
        if (!needs_val && !lastarg_default && has_val && name != "color")
            return error("option `" + std::string(unset ? "no-" : "") + name + "' takes no value", 129);
        if (unset && has_val) return error("option `no-" + name + "' takes no value", 129);
        if ((needs_val || lastarg_default) && !has_val) {
            if (i + 1 < a.size()) val = a[++i], has_val = true;
            else if (lastarg_default) val = "HEAD", has_val = true;
            else return error("option `" + name + "' requires a value", 129);
        }
        if (name == "shell") quote = unset ? quote & ~1 : quote | 1;
        else if (name == "perl") quote = unset ? quote & ~2 : quote | 2;
        else if (name == "python") quote = unset ? quote & ~4 : quote | 4;
        else if (name == "tcl") quote = unset ? quote & ~8 : quote | 8;
        else if (name == "omit-empty") omit_empty = !unset;
        else if (name == "ignore-case") icase = !unset;
        else if (name == "stdin") from_stdin = !unset;
        else if (name == "count") {
            if (unset) count = 0;
            else {
                char* e = nullptr;
                long n = strtol(val.c_str(), &e, 10);
                if (e && *e) return error("option `count' expects a numerical value", 129);
                count = (int)n;
            }
        } else if (name == "format") format = unset ? "%(objectname) %(objecttype)\t%(refname)" : val;
        else if (name == "color") {
            if (unset) color = 0;
            else if (!has_val || strcasecmp(val.c_str(), "always") == 0) color = 1;
            else if (strcasecmp(val.c_str(), "never") == 0) color = 0;
            else if (strcasecmp(val.c_str(), "auto") == 0) color = -1;
            else return error("option `color' expects \"always\", \"auto\", or \"never\"", 129);
        } else if (name == "exclude") {
            if (unset) filt.excludes.clear();
            else filt.excludes.push_back(val);
        } else if (name == "sort") {
            if (unset) sorts.clear();
            else sorts.push_back(val);
        } else if (name == "points-at") {
            if (unset) filt.points_at.clear();
            else {
                G<git_object> o(rev(val));
                if (!o) return error("malformed object name '" + val + "'", 129);
                filt.points_at.push_back(*git_object_id(o.get()));
            }
        } else if (name == "merged") {
            if (int rc = commit_arg(val, "merged", true, filt.merged)) return rc;
        } else if (name == "no-merged") {
            if (int rc = commit_arg(val, "no-merged", true, filt.no_merged)) return rc;
        } else if (name == "contains") {
            if (int rc = commit_arg(val, "contains", false, filt.contains)) return rc;
        } else if (name == "no-contains") {
            if (int rc = commit_arg(val, "no-contains", false, filt.no_contains)) return rc;
        }
    }
    if (count < 0) return usage_err("invalid --count argument: `" + std::to_string(count) + "'");
    if (quote & (quote - 1)) return usage_err("more than one quoting style?");
    bool color_on = color == 1 || (color < 0 && c.tty && c.sh->get("TERM") != "dumb");
    RefFormat fmt;
    if (int rc = fmt.parse(*this, format, quote, color_on, true)) {
        if (rc == 129) c.err += kUsage;
        return rc;
    }
    std::vector<SortKey> keys;
    if (sorts.empty()) sorts.push_back("refname");
    for (auto it = sorts.rbegin(); it != sorts.rend(); ++it) {
        SortKey k;
        if (int rc = parse_sort_key(*this, fmt, *it, k)) return rc;
        keys.push_back(k);
    }
    if (from_stdin) {
        if (!rest.empty()) return fatal("unknown arguments supplied with --stdin");
        for (auto& l : split(*c.in, '\n')) {
            std::string p = l;
            if (!p.empty() && p.back() == '\r') p.pop_back();
            filt.patterns.push_back(p);
        }
        if (!c.in->empty() && c.in->back() == '\n') filt.patterns.pop_back();
    } else {
        filt.patterns = rest;
    }
    filt.icase = icase;
    std::vector<RefItem> items;
    list_refs(*this, filt, items);
    RefContext ctx(*this);
    ctx.color = color_on;
    ctx.quote = quote;
    std::string die;
    if (!sort_refs(ctx, fmt, keys, icase, items, die)) return fatal(die);
    size_t n = items.size();
    if (count && (size_t)count < n) n = (size_t)count;
    for (size_t i = 0; i < n; i++) {
        std::string line;
        if (!format_ref(ctx, fmt, items[i], line, die)) return fatal(die);
        if (!line.empty() || !omit_empty) c.out += line + "\n";
    }
    return 0;
}

}   // namespace oc::nxsh::git
