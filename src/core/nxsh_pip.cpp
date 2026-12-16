// nxsh_pip.cpp — pip: wheels for python3 (nxsh_python.cpp), from PyPI or any
// package index.
//
// nxsh's own pip, not PyPA's (which would need to run as Python and to build
// packages). It reads an index's simple API (PEP 691 JSON, or PEP 503 HTML:
// PyPI's, or --index-url's), --find-links folders and pages, and wheel files
// or URLs; resolves versions (PEP 440), specifiers and markers (PEP 508);
// and installs into python3's site-packages (PEP 427, RECORD, INSTALLER
// "nxsh", REQUESTED, console scripts in python/bin). It takes wheels only,
// as pip --only-binary :all: does, and only wheels that run anywhere
// (py3-none-any and the like): CPython here is WebAssembly, and nothing
// builds C code on the console.
//
//   pip install [-U] [--no-deps] [--pre] [--force-reinstall] [-t DIR] [-r FILE]
//               [-i URL] [--extra-index-url URL] [--no-index] [-f DIR|URL]
//               [--dry-run] [-q] REQUIREMENT|WHEEL...
//   pip download [-d DIR] ...   pip uninstall [-y] NAME...
//   pip list [-o] [--format columns|freeze|json]   pip freeze   pip show [-f] NAME...
//   pip check   pip hash FILE...

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "ecma_regex.hpp"
#include "http.hpp"
#include "json.hpp"
#include "nxsh_cmd.hpp"
#include "nxsh_python.hpp"
#include "nxsh_tty.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

#ifndef APP_VERSION
#define APP_VERSION "0.0.0-dev"
#endif

namespace oc::nxsh {

namespace {

const char kDefaultIndex[] = "https://pypi.org/simple";

// PEP 503's name: lower case, runs of "-", "_" and "." as one "-".
std::string canon(const std::string& n) {
    std::string o;
    bool sep = false;
    for (char ch : n) {
        if (ch == '-' || ch == '_' || ch == '.') {
            sep = true;
            continue;
        }
        if (sep && !o.empty()) o += '-';
        sep = false;
        o += (char)tolower((unsigned char)ch);
    }
    return o;
}

bool all_digits(const std::string& s) {
    if (s.empty()) return false;
    for (char ch : s)
        if (!isdigit((unsigned char)ch)) return false;
    return true;
}

int64_t to_num(const std::string& s) {
    int64_t v = 0;
    for (char ch : s) {
        if (v > (INT64_MAX - 9) / 10) return INT64_MAX;
        v = v * 10 + (ch - '0');
    }
    return v;
}

// ─── PEP 440 versions ────────────────────────────────────────────────────────

struct Version {
    bool ok = false;
    int64_t epoch = 0;
    std::vector<int64_t> rel;
    int pre_l = -1;             // 0 a, 1 b, 2 rc; -1 none
    int64_t pre_n = 0;
    int64_t post = -1;          // -1 none
    int64_t dev = -1;           // -1 none
    std::vector<std::string> local;
    bool is_pre() const { return pre_l >= 0 || dev >= 0; }
    bool is_post() const { return post >= 0; }
    std::string str() const {
        std::string s;
        if (epoch) s += std::to_string(epoch) + "!";
        for (size_t i = 0; i < rel.size(); i++) s += (i ? "." : "") + std::to_string(rel[i]);
        if (pre_l >= 0) s += std::string(pre_l == 0 ? "a" : pre_l == 1 ? "b" : "rc") + std::to_string(pre_n);
        if (post >= 0) s += ".post" + std::to_string(post);
        if (dev >= 0) s += ".dev" + std::to_string(dev);
        if (!local.empty()) s += "+" + join(local, ".");
        return s;
    }
};

bool parse_version(const std::string& text, Version& v) {
    thread_local EcmaRegex re;
    if (!re.ok()) {
        std::string err;
        re.compile(R"(^\s*v?(?:([0-9]+)!)?([0-9]+(?:\.[0-9]+)*)(?:[-_.]?(alpha|beta|preview|pre|rc|a|b|c)[-_.]?([0-9]+)?)?)"
                   R"((?:-([0-9]+)|[-_.]?(post|rev|r)[-_.]?([0-9]+)?)?(?:[-_.]?(dev)[-_.]?([0-9]+)?)?)"
                   R"((?:\+([a-z0-9]+(?:[-_.][a-z0-9]+)*))?\s*$)",
                   EcmaRegex::kIcase, err);
    }
    std::vector<long> mv;
    v = Version();
    if (text.size() > 200 || !re.search(text, &mv)) return false;
    struct Group {
        const std::string* t;
        long b, e;
        bool matched;
        std::string str() const { return matched ? t->substr((size_t)b, (size_t)(e - b)) : std::string(); }
    };
    auto m = [&](int i) { return Group{&text, mv[2 * i], mv[2 * i + 1], mv[2 * i] >= 0}; };
    if (m(1).matched) v.epoch = to_num(m(1).str());
    for (auto& p : split(m(2).str(), '.')) v.rel.push_back(to_num(p));
    if (m(3).matched) {
        std::string l = to_lower(m(3).str());
        v.pre_l = (l == "a" || l == "alpha") ? 0 : (l == "b" || l == "beta") ? 1 : 2;
        v.pre_n = m(4).matched ? to_num(m(4).str()) : 0;
    }
    if (m(5).matched) v.post = to_num(m(5).str());
    else if (m(6).matched) v.post = m(7).matched ? to_num(m(7).str()) : 0;
    if (m(8).matched) v.dev = m(9).matched ? to_num(m(9).str()) : 0;
    if (m(10).matched)
        for (auto& p : split(to_lower(m(10).str()), '.')) {
            for (auto& q : split(replace_all(p, "_", "-"), '-')) v.local.push_back(all_digits(q) ? std::to_string(to_num(q)) : q);
        }
    v.ok = true;
    return true;
}

int cmp_i(int64_t a, int64_t b) { return a < b ? -1 : a > b ? 1 : 0; }

int compare(const Version& a, const Version& b, bool with_local = true) {
    if (int c = cmp_i(a.epoch, b.epoch)) return c;
    size_t n = std::max(a.rel.size(), b.rel.size());
    for (size_t i = 0; i < n; i++)
        if (int c = cmp_i(i < a.rel.size() ? a.rel[i] : 0, i < b.rel.size() ? b.rel[i] : 0)) return c;
    // A dev release of a final one (1.0.dev1) comes before its pre-releases.
    auto pre = [](const Version& v, int64_t& l, int64_t& k) {
        if (v.pre_l < 0 && v.post < 0 && v.dev >= 0) l = -1, k = 0;
        else if (v.pre_l < 0) l = 3, k = 0;
        else l = v.pre_l, k = v.pre_n;
    };
    int64_t al, ak, bl, bk;
    pre(a, al, ak);
    pre(b, bl, bk);
    if (int c = cmp_i(al, bl)) return c;
    if (int c = cmp_i(ak, bk)) return c;
    if (int c = cmp_i(a.post, b.post)) return c;
    if (int c = cmp_i(a.dev < 0 ? INT64_MAX : a.dev, b.dev < 0 ? INT64_MAX : b.dev)) return c;
    if (!with_local) return 0;
    if (a.local.empty() || b.local.empty()) return cmp_i(!a.local.empty(), !b.local.empty());
    for (size_t i = 0; i < std::min(a.local.size(), b.local.size()); i++) {
        const std::string &x = a.local[i], &y = b.local[i];
        bool xn = all_digits(x), yn = all_digits(y);
        if (xn != yn) return xn ? 1 : -1;
        if (xn) {
            if (int c = cmp_i(to_num(x), to_num(y))) return c;
        } else if (x != y) {
            return x < y ? -1 : 1;
        }
    }
    return cmp_i((int64_t)a.local.size(), (int64_t)b.local.size());
}

bool same_base(const Version& a, const Version& b) {
    Version x = a, y = b;
    x.pre_l = y.pre_l = -1;
    x.post = y.post = x.dev = y.dev = -1;
    x.local.clear();
    y.local.clear();
    return compare(x, y) == 0;
}

// ─── Specifiers ──────────────────────────────────────────────────────────────

struct Spec {
    std::string op, ver;
    Version v;
    bool wild = false;
    std::string str() const { return op + ver; }
};

// The release numbers of prefix lead the candidate's (zeros added).
bool prefix_match(const Version& prefix, const Version& c) {
    if (prefix.epoch != c.epoch) return false;
    for (size_t i = 0; i < prefix.rel.size(); i++)
        if ((i < c.rel.size() ? c.rel[i] : 0) != prefix.rel[i]) return false;
    return true;
}

bool spec_match(const Spec& s, const Version& c) {
    if (s.op == "===") return to_lower(c.str()) == to_lower(trim(s.ver));
    Version pub = c;
    pub.local.clear();
    if (s.op == "==" || s.op == "!=") {
        bool eq = s.wild ? prefix_match(s.v, pub) : !s.v.local.empty() ? compare(c, s.v) == 0 : compare(pub, s.v) == 0;
        return s.op == "==" ? eq : !eq;
    }
    if (s.op == "~=") {
        Version p;
        p.epoch = s.v.epoch;
        p.rel.assign(s.v.rel.begin(), s.v.rel.end() - 1);
        return compare(pub, s.v) >= 0 && prefix_match(p, pub);
    }
    int k = compare(pub, s.v);
    if (s.op == "<=") return k <= 0;
    if (s.op == ">=") return k >= 0;
    if (s.op == "<") return k < 0 && !(!s.v.is_pre() && c.is_pre() && same_base(c, s.v));
    if (s.op == ">")
        return k > 0 && !(!s.v.is_post() && c.is_post() && same_base(c, s.v)) && !(!c.local.empty() && same_base(c, s.v));
    return false;
}

bool parse_spec(const std::string& text, Spec& s) {
    std::string t = trim(text);
    static const char* ops[] = {"===", "~=", "==", "!=", "<=", ">=", "<", ">"};
    for (const char* op : ops) {
        if (!starts_with(t, op)) continue;
        s.op = op;
        s.ver = trim(t.substr(strlen(op)));
        if (s.ver.empty()) return false;
        if (s.op == "===") return true;
        std::string v = s.ver;
        if ((s.op == "==" || s.op == "!=") && ends_with(v, ".*")) {
            s.wild = true;
            v.resize(v.size() - 2);
        }
        if (!parse_version(v, s.v)) return false;
        if (s.op == "~=" && s.v.rel.size() < 2) return false;
        return true;
    }
    return false;
}

bool parse_specs(const std::string& text, std::vector<Spec>& out) {
    out.clear();
    if (trim(text).empty()) return true;
    for (auto& part : split(text, ',')) {
        Spec s;
        if (!parse_spec(part, s)) return false;
        out.push_back(s);
    }
    return true;
}

// "<4,>=2.5", as pip writes a specifier set (sorted).
std::string specs_str(const std::vector<Spec>& specs) {
    std::vector<std::string> v;
    for (auto& s : specs) v.push_back(s.str());
    std::sort(v.begin(), v.end());
    return join(v, ",");
}

// A set's specifiers allow pre-releases when one of them names one.
bool specs_name_pre(const std::vector<Spec>& specs) {
    for (auto& s : specs)
        if ((s.op == "==" || s.op == ">=" || s.op == "<=" || s.op == "~=" || s.op == "===") && s.v.is_pre()) return true;
    return false;
}

bool specs_match(const std::vector<Spec>& specs, const Version& v) {
    for (auto& s : specs)
        if (!spec_match(s, v)) return false;
    return true;
}

// ─── PEP 508 markers ─────────────────────────────────────────────────────────

using Env = std::map<std::string, std::string>;

class Marker {
public:
    Marker(const std::string& text, const Env& env) : s_(text), env_(env) {}
    // False when the marker can't be read.
    bool eval(bool& out) {
        try {
            out = parse_or();
            skip();
            return i_ == s_.size();
        } catch (int) {
            return false;
        }
    }

private:
    void skip() {
        while (i_ < s_.size() && isspace((unsigned char)s_[i_])) i_++;
    }
    bool word(const char* w) {
        skip();
        size_t n = strlen(w);
        if (s_.compare(i_, n, w) != 0) return false;
        if (i_ + n < s_.size() && (isalnum((unsigned char)s_[i_ + n]) || s_[i_ + n] == '_')) return false;
        i_ += n;
        return true;
    }
    bool parse_or() {
        bool v = parse_and();
        while (word("or")) v = parse_and() || v;
        return v;
    }
    bool parse_and() {
        bool v = parse_expr();
        while (word("and")) v = parse_expr() && v;
        return v;
    }
    // A value: a quoted string, or a variable (its name kept in var).
    std::string value(std::string& var) {
        skip();
        var.clear();
        if (i_ >= s_.size()) throw 1;
        char q = s_[i_];
        if (q == '"' || q == '\'') {
            size_t e = s_.find(q, i_ + 1);
            if (e == std::string::npos) throw 1;
            std::string v = s_.substr(i_ + 1, e - i_ - 1);
            i_ = e + 1;
            return v;
        }
        size_t b = i_;
        while (i_ < s_.size() && (isalnum((unsigned char)s_[i_]) || s_[i_] == '_' || s_[i_] == '.')) i_++;
        var = s_.substr(b, i_ - b);
        static const std::map<std::string, std::string> legacy = {
            {"os.name", "os_name"}, {"sys.platform", "sys_platform"}, {"platform.version", "platform_version"},
            {"platform.machine", "platform_machine"}, {"platform.python_implementation", "platform_python_implementation"},
            {"python_implementation", "platform_python_implementation"}};
        auto l = legacy.find(var);
        if (l != legacy.end()) var = l->second;
        auto it = env_.find(var);
        if (it == env_.end()) throw 1;
        return it->second;
    }
    std::string op() {
        skip();
        static const char* ops[] = {"===", "==", "!=", "<=", ">=", "~=", "<", ">"};
        for (const char* o : ops)
            if (s_.compare(i_, strlen(o), o) == 0) {
                i_ += strlen(o);
                return o;
            }
        if (word("in")) return "in";
        if (word("not")) {
            if (!word("in")) throw 1;
            return "not in";
        }
        throw 1;
    }
    bool parse_expr() {
        skip();
        if (i_ < s_.size() && s_[i_] == '(') {
            i_++;
            bool v = parse_or();
            skip();
            if (i_ >= s_.size() || s_[i_] != ')') throw 1;
            i_++;
            return v;
        }
        std::string lv, rv;
        std::string l = value(lv);
        std::string o = op();
        std::string r = value(rv);
        if (o == "in") return r.find(l) != std::string::npos;
        if (o == "not in") return r.find(l) == std::string::npos;
        if (lv == "extra" || rv == "extra") {
            l = canon(l);
            r = canon(r);
        } else if (o != "===") {
            Spec s;
            Version v;
            if (parse_spec(o + r, s) && parse_version(l, v)) return spec_match(s, v);
        }
        if (o == "==" || o == "===") return l == r;
        if (o == "!=") return l != r;
        return false;
    }

    std::string s_;
    const Env& env_;
    size_t i_ = 0;
};

// ─── Requirements ────────────────────────────────────────────────────────────

struct Req {
    std::string text;              // as given
    std::string name, key;         // as written; canon(name)
    std::set<std::string> extras;  // canon
    std::vector<Spec> specs;
    std::string url;               // "name @ URL", or a wheel's file or URL
    std::string marker;
    std::vector<std::string> hashes;   // --hash sha256 values
    std::string from;              // the package that asked for it
    bool top = false;
    bool wheel_arg = false;        // a wheel's file or URL (url), as name==version
    // As pip shows it ("idna<4,>=2.5", "pkg@ URL"; markers left out).
    std::string str() const {
        std::string s = name;
        if (!extras.empty()) s += "[" + join(std::vector<std::string>(extras.begin(), extras.end()), ",") + "]";
        if (!url.empty() && !wheel_arg) s += "@ " + url;
        else s += specs_str(specs);
        return s;
    }
};

bool parse_req(const std::string& text, Req& r, std::string& err) {
    r = Req();
    r.text = trim(text);
    const std::string& s = r.text;
    size_t i = 0;
    auto skip = [&] { while (i < s.size() && isspace((unsigned char)s[i])) i++; };
    size_t b = i;
    while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '_' || s[i] == '.')) i++;
    r.name = s.substr(b, i - b);
    if (r.name.empty() || !isalnum((unsigned char)r.name[0]) || !isalnum((unsigned char)r.name.back())) {
        err = "Invalid requirement: '" + s + "'";
        return false;
    }
    r.key = canon(r.name);
    skip();
    if (i < s.size() && s[i] == '[') {
        size_t e = s.find(']', i);
        if (e == std::string::npos) {
            err = "Invalid requirement: '" + s + "': no ] after the extras";
            return false;
        }
        for (auto& x : split(s.substr(i + 1, e - i - 1), ','))
            if (!trim(x).empty()) r.extras.insert(canon(trim(x)));
        i = e + 1;
        skip();
    }
    std::string rest;
    if (i < s.size() && s[i] == '@') {
        i++;
        skip();
        size_t e = i;
        while (e < s.size() && !isspace((unsigned char)s[e])) e++;
        r.url = s.substr(i, e - i);
        i = e;
        skip();
        if (i < s.size() && s[i] != ';') {
            err = "Invalid requirement: '" + s + "'";
            return false;
        }
    } else {
        size_t e = s.find(';', i);
        std::string sp = trim(s.substr(i, e == std::string::npos ? std::string::npos : e - i));
        if (!sp.empty() && sp[0] == '(') {
            if (sp.back() != ')') {
                err = "Invalid requirement: '" + s + "'";
                return false;
            }
            sp = sp.substr(1, sp.size() - 2);
        }
        if (!parse_specs(sp, r.specs)) {
            err = "Invalid requirement: '" + s + "'";
            return false;
        }
        i = e == std::string::npos ? s.size() : e;
    }
    if (i < s.size() && s[i] == ';') r.marker = trim(s.substr(i + 1));
    return true;
}

// ─── Wheels ──────────────────────────────────────────────────────────────────

struct WheelName {
    std::string name, version, build, py, abi, plat;
};

bool parse_wheel_name(const std::string& fn, WheelName& w) {
    if (!ends_with(to_lower(fn), ".whl")) return false;
    auto parts = split(fn.substr(0, fn.size() - 4), '-');
    if (parts.size() != 5 && parts.size() != 6) return false;
    w.name = parts[0];
    w.version = parts[1];
    w.build = parts.size() == 6 ? parts[2] : "";
    w.py = parts[parts.size() - 3];
    w.abi = parts[parts.size() - 2];
    w.plat = parts.back();
    return !w.name.empty() && !w.version.empty();
}

// How well a wheel's tags suit CPython 3.minor on WASI (lower is better), or
// -1: only pure-Python wheels (abi "none", platform "any") do.
int tag_rank(const WheelName& w, int minor) {
    bool abi = false, plat = false;
    for (auto& a : split(w.abi, '.')) abi |= a == "none";
    for (auto& p : split(w.plat, '.')) plat |= p == "any";
    if (!abi || !plat) return -1;
    int best = -1;
    for (auto& t : split(w.py, '.')) {
        int r = -1;
        if (t == "cp3" + std::to_string(minor)) r = 0;
        else if (t == "py3" + std::to_string(minor)) r = 1;
        else if (t == "py3") r = 2;
        else if (starts_with(t, "py3") && all_digits(t.substr(3)) && to_num(t.substr(3)) < minor) r = 3 + minor - (int)to_num(t.substr(3));
        if (r >= 0 && (best < 0 || r < best)) best = r;
    }
    return best;
}

// A source distribution's name and version ("pkg-1.0.tar.gz").
bool parse_sdist_name(const std::string& fn, const std::string& key, std::string& version) {
    std::string l = to_lower(fn), stem;
    for (const char* ext : {".tar.gz", ".zip", ".tar.bz2", ".tar.xz", ".tgz", ".tar"})
        if (ends_with(l, ext)) {
            stem = fn.substr(0, fn.size() - strlen(ext));
            break;
        }
    if (stem.empty()) return false;
    for (size_t d = stem.find('-'); d != std::string::npos; d = stem.find('-', d + 1)) {
        if (canon(stem.substr(0, d)) != key) continue;
        Version v;
        if (parse_version(stem.substr(d + 1), v)) {
            version = stem.substr(d + 1);
            return true;
        }
    }
    return false;
}

// ─── Index pages ─────────────────────────────────────────────────────────────

struct Link {
    std::string filename;
    std::string url;               // http(s), or a file's virtual path when local
    bool local = false;
    std::string sha256;
    std::string requires_python;
    bool yanked = false;
};

std::string pct_decode(const std::string& s) {
    std::string o;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2])) {
            o += (char)std::stoi(s.substr(i + 1, 2), nullptr, 16);
            i += 2;
        } else {
            o += s[i];
        }
    }
    return o;
}

bool has_scheme(const std::string& u) {
    size_t c = u.find(':');
    if (c == std::string::npos || c == 0) return false;
    for (size_t i = 0; i < c; i++)
        if (!isalnum((unsigned char)u[i]) && u[i] != '+' && u[i] != '-' && u[i] != '.') return false;
    return true;
}

bool is_http(const std::string& u) { return starts_with(to_lower(u), "http://") || starts_with(to_lower(u), "https://"); }

// ref against the page at base (RFC 3986, enough of it for index pages).
std::string url_join(const std::string& base, const std::string& ref) {
    if (has_scheme(ref)) return ref;
    size_t se = base.find("://");
    if (se == std::string::npos) return ref;
    std::string scheme = base.substr(0, se);
    size_t hs = se + 3, ps = base.find('/', hs);
    std::string host = base.substr(hs, ps == std::string::npos ? std::string::npos : ps - hs);
    if (starts_with(ref, "//")) return scheme + ":" + ref;
    std::string path = ps == std::string::npos ? "/" : base.substr(ps);
    path = path.substr(0, path.find_first_of("?#"));
    std::string tail;
    std::string r = ref;
    size_t q = r.find_first_of("?#");
    if (q != std::string::npos) {
        tail = r.substr(q);
        r = r.substr(0, q);
    }
    if (r.empty()) return scheme + "://" + host + path + tail;
    if (r[0] != '/') r = path.substr(0, path.rfind('/') + 1) + r;
    std::vector<std::string> out;
    auto segs = split(r, '/');
    for (size_t i = 0; i < segs.size(); i++) {
        const std::string& g = segs[i];
        if (g == ".") {
            if (i + 1 == segs.size()) out.push_back("");
        } else if (g == "..") {
            if (out.size() > 1) out.pop_back();
            if (i + 1 == segs.size()) out.push_back("");
        } else {
            out.push_back(g);
        }
    }
    std::string p = join(out, "/");
    if (p.empty() || p[0] != '/') p = "/" + p;
    return scheme + "://" + host + p + tail;
}

std::string url_filename(const std::string& url) {
    std::string u = url.substr(0, url.find_first_of("?#"));
    return pct_decode(u.substr(u.rfind('/') + 1));
}

void url_fragment_hash(const std::string& url, Link& l) {
    size_t h = url.find('#');
    if (h == std::string::npos) return;
    for (auto& kv : split(url.substr(h + 1), '&'))
        if (starts_with(kv, "sha256=")) l.sha256 = to_lower(kv.substr(7));
}

// The anchors of a PEP 503 page.
void parse_html_links(const std::string& html, const std::string& page_url, std::vector<Link>& out) {
    std::string low = to_lower(html);
    size_t i = 0;
    while ((i = low.find("<a", i)) != std::string::npos) {
        if (i + 2 < low.size() && !isspace((unsigned char)low[i + 2]) && low[i + 2] != '>') {
            i += 2;
            continue;
        }
        size_t e = low.find('>', i);
        if (e == std::string::npos) break;
        // Attributes.
        std::map<std::string, std::string> attrs;
        size_t p = i + 2;
        while (p < e) {
            while (p < e && isspace((unsigned char)html[p])) p++;
            size_t nb = p;
            while (p < e && !isspace((unsigned char)html[p]) && html[p] != '=' && html[p] != '/') p++;
            std::string name = low.substr(nb, p - nb);
            if (name.empty()) {
                p++;
                continue;
            }
            std::string val;
            while (p < e && isspace((unsigned char)html[p])) p++;
            if (p < e && html[p] == '=') {
                p++;
                while (p < e && isspace((unsigned char)html[p])) p++;
                if (p < e && (html[p] == '"' || html[p] == '\'')) {
                    char q = html[p];
                    size_t ve = html.find(q, p + 1);
                    if (ve == std::string::npos || ve > e) {
                        // A ">" inside the quotes.
                        ve = html.find(q, p + 1);
                        if (ve == std::string::npos) break;
                        e = low.find('>', ve);
                        if (e == std::string::npos) e = html.size();
                    }
                    val = html.substr(p + 1, ve - p - 1);
                    p = ve + 1;
                } else {
                    size_t vb = p;
                    while (p < e && !isspace((unsigned char)html[p])) p++;
                    val = html.substr(vb, p - vb);
                }
            }
            attrs[name] = html_unescape(val);
        }
        i = e + 1;
        auto h = attrs.find("href");
        if (h == attrs.end() || h->second.empty()) continue;
        Link l;
        l.url = url_join(page_url, h->second);
        l.filename = url_filename(l.url);
        url_fragment_hash(l.url, l);
        l.url = l.url.substr(0, l.url.find('#'));
        if (attrs.count("data-requires-python")) l.requires_python = attrs["data-requires-python"];
        l.yanked = attrs.count("data-yanked") > 0;
        if (!l.filename.empty()) out.push_back(l);
    }
}

void parse_json_links(const Json& j, const std::string& page_url, std::vector<Link>& out) {
    for (const Json& f : j["files"].elements()) {
        Link l;
        l.filename = f["filename"].str();
        l.url = url_join(page_url, f["url"].str());
        url_fragment_hash(l.url, l);
        l.url = l.url.substr(0, l.url.find('#'));
        std::string sha = f["hashes"]["sha256"].str();
        if (!sha.empty()) l.sha256 = to_lower(sha);
        l.requires_python = f["requires-python"].str();
        const Json& y = f["yanked"];
        l.yanked = y.is_bool() ? y.boolean() : y.is_string();
        if (!l.filename.empty()) out.push_back(l);
    }
}

// ─── Installed distributions ─────────────────────────────────────────────────

struct Dist {
    std::string name, version, summary, home_page, author, author_email, license, requires_python, metadata_version;
    std::vector<std::string> requires_dist;   // Requires-Dist
    std::set<std::string> provides_extra;     // canon
    std::vector<std::pair<std::string, std::string>> project_urls;
    std::string dist_info;                    // its folder's path
    std::string installer;
};

void parse_metadata(const std::string& text, Dist& d) {
    std::vector<std::pair<std::string, std::string>> hs;
    for (auto& line : split_lines(text)) {
        if (line.empty()) break;
        if ((line[0] == ' ' || line[0] == '\t') && !hs.empty()) {
            hs.back().second += "\n" + trim(line);
            continue;
        }
        size_t c = line.find(':');
        if (c == std::string::npos) continue;
        hs.push_back({to_lower(trim(line.substr(0, c))), trim(line.substr(c + 1))});
    }
    for (auto& [k, v] : hs) {
        if (k == "name") d.name = v;
        else if (k == "version") d.version = v;
        else if (k == "summary") d.summary = v;
        else if (k == "home-page") d.home_page = v;
        else if (k == "author") d.author = v;
        else if (k == "author-email") d.author_email = v;
        else if (k == "license" && d.license.empty()) d.license = v;
        else if (k == "license-expression") d.license = v;
        else if (k == "requires-python") d.requires_python = v;
        else if (k == "requires-dist") d.requires_dist.push_back(v);
        else if (k == "provides-extra") d.provides_extra.insert(canon(v));
        else if (k == "metadata-version") d.metadata_version = v;
        else if (k == "project-url") {
            size_t c = v.find(',');
            if (c != std::string::npos) d.project_urls.push_back({trim(v.substr(0, c)), trim(v.substr(c + 1))});
        }
    }
    if (d.home_page.empty())
        for (auto& [label, url] : d.project_urls)
            if (canon(label) == "homepage" || canon(label) == "home") {
                d.home_page = url;
                break;
            }
}

std::vector<Dist> installed_dists(const std::string& site) {
    std::vector<Dist> out;
    std::vector<vfs::Entry> list;
    vfs::list_dir(site, list);
    for (auto& e : list) {
        if (!e.is_dir || !ends_with(e.name, ".dist-info")) continue;
        std::string dir = vfs::join(site, e.name), text;
        if (!vfs::read_file(vfs::join(dir, "METADATA"), text, 4u << 20)) continue;
        Dist d;
        parse_metadata(text, d);
        if (d.name.empty()) continue;
        d.dist_info = dir;
        std::string inst;
        if (vfs::read_file(vfs::join(dir, "INSTALLER"), inst, 256)) d.installer = trim(inst);
        out.push_back(d);
    }
    std::sort(out.begin(), out.end(), [](const Dist& a, const Dist& b) { return canon(a.name) < canon(b.name); });
    return out;
}

const Dist* find_dist(const std::vector<Dist>& ds, const std::string& key) {
    for (auto& d : ds)
        if (canon(d.name) == key) return &d;
    return nullptr;
}

// RECORD's rows: path, hash ("sha256=…"), size.
std::vector<std::vector<std::string>> parse_record(const std::string& text) {
    std::vector<std::vector<std::string>> rows;
    for (auto& line : split_lines(text)) {
        if (trim(line).empty()) continue;
        std::vector<std::string> row;
        std::string cell;
        bool q = false;
        for (size_t i = 0; i < line.size(); i++) {
            char ch = line[i];
            if (q) {
                if (ch == '"' && i + 1 < line.size() && line[i + 1] == '"') cell += '"', i++;
                else if (ch == '"') q = false;
                else cell += ch;
            } else if (ch == '"') {
                q = true;
            } else if (ch == ',') {
                row.push_back(cell);
                cell.clear();
            } else {
                cell += ch;
            }
        }
        row.push_back(cell);
        rows.push_back(row);
    }
    return rows;
}

std::string csv_cell(const std::string& s) {
    if (s.find_first_of(",\"\n") == std::string::npos) return s;
    return "\"" + replace_all(s, "\"", "\"\"") + "\"";
}

// RECORD's hash: sha256, base64url without padding.
std::string record_hash(const std::string& data) {
    std::string hex = sha256_hex(data), raw;
    for (size_t i = 0; i + 1 < hex.size(); i += 2) raw += (char)std::stoi(hex.substr(i, 2), nullptr, 16);
    std::string b = base64_encode(raw);
    for (auto& ch : b) ch = ch == '+' ? '-' : ch == '/' ? '_' : ch;
    while (!b.empty() && b.back() == '=') b.pop_back();
    return "sha256=" + b;
}

// to, relative to the folder from ("../../bin/x").
std::string rel_path(const std::string& from, const std::string& to) {
    auto a = split(from, '/', false), b = split(to, '/', false);
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) i++;
    std::string r;
    for (size_t k = i; k < a.size(); k++) r += "../";
    for (size_t k = i; k < b.size(); k++) r += (k > i ? "/" : "") + b[k];
    return r;
}

// pip's sizes: "11 kB", "1.2 MB".
std::string pip_size(uint64_t n) {
    char buf[32];
    if (n > 1000 * 1000) snprintf(buf, sizeof buf, "%.1f MB", n / 1000.0 / 1000.0);
    else if (n > 10 * 1000) snprintf(buf, sizeof buf, "%d kB", (int)(n / 1000));
    else if (n > 1000) snprintf(buf, sizeof buf, "%.1f kB", n / 1000.0);
    else snprintf(buf, sizeof buf, "%d bytes", (int)n);
    return buf;
}

// ─── The command ─────────────────────────────────────────────────────────────

struct Chosen {
    std::string key, name, version;
    Version v;
    Link link;
    std::string file;              // the wheel's virtual path
    Dist meta;
    std::set<std::string> extras;
    std::vector<std::string> deps;  // keys
    bool keep = false;             // installed already, as wanted
    bool requested = false;
    Req req;
};

struct Pip {
    Cmd& c;
    bool quiet = false;
    std::string site, bin, data;   // where install puts things
    int minor = 15;
    Env env;
    std::string py_full;

    // install / download options
    std::vector<std::string> indexes{kDefaultIndex};
    std::vector<std::string> find_links;
    bool upgrade = false, eager = false, no_deps = false, pre = false, force = false, ignore_installed = false;
    bool dry_run = false, require_hashes = false, target = false;
    std::map<std::string, std::vector<Spec>> constraints;

    std::map<std::string, std::vector<Link>> page_cache;   // find-links pages
    std::string tmp;
    int downloads = 0;

    explicit Pip(Cmd& cmd) : c(cmd) {}
    ~Pip() {
        if (!tmp.empty()) vfs::remove_tree(tmp);
    }

    void say(const std::string& s) {
        if (quiet) return;
        live_out(c) += s;
        c.flush();
    }
    // A path as pip shows it: "./wheels/x.whl" under the working directory.
    std::string shown(const std::string& vp) {
        const std::string& cwd = c.sh->cwd;
        if (starts_with(vp, cwd == "/" ? "/" : cwd + "/")) return "./" + vp.substr(cwd == "/" ? 1 : cwd.size() + 1);
        return vp;
    }
    void warn(const std::string& s) { live_err(c, "WARNING: " + s + "\n"); }
    int error(const std::string& s, int code = 1) {
        live_err(c, "ERROR: " + s + "\n");
        return code;
    }
    std::string var(const std::string& n) {
        if (!c.sh->exported.count(n)) return "";
        auto it = c.sh->vars.find(n);
        return it == c.sh->vars.end() ? "" : it->second;
    }

    void setup_env(const std::string& version) {
        py_full = version.empty() ? "3.15.0" : version;
        auto parts = split(py_full, '.');
        if (parts.size() >= 2 && all_digits(parts[1])) minor = (int)to_num(parts[1]);
        std::string pv = "3." + std::to_string(minor);
        env = {{"os_name", "posix"}, {"sys_platform", "wasi"}, {"platform_machine", "wasm32"},
               {"platform_python_implementation", "CPython"}, {"platform_release", "0.0.0"}, {"platform_system", "wasi"},
               {"platform_version", "0.0.0"}, {"python_version", pv}, {"python_full_version", py_full},
               {"implementation_name", "cpython"}, {"implementation_version", py_full}, {"extra", ""}};
    }

    // A requirement's marker with each of the extras asked for.
    bool marker_ok(const Req& r, const std::set<std::string>& extras) {
        if (r.marker.empty()) return true;
        std::vector<std::string> es{""};
        es.insert(es.end(), extras.begin(), extras.end());
        for (auto& e : es) {
            Env en = env;
            en["extra"] = e;
            bool v = false;
            if (!Marker(r.marker, en).eval(v)) {
                warn("Ignoring a requirement with a marker that can't be read: " + r.text);
                return false;
            }
            if (v) return true;
        }
        return false;
    }

    bool python_ok(const std::string& requires_python) {
        if (requires_python.empty()) return true;
        std::vector<Spec> specs;
        Version v;
        if (!parse_specs(html_unescape(requires_python), specs) || !parse_version(py_full, v)) return true;
        return specs_match(specs, v);
    }

    std::string tmp_dir() {
        if (tmp.empty()) {
            tmp = vfs::join(vfs::join(vfs::home(), "tmp"), "pip-" + std::to_string(random_u64() % 1000000000ull));
            vfs::mkdirs(tmp);
        }
        return tmp;
    }

    http::Response get(const std::string& url, const std::string& accept) {
        http::Request req;
        req.url = url;
        if (!accept.empty()) req.headers = {{"Accept", accept}};
        req.timeout_sec = 120;
        req.low_speed_time_sec = 30;
        req.max_body = 64u << 20;
        req.on_progress = [this](uint64_t, uint64_t) { return c.alive(); };
        return http::perform(req);
    }

    // What an index and the find-links offer for a project.
    std::vector<Link> links_for(const std::string& key) {
        std::vector<Link> out;
        for (auto& ix : indexes) {
            std::string url = ix;
            while (!url.empty() && url.back() == '/') url.pop_back();
            url += "/" + key + "/";
            http::Response r = get(url, "application/vnd.pypi.simple.v1+json, application/vnd.pypi.simple.v1+html;q=0.2, text/html;q=0.01");
            if (!c.alive()) return out;
            if (!r.error.empty()) {
                warn("Could not fetch " + url + ": " + r.error);
                continue;
            }
            if (r.status == 404) continue;
            if (r.status != 200) {
                warn("Could not fetch " + url + ": HTTP " + std::to_string(r.status));
                continue;
            }
            std::string ct = to_lower(r.header("Content-Type"));
            std::string body = trim(r.body.substr(0, 1));
            if (contains(ct, "json") || body == "{") parse_json_links(Json::parse_or(r.body, Json()), url, out);
            else parse_html_links(r.body, url, out);
        }
        for (auto& fl : find_links) {
            auto it = page_cache.find(fl);
            if (it == page_cache.end()) {
                std::vector<Link> ls;
                if (is_http(fl)) {
                    http::Response r = get(fl, "text/html");
                    if (r.ok()) parse_html_links(r.body, fl, ls);
                    else warn("Could not fetch " + fl + ": " + (r.error.empty() ? "HTTP " + std::to_string(r.status) : r.error));
                } else {
                    std::string dir = c.path(starts_with(fl, "file://") ? pct_decode(fl.substr(7)) : fl);
                    std::vector<vfs::Entry> list;
                    vfs::list_dir(dir, list);
                    for (auto& e : list) {
                        if (e.is_dir) continue;
                        Link l;
                        l.filename = e.name;
                        l.url = vfs::join(dir, e.name);
                        l.local = true;
                        ls.push_back(l);
                    }
                }
                it = page_cache.emplace(fl, ls).first;
            }
            for (auto& l : it->second) {
                WheelName w;
                std::string v;
                if ((parse_wheel_name(l.filename, w) && canon(w.name) == key) || parse_sdist_name(l.filename, key, v)) out.push_back(l);
            }
        }
        return out;
    }

    // The newest wheel for r that runs here. versions: what there is (for
    // the error); sdist_only: versions with no such wheel.
    std::map<std::string, std::string> other_python;   // version → Requires-Python, of what best() passed over

    bool best(const Req& r, const std::vector<Link>& links, Chosen& out, std::set<std::string>& versions,
              std::set<std::string>& sdist_only) {
        other_python.clear();
        struct Cand {
            Link l;
            Version v;
            std::string vtext;
            int rank;
        };
        std::vector<Cand> cands;
        std::vector<Spec> specs = r.specs;
        auto con = constraints.find(r.key);
        if (con != constraints.end()) specs.insert(specs.end(), con->second.begin(), con->second.end());
        bool pinned = false;
        for (auto& s : specs) pinned |= (s.op == "==" && !s.wild) || s.op == "===";
        std::set<std::string> wheel_versions;
        for (auto& l : links) {
            WheelName w;
            if (!parse_wheel_name(l.filename, w)) {
                std::string v;
                if (parse_sdist_name(l.filename, r.key, v)) sdist_only.insert(v);
                continue;
            }
            Version v;
            if (canon(w.name) != r.key || !parse_version(w.version, v)) continue;
            int rank = tag_rank(w, minor);
            if (rank < 0) {
                sdist_only.insert(w.version);
                continue;
            }
            if (!python_ok(l.requires_python)) {
                other_python[v.str()] = html_unescape(l.requires_python);
                continue;
            }
            if (l.yanked && !pinned) continue;
            versions.insert(v.str());
            wheel_versions.insert(v.str());
            cands.push_back({l, v, w.version, rank});
        }
        for (auto& v : wheel_versions) sdist_only.erase(v);
        bool allow_pre = pre || specs_name_pre(specs);
        for (int pass = 0; pass < 2; pass++) {
            const Cand* b = nullptr;
            for (auto& cd : cands) {
                if (cd.v.is_pre() && !allow_pre && pass == 0) continue;
                if (!specs_match(specs, cd.v)) continue;
                auto hashed = [&](const Cand* x) {
                    return !r.hashes.empty() && std::find(r.hashes.begin(), r.hashes.end(), x->l.sha256) != r.hashes.end();
                };
                if (!b || compare(cd.v, b->v) > 0 ||
                    (compare(cd.v, b->v) == 0 && (hashed(&cd) > hashed(b) || (hashed(&cd) == hashed(b) && cd.rank < b->rank))))
                    b = &cd;
            }
            if (b) {
                out.link = b->l;
                out.v = b->v;
                out.version = b->vtext;
                return true;
            }
            // Pre-releases only when nothing else will do.
            if (allow_pre) break;
        }
        return false;
    }

    // The wheel at link, in tmp (or where it is, for a file); checked
    // against the hashes known for it.
    bool fetch(const Link& l, const Req& r, const std::string& dest_dir, std::string& path, std::string& err) {
        std::string data;
        if (l.local) {
            path = l.url;
            say("Processing " + shown(l.url) + (r.from.empty() ? "" : " (from " + r.from + ")") + "\n");
            if (!vfs::read_file(path, data, 512u << 20, &err)) return false;
        } else {
            std::string dir = dest_dir.empty() ? tmp_dir() : dest_dir;
            path = vfs::join(dir, l.filename);
            bool tty = c.sh->opt.tty && c.tty && !quiet;   // a person watching
            int last = -1;
            std::atomic<bool> stop{false};
            http::Response res = http::download(l.url, path, [&](uint64_t now, uint64_t total) {
                if (tty && total) {
                    int pct = (int)(now * 100 / total);
                    if (pct != last) {
                        last = pct;
                        say("\r  Downloading " + l.filename + " " + std::to_string(pct) + "%");
                    }
                }
                return c.alive();
            }, &stop);
            if (tty && last >= 0) say("\r\033[K");
            if (!c.alive()) {
                vfs::remove_file(path);
                err = "Operation cancelled by user";
                return false;
            }
            if (!res.ok()) {
                vfs::remove_file(path);
                err = "Could not download " + l.url + ": " + (res.error.empty() ? "HTTP " + std::to_string(res.status) : res.error);
                return false;
            }
            if (!vfs::read_file(path, data, 512u << 20, &err)) return false;
            // PyPI's files by name, others by URL, as pip shows them.
            std::string what = http::url_host(l.url) == "files.pythonhosted.org" ? l.filename : l.url;
            say("  Downloading " + what + " (" + pip_size(data.size()) + ")\n");
            downloads++;
        }
        std::string sha = sha256_hex(data);
        if (!l.sha256.empty() && sha != l.sha256) {
            err = "the file " + l.filename + " doesn't match its sha256 on the index (expected " + l.sha256 + ", got " + sha + ")";
            return false;
        }
        if (!r.hashes.empty() && std::find(r.hashes.begin(), r.hashes.end(), sha) == r.hashes.end()) {
            err = "THESE PACKAGES DO NOT MATCH THE HASHES FROM THE REQUIREMENTS FILE.\n    " + r.name + " from " + l.url +
                  ":\n        Expected sha256 " + join(r.hashes, "\n             or sha256 ") + "\n             Got        " + sha;
            return false;
        }
        return true;
    }

    // A wheel's dist-info folder (its name in the zip) and metadata.
    bool wheel_meta(zip::Reader& z, const std::string& key, std::string& dist_info, Dist& d, std::string& err) {
        for (auto& e : z.entries()) {
            size_t s = e.name.find('/');
            if (s == std::string::npos || e.name.substr(s + 1) != "METADATA") continue;
            std::string dir = e.name.substr(0, s);
            if (!ends_with(dir, ".dist-info")) continue;
            if (!key.empty() && canon(dir.substr(0, dir.find('-'))) != key) continue;
            std::string text;
            if (!z.read(e, text, &err)) return false;
            parse_metadata(text, d);
            dist_info = dir;
            return true;
        }
        err = "no .dist-info/METADATA in it: not a wheel";
        return false;
    }

    bool read_wheel(const std::string& path, const std::string& key, Dist& d, std::string& err) {
        zip::Reader z;
        std::string di;
        return z.open(path, &err) && wheel_meta(z, key, di, d, err);
    }

    // Installs a wheel (PEP 427): files, console scripts, RECORD.
    bool install_wheel(const std::string& path, const std::string& key, bool requested, Dist& d, std::string& err) {
        zip::Reader z;
        std::string di;
        if (!z.open(path, &err) || !wheel_meta(z, key, di, d, err)) return false;
        std::map<std::string, std::string> files;   // in the wheel: name → data
        std::string wheel_txt, record_txt, entry_txt;
        for (auto& e : z.entries()) {
            if (e.is_dir) continue;
            if (zip::sanitize_entry_path(e.name) != e.name) {
                err = "unsafe path in the wheel: " + e.name;
                return false;
            }
            std::string data;
            if (!z.read(e, data, &err)) return false;
            if (e.name == di + "/WHEEL") wheel_txt = data;
            if (e.name == di + "/RECORD") record_txt = data;
            if (e.name == di + "/entry_points.txt") entry_txt = data;
            files[e.name] = std::move(data);
        }
        for (auto& line : split_lines(wheel_txt))
            if (starts_with(to_lower(line), "wheel-version:")) {
                std::string v = trim(line.substr(14));
                if (!starts_with(v, "1.")) {
                    err = "this wheel is version " + v + " of the format; pip reads 1.x";
                    return false;
                }
            }
        std::map<std::string, std::string> want;   // RECORD's hashes
        for (auto& row : parse_record(record_txt))
            if (row.size() >= 2 && starts_with(row[1], "sha256=")) want[row[0]] = row[1];
        std::string data_prefix = di.substr(0, di.size() - 10) + ".data/";
        // Everything is checked before anything is written.
        std::vector<std::pair<std::string, std::string>> outputs;   // path, data
        std::string dist_dir = vfs::join(site, di);
        for (auto& [name, content] : files) {
            if (name == di + "/RECORD" || name == di + "/INSTALLER" || name == di + "/REQUESTED") continue;
            auto w = want.find(name);
            if (w != want.end() && record_hash(content) != w->second) {
                err = "the wheel's RECORD doesn't match " + name;
                return false;
            }
            std::string dest, body = content;
            if (starts_with(name, data_prefix)) {
                std::string rest = name.substr(data_prefix.size());
                size_t s = rest.find('/');
                std::string kind = rest.substr(0, s), tail = s == std::string::npos ? "" : rest.substr(s + 1);
                if (tail.empty()) continue;
                if (kind == "purelib" || kind == "platlib") dest = vfs::join(site, tail);
                else if (kind == "scripts") {
                    if (bin.empty()) continue;
                    dest = vfs::join(bin, vfs::basename(tail));
                    // "#!python" stands for the interpreter that installs it.
                    if (starts_with(body, "#!python")) body = "#!/usr/bin/env python3" + body.substr(body.find('\n') == std::string::npos ? body.size() : body.find('\n'));
                } else if (kind == "data") {
                    if (data.empty()) continue;
                    dest = vfs::join(data, tail);
                } else {
                    continue;   // headers: nothing compiles against them here
                }
            } else {
                dest = vfs::join(site, name);
            }
            outputs.push_back({dest, body});
        }
        // Console scripts.
        if (!bin.empty()) {
            std::string section;
            for (auto& raw : split_lines(entry_txt)) {
                std::string line = trim(raw);
                if (line.empty() || line[0] == '#' || line[0] == ';') continue;
                if (line[0] == '[') {
                    section = trim(line.substr(1, line.find(']') - 1));
                    continue;
                }
                if (section != "console_scripts" && section != "gui_scripts") continue;
                size_t eq = line.find('=');
                if (eq == std::string::npos) continue;
                std::string name = trim(line.substr(0, eq)), ref = trim(line.substr(eq + 1));
                ref = trim(ref.substr(0, ref.find('[')));
                size_t colon = ref.find(':');
                std::string mod = trim(ref.substr(0, colon)), attr = colon == std::string::npos ? "" : trim(ref.substr(colon + 1));
                if (name.empty() || mod.empty() || name.find('/') != std::string::npos) continue;
                std::string top = attr.substr(0, attr.find('.'));
                std::string script = "#!/usr/bin/env python3\n# A console script of " + d.name + " " + d.version + " (pip in OpenCodeNX).\nimport sys\n";
                if (attr.empty()) script += "import " + mod + "\n\nif __name__ == \"__main__\":\n    sys.argv[0] = \"" + name + "\"\n    sys.exit(" + mod + "())\n";
                else script += "from " + mod + " import " + top + "\n\nif __name__ == \"__main__\":\n    sys.argv[0] = \"" + name + "\"\n    sys.exit(" + attr + "())\n";
                outputs.push_back({vfs::join(bin, name), script});
            }
        }
        outputs.push_back({vfs::join(dist_dir, "INSTALLER"), "nxsh\n"});
        if (requested) outputs.push_back({vfs::join(dist_dir, "REQUESTED"), ""});
        std::vector<std::vector<std::string>> record;
        for (auto& [dest, body] : outputs) record.push_back({rel_path(site, dest), record_hash(body), std::to_string(body.size())});
        record.push_back({di + "/RECORD", "", ""});
        std::sort(record.begin(), record.end());
        std::string rec;
        for (auto& row : record) rec += csv_cell(row[0]) + "," + row[1] + "," + row[2] + "\n";
        outputs.push_back({vfs::join(dist_dir, "RECORD"), rec});
        // A failure halfway takes back what was written.
        std::vector<std::string> written;
        for (auto& [dest, body] : outputs) {
            if (!write(dest, body, err)) {
                for (auto& w : written) vfs::remove_file(w);
                vfs::remove_tree(dist_dir);
                return false;
            }
            written.push_back(dest);
        }
        d.dist_info = dist_dir;
        return true;
    }

    bool write(const std::string& vp, const std::string& data, std::string& err) {
        c.before_write(vp);
        if (!vfs::mkdirs(vfs::dirname(vp), &err)) return false;
        return vfs::write_file(vp, data, false, &err);
    }

    // The files a distribution has (from its RECORD), as virtual paths.
    bool dist_files(const Dist& d, std::vector<std::string>& out, std::string& err) {
        std::string text;
        if (!vfs::read_file(vfs::join(d.dist_info, "RECORD"), text, 16u << 20)) {
            err = "Cannot uninstall " + d.name + " " + d.version + ": it has no RECORD file";
            return false;
        }
        std::string base = vfs::dirname(d.dist_info);
        std::string home = python_home();
        std::set<std::string> seen;
        for (auto& row : parse_record(text)) {
            if (row.empty() || row[0].empty()) continue;
            std::string p = vfs::normalize(base, row[0]);
            // Only what lies in python3's folder (or the --target one).
            if (!starts_with(p, base + "/") && !starts_with(p, home + "/")) continue;
            if (seen.insert(p).second) out.push_back(p);
        }
        return true;
    }

    bool remove_dist(const Dist& d, std::string& err) {
        std::vector<std::string> files;
        if (!dist_files(d, files, err)) return false;
        std::string base = vfs::dirname(d.dist_info);
        std::set<std::string> dirs;
        for (auto& f : files) {
            if (vfs::is_file(f)) {
                c.before_write(f);
                vfs::remove_file(f);
            }
            // The bytecode CPython made of it.
            if (ends_with(f, ".py")) {
                std::string pc = vfs::join(vfs::dirname(f), "__pycache__"), stem = vfs::basename(f);
                stem = stem.substr(0, stem.size() - 3) + ".";
                std::vector<vfs::Entry> list;
                vfs::list_dir(pc, list);
                for (auto& e : list)
                    if (starts_with(e.name, stem) && ends_with(e.name, ".pyc")) {
                        c.before_write(vfs::join(pc, e.name));
                        vfs::remove_file(vfs::join(pc, e.name));
                    }
                dirs.insert(pc);
            }
            for (std::string p = vfs::dirname(f); p.size() > base.size() && starts_with(p, base + "/"); p = vfs::dirname(p)) dirs.insert(p);
        }
        if (vfs::is_dir(d.dist_info)) {
            c.before_write(d.dist_info);
            vfs::remove_tree(d.dist_info);
        }
        // Folders left empty, deepest first.
        std::vector<std::string> ds(dirs.begin(), dirs.end());
        std::sort(ds.begin(), ds.end(), [](const std::string& a, const std::string& b) { return a.size() > b.size(); });
        for (auto& p : ds) {
            std::vector<vfs::Entry> list;
            if (vfs::is_dir(p) && vfs::list_dir(p, list) && list.empty()) vfs::remove_tree(p);
        }
        return true;
    }

    // Requirements of a distribution that apply here (with these extras).
    std::vector<Req> deps_of(const Dist& d, const std::set<std::string>& extras) {
        std::vector<Req> out;
        for (auto& text : d.requires_dist) {
            Req r;
            std::string err;
            if (!parse_req(text, r, err)) {
                warn(d.name + " " + d.version + ": " + err);
                continue;
            }
            if (!marker_ok(r, extras)) continue;
            r.from = d.name;
            if (!extras.empty()) r.from += "[" + join(std::vector<std::string>(extras.begin(), extras.end()), ",") + "]";
            out.push_back(r);
        }
        return out;
    }

    // ── install and download ──

    int resolve_and_install(std::vector<Req> reqs, const std::string& download_dir) {
        bool download = !download_dir.empty();
        std::vector<Dist> have = download ? std::vector<Dist>() : installed_dists(site);
        if (ignore_installed) have.clear();
        if (indexes.size() && (indexes[0] != kDefaultIndex || indexes.size() > 1)) say("Looking in indexes: " + join(indexes, ", ") + "\n");
        if (!find_links.empty()) say("Looking in links: " + join(find_links, ", ") + "\n");
        std::map<std::string, Chosen> chosen;
        std::vector<std::string> order;    // keys, as found
        std::vector<Req> queue = reqs;
        for (size_t qi = 0; qi < queue.size(); qi++) {
            if (!c.alive()) return error("Operation cancelled by user");
            Req r = queue[qi];
            // A dependency's marker was read with its extras (deps_of).
            if (r.top && !r.marker.empty() && !marker_ok(r, {})) {
                say("Ignoring " + r.name + ": markers '" + r.marker + "' don't match your environment\n");
                continue;
            }
            if (require_hashes && r.top && r.hashes.empty() && r.url.empty())
                return error("Hashes are required in --require-hashes mode, but they are missing from some requirements: " + r.text);
            auto ch = chosen.find(r.key);
            if (ch != chosen.end()) {
                Chosen& k = ch->second;
                if (!specs_match(r.specs, k.v)) {
                    std::string by = r.from.empty() ? "the requirements" : r.from;
                    return error("Cannot install " + k.name + " " + k.version + ": " + by + " needs " + r.str() + "\n" +
                                 "ERROR: ResolutionImpossible: these package versions have conflicting dependencies");
                }
                std::set<std::string> extra_new;
                for (auto& e : r.extras)
                    if (!k.extras.count(e)) extra_new.insert(e);
                if (!extra_new.empty()) {
                    std::set<std::string> had;
                    for (auto& d : deps_of(k.meta, k.extras)) had.insert(d.text);
                    k.extras.insert(extra_new.begin(), extra_new.end());
                    if (!no_deps)
                        for (auto& d : deps_of(k.meta, k.extras)) {
                            if (had.count(d.text)) continue;
                            queue.push_back(d);
                            k.deps.push_back(d.key);
                        }
                }
                if (r.top) k.requested = true;
                continue;
            }
            Chosen k;
            k.key = r.key;
            k.req = r;
            k.extras = r.extras;
            k.requested = r.top;
            const Dist* inst = find_dist(have, r.key);
            Version iv;
            bool inst_ok = inst && parse_version(inst->version, iv) && specs_match(r.specs, iv) && r.url.empty();
            auto con = constraints.find(r.key);
            if (inst_ok && con != constraints.end()) inst_ok = specs_match(con->second, iv);
            bool want_new = force || (upgrade && (r.top || eager));
            if (inst_ok && !want_new) {
                say("Requirement already satisfied: " + r.str() + " in " + site + (r.from.empty() ? "" : " (from " + r.from + ")") +
                    " (" + inst->version + ")\n");
                k.name = inst->name;
                k.version = inst->version;
                k.v = iv;
                k.meta = *inst;
                k.keep = true;
            } else {
                std::string from = r.from.empty() ? "" : " (from " + r.from + ")";
                Link l;
                if (!r.url.empty()) {
                    // A wheel named by its file or URL.
                    l.filename = url_filename(r.url);
                    if (is_http(r.url)) {
                        l.url = r.url.substr(0, r.url.find('#'));
                        url_fragment_hash(r.url, l);
                    } else {
                        l.url = c.path(starts_with(r.url, "file://") ? pct_decode(r.url.substr(7)) : r.url);
                        l.local = true;
                        l.filename = vfs::basename(l.url);
                    }
                    WheelName w;
                    if (!parse_wheel_name(l.filename, w))
                        return error(r.url + ": nxsh's pip installs wheels (.whl) only; it can't build a source tree or archive here");
                    if (tag_rank(w, minor) < 0)
                        return error(l.filename + " is not a supported wheel on this platform (CPython 3." + std::to_string(minor) +
                                     " for WebAssembly takes pure-Python wheels: py3-none-any)");
                    if (!parse_version(w.version, k.v)) return error(l.filename + ": the version can't be read");
                    k.version = w.version;
                    k.link = l;
                } else {
                    std::vector<Link> links = links_for(r.key);
                    if (!c.alive()) return error("Operation cancelled by user");
                    std::set<std::string> versions, sdist_only;
                    if (!best(r, links, k, versions, sdist_only)) {
                        std::vector<Version> vs;
                        for (auto& v : versions) {
                            Version x;
                            if (parse_version(v, x)) vs.push_back(x);
                        }
                        std::sort(vs.begin(), vs.end(), [](const Version& a, const Version& b) { return compare(a, b) < 0; });
                        std::vector<std::string> names;
                        for (auto& v : vs) names.push_back(v.str());
                        std::string msg;
                        if (!other_python.empty()) {
                            msg = "Ignored the following versions that require a different python version:";
                            for (auto& [v, rp] : other_python) msg += " " + v + " Requires-Python " + rp + ";";
                            msg.pop_back();
                            msg += "\nERROR: ";
                        }
                        msg += "Could not find a version that satisfies the requirement " + r.str() + " (from versions: " +
                                          (names.empty() ? "none" : join(names, ", ")) + ")\n" +
                                          "ERROR: No matching distribution found for " + r.str();
                        if (!sdist_only.empty())
                            msg += "\nnxsh's pip installs pure-Python wheels (py3-none-any) only, and " + r.name +
                                   " has no such wheel for " + (sdist_only.size() == 1 ? "version " : "versions ") +
                                   join(std::vector<std::string>(sdist_only.begin(), sdist_only.end()), ", ") +
                                   " (a source distribution needs building, or a wheel is for another system)";
                        return error(msg);
                    }
                    if (inst && !force && compare(k.v, iv) == 0 && !ignore_installed) {
                        say("Requirement already satisfied: " + r.str() + " in " + site + " (" + inst->version + ")\n");
                        k.name = inst->name;
                        k.version = inst->version;
                        k.meta = *inst;
                        k.keep = true;
                    }
                }
                if (!k.keep) {
                    std::string err;
                    if (!k.link.local) say("Collecting " + r.str() + from + "\n");
                    if (!fetch(k.link, r, download ? download_dir : "", k.file, err)) return error(err);
                    if (!read_wheel(k.file, r.key, k.meta, err)) return error(k.link.filename + ": " + err);
                    k.name = k.meta.name.empty() ? r.name : k.meta.name;
                    if (canon(k.meta.name) != r.key)
                        return error("Requested " + r.name + " from " + k.link.filename + " has inconsistent name: expected '" + r.name +
                                     "', but metadata has '" + k.meta.name + "'");
                    if (!python_ok(k.meta.requires_python))
                        return error("Package '" + k.name + "' requires a different Python: " + py_full + " not in '" + k.meta.requires_python + "'");
                    if (download && !k.link.local) say("Saved " + shown(k.file) + "\n");
                    else if (download) {
                        std::string dest = vfs::join(download_dir, k.link.filename);
                        if (dest != k.file) {
                            vfs::copy_file(k.file, dest, &err);
                            k.file = dest;
                        }
                        say("Saved " + shown(dest) + "\n");
                    }
                }
            }
            for (auto& e : k.extras)
                if (!k.meta.provides_extra.count(e) && !k.keep) warn(k.name + " " + k.version + " does not provide the extra '" + e + "'");
            if (!no_deps)
                for (auto& d : deps_of(k.meta, k.extras)) {
                    k.deps.push_back(d.key);
                    queue.push_back(d);
                }
            order.push_back(r.key);
            chosen.emplace(r.key, std::move(k));
        }

        // Dependencies first.
        std::vector<std::string> todo;
        std::set<std::string> seen;
        std::function<void(const std::string&)> visit = [&](const std::string& key) {
            if (!seen.insert(key).second) return;
            auto it = chosen.find(key);
            if (it == chosen.end()) return;
            for (auto& d : it->second.deps) visit(d);
            if (!it->second.keep) todo.push_back(key);
        };
        for (auto& k : order) visit(k);

        if (download) {
            std::vector<std::string> names;
            for (auto& k : todo) names.push_back(chosen[k].name);
            if (!names.empty()) say("Successfully downloaded " + join(names, " ") + "\n");
            return 0;
        }
        if (dry_run) {
            std::vector<std::string> names;
            for (auto& k : todo) names.push_back(chosen[k].name + "-" + chosen[k].version);
            std::sort(names.begin(), names.end());
            if (!names.empty()) say("Would install " + join(names, " ") + "\n");
            return 0;
        }
        if (todo.empty()) return 0;
        std::vector<std::string> names;
        for (auto& k : todo) names.push_back(chosen[k].name);
        say("Installing collected packages: " + join(names, ", ") + "\n");
        std::vector<std::pair<std::string, std::string>> done;
        for (auto& key : todo) {
            if (!c.alive()) return error("Operation cancelled by user");
            Chosen& k = chosen[key];
            const Dist* old = find_dist(have, key);
            if (old && !ignore_installed) {
                std::string err;
                say("  Attempting uninstall: " + old->name + "\n    Found existing installation: " + old->name + " " + old->version +
                    "\n    Uninstalling " + old->name + "-" + old->version + ":\n");
                if (!remove_dist(*old, err)) return error(err);
                say("      Successfully uninstalled " + old->name + "-" + old->version + "\n");
            }
            Dist d;
            std::string err;
            if (!install_wheel(k.file, key, k.requested, d, err)) return error("Could not install " + k.name + ": " + err);
            done.push_back({d.name, d.version});
        }
        // What else is installed may not suit the new versions: pip says so.
        std::vector<Dist> now = installed_dists(site);
        std::vector<std::string> broken;
        for (auto& d : now) {
            if (chosen.count(canon(d.name))) continue;
            for (auto& r : deps_of(d, {})) {
                auto it = chosen.find(r.key);
                if (it == chosen.end() || it->second.keep) continue;
                Version v;
                if (parse_version(it->second.version, v) && !specs_match(r.specs, v))
                    broken.push_back(d.name + " " + d.version + " requires " + r.str() + ", but you have " + it->second.name + " " +
                                     it->second.version + " which is incompatible.");
            }
        }
        if (!broken.empty())
            live_err(c, "ERROR: pip's dependency resolver does not currently take into account all the packages that are installed. "
                        "This behaviour is the source of the following dependency conflicts.\n" + join(broken, "\n") + "\n");
        std::sort(done.begin(), done.end());
        std::vector<std::string> items;
        for (auto& [n, v] : done) items.push_back(n + "-" + v);
        say("Successfully installed " + join(items, " ") + "\n");
        return 0;
    }

    // Requirement files (-r): requirements and the options pip takes there.
    bool read_requirements(const std::string& file, std::vector<Req>& out, bool as_constraints, int depth, std::string& err) {
        if (depth > 10) {
            err = file + ": requirement files include each other too deep";
            return false;
        }
        std::string text;
        std::string vp = c.path(file);
        if (file == "-") text = c.has_in && c.in ? *c.in : "";
        else if (!vfs::read_file(vp, text, 8u << 20, &err)) {
            err = "Could not open requirements file: " + file + ": " + err;
            return false;
        }
        std::string dir = vfs::dirname(vp);
        std::string joined;
        std::vector<std::string> lines;
        for (auto& l : split_lines(text)) {
            if (ends_with(l, "\\")) {
                joined += l.substr(0, l.size() - 1);
                continue;
            }
            lines.push_back(joined + l);
            joined.clear();
        }
        if (!joined.empty()) lines.push_back(joined);
        for (auto& raw : lines) {
            std::string line = raw;
            for (size_t i = 0; i < line.size(); i++)
                if (line[i] == '#' && (i == 0 || isspace((unsigned char)line[i - 1]))) {
                    line.resize(i);
                    break;
                }
            line = trim(line);
            if (line.empty()) continue;
            // Words, for the options.
            std::vector<std::string> words;
            for (auto& w : split(line, ' ', false))
                if (!trim(w).empty()) words.push_back(trim(w));
            if (line[0] == '-') {
                std::string opt = words[0], val = words.size() > 1 ? words[1] : "";
                size_t eq = opt.find('=');
                if (eq != std::string::npos) {
                    val = opt.substr(eq + 1);
                    opt = opt.substr(0, eq);
                } else if (opt.size() > 2 && opt[1] != '-') {
                    val = opt.substr(2);
                    opt = opt.substr(0, 2);
                }
                if (opt == "-r" || opt == "--requirement" || opt == "-c" || opt == "--constraint") {
                    std::string f = vfs::normalize(dir, val);
                    if (!read_requirements(f, out, as_constraints || opt == "-c" || opt == "--constraint", depth + 1, err)) return false;
                } else if (opt == "-i" || opt == "--index-url") {
                    indexes = {val};
                } else if (opt == "--extra-index-url") {
                    indexes.push_back(val);
                } else if (opt == "--no-index") {
                    indexes.clear();
                } else if (opt == "-f" || opt == "--find-links") {
                    find_links.push_back(is_http(val) ? val : vfs::normalize(dir, val));
                } else if (opt == "--pre") {
                    pre = true;
                } else if (opt == "--require-hashes") {
                    require_hashes = true;
                } else if (opt == "-e" || opt == "--editable") {
                    err = "editable installs (-e) need a source tree built here, and nxsh's pip installs wheels only";
                    return false;
                }
                // Others (--only-binary, --trusted-host, ...) change nothing here.
                continue;
            }
            // A requirement, perhaps with --hash options after it.
            std::string req_text = line;
            std::vector<std::string> hashes;
            size_t h = line.find(" --");
            if (h != std::string::npos) {
                req_text = trim(line.substr(0, h));
                auto opts = split(line.substr(h), ' ', false);
                for (size_t i = 0; i < opts.size(); i++) {
                    std::string o = trim(opts[i]);
                    std::string v;
                    if (starts_with(o, "--hash=")) v = o.substr(7);
                    else if (o == "--hash" && i + 1 < opts.size()) v = trim(opts[++i]);
                    if (starts_with(v, "sha256:")) hashes.push_back(to_lower(v.substr(7)));
                }
            }
            Req r;
            if (!req_arg(req_text, r, err)) {
                err = err + " (from line of " + file + ")";
                return false;
            }
            r.hashes = hashes;
            if (!hashes.empty()) require_hashes = true;
            if (as_constraints) {
                auto& cs = constraints[r.key];
                cs.insert(cs.end(), r.specs.begin(), r.specs.end());
            } else {
                out.push_back(r);
            }
        }
        return true;
    }

    // A requirement from the command line: a wheel's file or URL, or PEP 508.
    bool req_arg(const std::string& a, Req& r, std::string& err) {
        std::string l = to_lower(a);
        bool url = is_http(a) || starts_with(l, "file://");
        std::string base = to_lower(url_filename(a));
        if (ends_with(base, ".whl") && (url || a.find('/') != std::string::npos || vfs::is_file(c.path(a)))) {
            WheelName w;
            if (!parse_wheel_name(url_filename(a), w)) {
                err = a + " is not a valid wheel filename";
                return false;
            }
            r = Req();
            r.text = a;
            r.name = w.name;
            r.key = canon(w.name);
            r.url = a;
            r.top = true;
            r.wheel_arg = true;
            Spec sp;
            if (parse_spec("==" + w.version, sp)) r.specs.push_back(sp);
            return true;
        }
        if (!url && (vfs::is_dir(c.path(a)) || ends_with(l, ".tar.gz") || ends_with(l, ".zip") || ends_with(l, ".tgz"))) {
            err = a + ": nxsh's pip installs wheels (.whl) only; it can't build a source tree or archive here";
            return false;
        }
        if (!parse_req(a, r, err)) return false;
        r.top = true;
        return true;
    }
};

const char kUsage[] =
    "Usage:\n"
    "  pip <command> [options]\n"
    "\n"
    "Commands:\n"
    "  install       Install packages (pure-Python wheels).\n"
    "  download      Download packages.\n"
    "  uninstall     Uninstall packages.\n"
    "  freeze        Output installed packages in requirements format.\n"
    "  list          List installed packages.\n"
    "  show          Show information about installed packages.\n"
    "  check         Verify installed packages have compatible dependencies.\n"
    "  hash          Compute hashes of package archives.\n"
    "  help          Show help for commands.\n"
    "\n"
    "nxsh's pip (OpenCodeNX): it installs wheels that run anywhere (py3-none-any)\n"
    "from PyPI or --index-url, as pip --only-binary :all: does, into python3's\n"
    "site-packages. Console scripts go to " "/switch/OpenCodeNX/python/bin and run as commands.\n";

}  // namespace

int c_pip(Cmd& c) {
    std::vector<std::string> a(c.args.begin() + 1, c.args.end());
    Pip p(c);
    // Global options before the command.
    size_t i = 0;
    for (; i < a.size() && starts_with(a[i], "-"); i++) {
        const std::string& o = a[i];
        if (o == "-V" || o == "--version") {
            std::string v = python_version();
            c.out += "pip (nxsh, OpenCodeNX " APP_VERSION ") from " + python_site_packages() + " (python " +
                     (v.empty() ? std::string("3.15") : v.substr(0, v.rfind('.'))) + ")\n";
            return 0;
        }
        if (o == "-h" || o == "--help") {
            c.out += kUsage;
            return 0;
        }
        if (o == "-q" || o == "--quiet" || o == "-qq" || o == "-qqq") p.quiet = true;
        else if (o == "--python" || o == "--cache-dir" || o == "--log" || o == "--proxy" || o == "--timeout" || o == "--cert" ||
                 o == "--trusted-host" || o == "--retries")
            i++;
        // -v, --isolated, --no-input, --disable-pip-version-check, --no-cache-dir, ...: nothing to do.
    }
    if (i >= a.size()) {
        c.out += kUsage;
        return 0;
    }
    std::string cmd = a[i];
    std::vector<std::string> args(a.begin() + i + 1, a.end());
    if (cmd == "help") {
        c.out += kUsage;
        return 0;
    }
    if (cmd == "hash") {
        if (args.empty()) return p.error("You must give at least one file to compute a hash for.");
        for (auto& f : args) {
            if (f == "-a" || starts_with(f, "--algorithm")) continue;
            std::string data, err;
            if (!vfs::read_file(c.path(f), data, 512u << 20, &err)) return c.fail(f + ": " + err);
            c.out += f + ":\n--hash=sha256:" + sha256_hex(data) + "\n";
        }
        return 0;
    }
    static const std::set<std::string> known = {"install", "download", "uninstall", "freeze", "list", "show", "check"};
    if (!known.count(cmd)) {
        return p.error("unknown command \"" + cmd + "\"" + (cmd == "wheel" || cmd == "cache" || cmd == "config" || cmd == "inspect" || cmd == "index" || cmd == "debug" || cmd == "completion" || cmd == "lock" ? " (nxsh's pip has install, download, uninstall, list, freeze, show, check and hash)" : ""));
    }
    if (!python_ensure_runtime(c)) return 1;
    p.setup_env(python_version());
    p.site = python_site_packages();
    p.bin = vfs::join(python_home(), "bin");
    p.data = python_home();
    vfs::mkdirs(p.site);

    // Options of the commands.
    std::vector<std::string> ops;
    std::vector<Req> reqs;
    std::vector<std::string> req_files, con_files;
    bool yes = false, files = false, outdated = false, all = false, verbose = false;
    std::string format = "columns", dest_dir, target;
    if (!p.var("PIP_INDEX_URL").empty()) p.indexes = {p.var("PIP_INDEX_URL")};
    for (auto& x : split(p.var("PIP_EXTRA_INDEX_URL"), ' ', false)) p.indexes.push_back(x);
    for (auto& x : split(p.var("PIP_FIND_LINKS"), ' ', false)) p.find_links.push_back(x);
    std::string ni = to_lower(p.var("PIP_NO_INDEX"));
    if (ni == "1" || ni == "true" || ni == "yes") p.indexes.clear();
    for (size_t k = 0; k < args.size(); k++) {
        std::string o = args[k], v;
        if (!starts_with(o, "-") || o == "-") {
            ops.push_back(o);
            continue;
        }
        if (o == "--") {
            ops.insert(ops.end(), args.begin() + k + 1, args.end());
            break;
        }
        if (cmd == "show" && (o == "-f" || o == "--files")) {
            files = true;
            continue;
        }
        size_t eq = o.find('=');
        if (starts_with(o, "--") && eq != std::string::npos) {
            v = o.substr(eq + 1);
            o = o.substr(0, eq);
        }
        static const std::set<std::string> with_value = {
            "-r", "--requirement", "-c", "--constraint", "-i", "--index-url", "--extra-index-url", "-f", "--find-links",
            "-t", "--target", "-d", "--dest", "--upgrade-strategy", "--only-binary", "--no-binary", "--format",
            "--progress-bar", "--root-user-action", "--python-version", "--platform", "--abi", "--implementation",
            "--prefix", "--root", "--src", "-e", "--editable", "--exclude", "--path", "--report", "--trusted-host",
            "--global-option", "--config-settings", "-C", "--cache-dir", "--timeout", "--retries", "--proxy", "--cert", "--log"};
        if (with_value.count(o) && v.empty() && eq == std::string::npos) {
            // -rFILE, -iURL
            if (k + 1 >= args.size()) return p.error(o + " option requires 1 argument", 2);
            v = args[++k];
        } else if (o.size() > 2 && o[1] != '-' && with_value.count(o.substr(0, 2))) {
            v = o.substr(2);
            o = o.substr(0, 2);
        }
        if (o == "-U" || o == "--upgrade") p.upgrade = true;
        else if (o == "--no-deps") p.no_deps = true;
        else if (o == "--pre") p.pre = true;
        else if (o == "--force-reinstall") p.force = true;
        else if (o == "-I" || o == "--ignore-installed") p.ignore_installed = true;
        else if (o == "--dry-run") p.dry_run = true;
        else if (o == "--require-hashes") p.require_hashes = true;
        else if (o == "-q" || o == "--quiet" || o == "-qq") p.quiet = true;
        else if (o == "-v" || o == "--verbose" || o == "-vv" || o == "-vvv") verbose = true;
        else if (o == "-y" || o == "--yes") yes = true;
        else if (o == "-o" || o == "--outdated") outdated = true;
        else if (o == "--all") all = true;
        else if (o == "--no-index") p.indexes.clear();
        else if (o == "-r" || o == "--requirement") req_files.push_back(v);
        else if (o == "-c" || o == "--constraint") con_files.push_back(v);
        else if (o == "-i" || o == "--index-url") p.indexes.empty() ? (void)p.indexes.push_back(v) : (void)(p.indexes[0] = v);
        else if (o == "--extra-index-url") p.indexes.push_back(v);
        else if (o == "-f" || o == "--find-links") p.find_links.push_back(v);
        else if (o == "-t" || o == "--target") target = v;
        else if (o == "-d" || o == "--dest") dest_dir = v;
        else if (o == "--upgrade-strategy") p.eager = v == "eager";
        else if (o == "--format") format = v;
        else if (o == "--no-binary") {
            if (v != ":none:") return p.error("--no-binary " + v + ": nxsh's pip installs wheels only (nothing builds packages here)");
        } else if (o == "-e" || o == "--editable") {
            return p.error("editable installs (-e) need a source tree built here, and nxsh's pip installs wheels only");
        } else if (o == "--prefix" || o == "--root" || o == "--platform" || o == "--python-version" || o == "--abi" || o == "--implementation") {
            return p.error(o + " isn't supported by nxsh's pip");
        } else if (o == "-h" || o == "--help") {
            c.out += kUsage;
            return 0;
        }
        // The rest (--user, --no-cache-dir, --only-binary, --prefer-binary,
        // --break-system-packages, --no-warn-script-location, ...) changes
        // nothing here.
    }
    (void)verbose;

    if (cmd == "install" || cmd == "download") {
        std::string err;
        for (auto& f : con_files) {
            std::vector<Req> ignore;
            if (!p.read_requirements(f, ignore, true, 0, err)) return p.error(err);
        }
        for (auto& f : req_files)
            if (!p.read_requirements(f, reqs, false, 0, err)) return p.error(err);
        for (auto& o : ops) {
            Req r;
            if (!p.req_arg(o, r, err)) return p.error(err);
            reqs.push_back(r);
        }
        if (reqs.empty()) {
            return p.error("You must give at least one requirement to " + cmd + " (see \"pip help " + cmd + "\")");
        }
        if (cmd == "download") {
            std::string d = c.path(dest_dir.empty() ? "." : dest_dir);
            vfs::mkdirs(d);
            return p.resolve_and_install(reqs, d);
        }
        if (!target.empty()) {
            p.site = c.path(target);
            p.bin.clear();
            p.data.clear();
            p.target = true;
            vfs::mkdirs(p.site);
        }
        return p.resolve_and_install(reqs, "");
    }

    std::vector<Dist> have = installed_dists(p.site);
    if (cmd == "uninstall") {
        std::string err;
        for (auto& f : req_files) {
            std::vector<Req> rs;
            if (!p.read_requirements(f, rs, false, 0, err)) return p.error(err);
            for (auto& r : rs) ops.push_back(r.name);
        }
        if (ops.empty()) return p.error("You must give at least one requirement to uninstall (see \"pip help uninstall\")");
        for (auto& name : ops) {
            Req r;
            if (!parse_req(name, r, err)) return p.error(err);
            const Dist* d = find_dist(have, r.key);
            if (!d) {
                p.warn("Skipping " + r.name + " as it is not installed.");
                continue;
            }
            p.say("Found existing installation: " + d->name + " " + d->version + "\n");
            std::vector<std::string> fs;
            if (!p.dist_files(*d, fs, err)) return p.error(err);
            p.say("Uninstalling " + d->name + "-" + d->version + ":\n");
            if (!yes) {
                // What goes: the top folders and files, as pip lists them.
                std::set<std::string> shown;
                std::string base = vfs::dirname(d->dist_info);
                for (auto& f : fs) {
                    if (starts_with(f, base + "/")) {
                        std::string rel = f.substr(base.size() + 1);
                        size_t s = rel.find('/');
                        shown.insert(s == std::string::npos ? f : vfs::join(base, rel.substr(0, s)) + "/*");
                    } else {
                        shown.insert(f);
                    }
                }
                std::string list = "  Would remove:\n";
                for (auto& s : shown) list += "    " + s + "\n";
                p.say(list);
                std::string ans;
                bool got = false;
                if (c.has_in && c.in) {
                    auto ls = split_lines(*c.in);
                    if (!ls.empty()) ans = ls[0], got = true;
                    live_out(c) += "Proceed (Y/n)? " + ans + "\n";
                } else if (c.sh->opt.tty) {
                    live_out(c);
                    c.flush();
                    Tty::LineOpts lo;
                    bool intr = false;
                    got = c.sh->opt.tty->read_line("Proceed (Y/n)? ", ans, lo, &intr) && !intr;
                }
                if (!got) return p.error("no answer to \"Proceed (Y/n)?\" (pip uninstall -y uninstalls without asking)");
                ans = to_lower(trim(ans));
                if (!ans.empty() && ans != "y" && ans != "yes") continue;
            }
            if (!p.remove_dist(*d, err)) return p.error(err);
            p.say("  Successfully uninstalled " + d->name + "-" + d->version + "\n");
        }
        return 0;
    }
    if (cmd == "freeze" || (cmd == "list" && format == "freeze" && !outdated)) {
        static const std::set<std::string> skip = {"pip", "setuptools", "wheel", "distribute"};
        for (auto& d : have) {
            if (cmd == "freeze" && !all && skip.count(canon(d.name))) continue;
            c.out += d.name + "==" + d.version + "\n";
        }
        return 0;
    }
    if (cmd == "list") {
        struct Row {
            std::string name, version, latest;
        };
        std::vector<Row> rows;
        for (auto& d : have) {
            Row r{d.name, d.version, ""};
            if (outdated) {
                Req q;
                q.name = d.name;
                q.key = canon(d.name);
                Chosen k;
                std::set<std::string> vs, so;
                if (!p.best(q, p.links_for(q.key), k, vs, so)) continue;
                Version iv;
                if (!parse_version(d.version, iv) || compare(k.v, iv) <= 0) continue;
                r.latest = k.version;
            }
            rows.push_back(r);
        }
        if (format == "json") {
            std::string s = "[";
            for (size_t k = 0; k < rows.size(); k++) {
                s += (k ? ", " : "") + std::string("{\"name\": ") + Json(rows[k].name).dump() + ", \"version\": " + Json(rows[k].version).dump();
                if (outdated) s += ", \"latest_version\": " + Json(rows[k].latest).dump() + ", \"latest_filetype\": \"wheel\"";
                s += "}";
            }
            c.out += s + "]\n";
            return 0;
        }
        if (format == "freeze") {
            for (auto& r : rows) c.out += r.name + "==" + r.version + "\n";
            return 0;
        }
        if (rows.empty()) return 0;
        std::vector<std::vector<std::string>> t;
        if (outdated) t.push_back({"Package", "Version", "Latest", "Type"});
        else t.push_back({"Package", "Version"});
        for (auto& r : rows) {
            if (outdated) t.push_back({r.name, r.version, r.latest, "wheel"});
            else t.push_back({r.name, r.version});
        }
        std::vector<size_t> w(t[0].size(), 0);
        for (auto& row : t)
            for (size_t k = 0; k < row.size(); k++) w[k] = std::max(w[k], row[k].size());
        for (size_t n = 0; n < t.size(); n++) {
            std::string line;
            for (size_t k = 0; k < t[n].size(); k++) line += (k ? " " : "") + t[n][k] + std::string(w[k] - t[n][k].size(), ' ');
            c.out += trim_right(line) + "\n";
            if (n == 0) {
                std::string dash;
                for (size_t k = 0; k < w.size(); k++) dash += (k ? " " : "") + std::string(w[k], '-');
                c.out += dash + "\n";
            }
        }
        return 0;
    }
    if (cmd == "show") {
        if (ops.empty()) return p.error("Please provide a package name or names.");
        bool any = false;
        std::vector<std::string> missing;
        for (auto& name : ops) {
            const Dist* d = find_dist(have, canon(name));
            if (!d) {
                missing.push_back(name);
                continue;
            }
            if (any) c.out += "---\n";
            any = true;
            std::set<std::string> req_names;
            std::map<std::string, std::string> by_key;
            for (auto& r : p.deps_of(*d, {})) by_key[to_lower(r.name)] = r.name;
            std::vector<std::string> reqs_l;
            for (auto& [k, v] : by_key) reqs_l.push_back(v);
            std::vector<std::string> by;
            for (auto& o : have) {
                for (auto& r : p.deps_of(o, {}))
                    if (r.key == canon(d->name)) {
                        by.push_back(o.name);
                        break;
                    }
            }
            std::sort(by.begin(), by.end(), [](const std::string& x, const std::string& y) { return to_lower(x) < to_lower(y); });
            c.out += "Name: " + d->name + "\nVersion: " + d->version + "\nSummary: " + d->summary + "\nHome-page: " + d->home_page +
                     "\nAuthor: " + d->author + "\nAuthor-email: " + d->author_email + "\nLicense: " + d->license +
                     "\nLocation: " + p.site + "\nRequires: " + join(reqs_l, ", ") + "\nRequired-by: " + join(by, ", ") + "\n";
            if (files) {
                std::vector<std::string> fs;
                std::string err;
                c.out += "Files:\n";
                if (p.dist_files(*d, fs, err)) {
                    std::vector<std::string> rel;
                    for (auto& f : fs) rel.push_back(rel_path(p.site, f));
                    std::sort(rel.begin(), rel.end());
                    for (auto& f : rel) c.out += "  " + f + "\n";
                } else {
                    c.out += "Cannot locate RECORD or installed-files.txt\n";
                }
            }
        }
        if (!missing.empty()) p.warn("Package(s) not found: " + join(missing, ", "));
        return any ? 0 : 1;
    }
    if (cmd == "check") {
        bool broken = false;
        for (auto& d : have) {
            for (auto& r : p.deps_of(d, {})) {
                const Dist* o = find_dist(have, r.key);
                Version v;
                if (!o) {
                    c.out += d.name + " " + d.version + " requires " + r.name + ", which is not installed.\n";
                    broken = true;
                } else if (parse_version(o->version, v) && !specs_match(r.specs, v)) {
                    c.out += d.name + " " + d.version + " has requirement " + r.str() + ", but you have " + o->name + " " + o->version + ".\n";
                    broken = true;
                }
            }
        }
        if (!broken) c.out += "No broken requirements found.\n";
        return broken ? 1 : 0;
    }
    return 0;
}

// For the unit tests: versions, specifiers and markers as pip reads them.
int pip_selftest_compare(const std::string& a, const std::string& b) {
    Version x, y;
    if (!parse_version(a, x) || !parse_version(b, y)) return 99;
    return compare(x, y);
}
int pip_selftest_contains(const std::string& specs, const std::string& v, bool pre) {
    std::vector<Spec> s;
    Version x;
    if (!parse_specs(specs, s) || !parse_version(v, x)) return -1;
    if (x.is_pre() && !pre && !specs_name_pre(s)) return 0;
    return specs_match(s, x) ? 1 : 0;
}
int pip_selftest_marker(const std::string& m, const std::string& extra) {
    Env env = {{"os_name", "posix"}, {"sys_platform", "wasi"}, {"platform_machine", "wasm32"},
               {"platform_python_implementation", "CPython"}, {"platform_release", "0.0.0"}, {"platform_system", "wasi"},
               {"platform_version", "0.0.0"}, {"python_version", "3.15"}, {"python_full_version", "3.15.3"},
               {"implementation_name", "cpython"}, {"implementation_version", "3.15.3"}, {"extra", extra}};
    bool v = false;
    if (!Marker(m, env).eval(v)) return -1;
    return v ? 1 : 0;
}
std::string pip_selftest_normalize(const std::string& v) {
    Version x;
    return parse_version(v, x) ? x.str() : "";
}

}  // namespace oc::nxsh
