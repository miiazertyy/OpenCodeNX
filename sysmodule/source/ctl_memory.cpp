// ctl_memory.cpp: values, address expressions, memory search, cheat text.
#include "ctl.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ocnxd {

namespace {

struct TName { const char* n; VType t; int size; };
const TName kTypes[] = {
    {"u8", VType::U8, 1}, {"s8", VType::S8, 1}, {"u16", VType::U16, 2}, {"s16", VType::S16, 2},
    {"u32", VType::U32, 4}, {"s32", VType::S32, 4}, {"u64", VType::U64, 8}, {"s64", VType::S64, 8},
    {"f32", VType::F32, 4}, {"f64", VType::F64, 8},
};

constexpr uint64_t kMaxResults = 4000000;          // 64 MB of results on the SD card
constexpr uint64_t kMaxSnapshot = 256ull << 20;    // an unknown-value search keeps 256 MB at most
constexpr size_t kChunk = 64 * 1024;

struct Rec { uint64_t addr, raw; };

bool is_signed(VType t) { return t == VType::S8 || t == VType::S16 || t == VType::S32 || t == VType::S64; }
bool is_float(VType t) { return t == VType::F32 || t == VType::F64; }

uint64_t load(VType t, const uint8_t* p) {
    uint64_t v = 0;
    memcpy(&v, p, vtype_size(t));
    return v;
}

int64_t as_signed(VType t, uint64_t raw) {
    switch (t) {
        case VType::S8: return (int8_t)raw;
        case VType::S16: return (int16_t)raw;
        case VType::S32: return (int32_t)raw;
        default: return (int64_t)raw;
    }
}

double as_double(VType t, uint64_t raw) {
    if (t == VType::F32) { float f; uint32_t u = (uint32_t)raw; memcpy(&f, &u, 4); return f; }
    double d; memcpy(&d, &raw, 8); return d;
}

// -1, 0, 1 for a < b, a == b, a > b in the type's own order.
int order(VType t, uint64_t a, uint64_t b) {
    if (is_float(t)) {
        double x = as_double(t, a), y = as_double(t, b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    if (is_signed(t)) {
        int64_t x = as_signed(t, a), y = as_signed(t, b);
        return x < y ? -1 : x > y ? 1 : 0;
    }
    return a < b ? -1 : a > b ? 1 : 0;
}

bool float_eq(VType t, uint64_t a, uint64_t b) {
    // Game floats rarely hit a typed value exactly: equal to 4 significant digits.
    double x = as_double(t, a), y = as_double(t, b);
    if (std::isnan(x) || std::isnan(y)) return false;
    double m = std::fabs(y) > 1 ? std::fabs(y) : 1;
    return std::fabs(x - y) <= m * 1e-4;
}

enum class Cmp { EQ, NE, GT, LT, GE, LE, CHANGED, UNCHANGED, INCREASED, DECREASED, UNKNOWN, BAD };

Cmp cmp_parse(const std::string& s) {
    if (s.empty() || s == "eq" || s == "==") return Cmp::EQ;
    if (s == "ne" || s == "!=") return Cmp::NE;
    if (s == "gt" || s == ">") return Cmp::GT;
    if (s == "lt" || s == "<") return Cmp::LT;
    if (s == "ge" || s == ">=") return Cmp::GE;
    if (s == "le" || s == "<=") return Cmp::LE;
    if (s == "changed") return Cmp::CHANGED;
    if (s == "unchanged") return Cmp::UNCHANGED;
    if (s == "increased") return Cmp::INCREASED;
    if (s == "decreased") return Cmp::DECREASED;
    if (s == "unknown") return Cmp::UNKNOWN;
    return Cmp::BAD;
}

bool needs_value(Cmp c) { return c <= Cmp::LE; }

bool match(VType t, Cmp c, uint64_t now, uint64_t prev, uint64_t want) {
    switch (c) {
        case Cmp::EQ: return is_float(t) ? float_eq(t, now, want) : now == want;
        case Cmp::NE: return is_float(t) ? !float_eq(t, now, want) : now != want;
        case Cmp::GT: return order(t, now, want) > 0;
        case Cmp::LT: return order(t, now, want) < 0;
        case Cmp::GE: return order(t, now, want) >= 0;
        case Cmp::LE: return order(t, now, want) <= 0;
        case Cmp::CHANGED: return now != prev;
        case Cmp::UNCHANGED: return now == prev;
        case Cmp::INCREASED: return order(t, now, prev) > 0;
        case Cmp::DECREASED: return order(t, now, prev) < 0;
        default: return false;
    }
}

std::string hex(uint64_t v) {
    char b[24];
    snprintf(b, sizeof b, "0x%llx", (unsigned long long)v);
    return b;
}

}  // namespace

bool vtype_parse(const std::string& s, VType& t) {
    for (const auto& k : kTypes)
        if (s == k.n) { t = k.t; return true; }
    if (s == "byte") { t = VType::U8; return true; }
    if (s == "int" || s == "i32") { t = VType::S32; return true; }
    if (s == "float") { t = VType::F32; return true; }
    if (s == "double") { t = VType::F64; return true; }
    if (s == "i8") { t = VType::S8; return true; }
    if (s == "i16") { t = VType::S16; return true; }
    if (s == "i64") { t = VType::S64; return true; }
    return false;
}

const char* vtype_name(VType t) {
    for (const auto& k : kTypes)
        if (k.t == t) return k.n;
    return "u32";
}

int vtype_size(VType t) {
    for (const auto& k : kTypes)
        if (k.t == t) return k.size;
    return 4;
}

bool value_encode(VType t, const Json& v, uint64_t& raw, std::string& err) {
    double d = 0;
    bool from_hex = false;
    uint64_t hv = 0;
    if (v.is_number()) d = v.number();
    else if (v.is_string()) {
        const std::string& s = v.string_ref();
        char* end = nullptr;
        if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
            hv = strtoull(s.c_str() + 2, &end, 16);
            from_hex = true;
        } else if (s.size() > 3 && s[0] == '-' && s[1] == '0' && (s[2] == 'x' || s[2] == 'X')) {
            hv = (uint64_t)(-(int64_t)strtoull(s.c_str() + 3, &end, 16));
            from_hex = true;
        } else if (!is_float(t) && (s.find_first_of(".eE") == std::string::npos)) {
            if (!s.empty() && s[0] == '-') hv = (uint64_t)strtoll(s.c_str(), &end, 10);
            else hv = strtoull(s.c_str(), &end, 10);
            from_hex = true;
        } else d = strtod(s.c_str(), &end);
        if (!end || *end || s.empty()) { err = "\"" + s + "\" isn't a number"; return false; }
    } else { err = "a value is a number (or a string like \"0x1F\")"; return false; }
    int size = vtype_size(t);
    if (is_float(t)) {
        if (from_hex) { raw = hv; return true; }
        if (t == VType::F32) { float f = (float)d; uint32_t u; memcpy(&u, &f, 4); raw = u; }
        else memcpy(&raw, &d, 8);
        return true;
    }
    if (!from_hex) {
        if (d != std::floor(d)) { err = std::string(vtype_name(t)) + " holds whole numbers"; return false; }
        if (d < 0) hv = (uint64_t)(int64_t)d;
        else hv = (uint64_t)d;
    }
    if (size < 8) {
        uint64_t mask = (1ull << (size * 8)) - 1;
        int64_t sv = (int64_t)hv;
        bool fits = (hv & ~mask) == 0 || (sv < 0 && sv >= -(int64_t)(1ull << (size * 8 - 1)));
        if (!fits) { err = std::to_string(sv) + " doesn't fit in " + vtype_name(t); return false; }
        hv &= mask;
    }
    raw = hv;
    return true;
}

Json value_decode(VType t, uint64_t raw) {
    if (is_float(t)) return Json(as_double(t, raw));
    if (is_signed(t)) return Json((double)as_signed(t, raw));
    if (t == VType::U64 && raw > (1ull << 53)) return Json(hex(raw));
    return Json((double)raw);
}

// ---- address expressions ----

namespace {

struct Expr {
    Backend& be;
    const ProcInfo& p;
    const std::string& s;
    size_t i = 0;
    std::string err;
    int depth = 0;   // [ ] pointers inside each other

    void ws() { while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++; }

    bool term(uint64_t& v) {
        ws();
        if (i >= s.size()) { err = "the address ends early"; return false; }
        if (s[i] == '[') {
            if (++depth > 16) { err = "pointers nest 16 deep at most"; return false; }
            i++;
            uint64_t a;
            if (!expr(a)) return false;
            depth--;
            ws();
            if (i >= s.size() || s[i] != ']') { err = "a [ has no ]"; return false; }
            i++;
            std::string e;
            if (!be.read(a, &v, 8, e)) { err = "reading the pointer at " + hex(a) + ": " + e; return false; }
            return true;
        }
        if (isdigit((unsigned char)s[i])) {
            char* end = nullptr;
            const char* b = s.c_str() + i;
            if (s.compare(i, 2, "0x") == 0 || s.compare(i, 2, "0X") == 0) v = strtoull(b + 2, &end, 16);
            else v = strtoull(b, &end, 10);
            if (end == b) { err = "bad number"; return false; }
            i = (size_t)(end - s.c_str());
            return true;
        }
        size_t j = i;
        while (j < s.size() && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
        std::string n = s.substr(i, j - i);
        i = j;
        if (n == "main") v = p.main_base;
        else if (n == "heap") v = p.heap_base;
        else if (n == "alias") v = p.alias_base;
        else if (n == "aslr") v = p.aslr_base;
        else { err = n.empty() ? "unexpected \"" + s.substr(i, 1) + "\"" : "unknown base \"" + n + "\" (main, heap, alias, aslr)"; return false; }
        return true;
    }

    bool expr(uint64_t& v) {
        if (!term(v)) return false;
        for (;;) {
            ws();
            if (i >= s.size() || (s[i] != '+' && s[i] != '-')) return true;
            char op = s[i++];
            uint64_t r;
            if (!term(r)) return false;
            v = op == '+' ? v + r : v - r;
        }
    }
};

}  // namespace

bool address_eval(Backend& be, const ProcInfo& p, const std::string& text, uint64_t& out, std::string& err) {
    Expr e{be, p, text, 0, std::string(), 0};
    if (!e.expr(out)) { err = e.err; return false; }
    e.ws();
    if (e.i != text.size()) { err = "unexpected \"" + text.substr(e.i) + "\" in the address"; return false; }
    return true;
}

// ---- search ----

bool Search::scan_ranges(const std::string& where, std::vector<MemRegion>& out, std::string& err) {
    ProcInfo p;
    if (!be_.process(p, err)) return false;
    std::vector<MemRegion> all;
    if (!be_.regions(all, err)) return false;
    uint64_t lo = 0, hi = ~0ull;
    if (where == "heap") { lo = p.heap_base; hi = p.heap_base + p.heap_size; }
    else if (where == "main") { lo = p.main_base; hi = p.main_base + p.main_size; }
    else if (where == "alias") { lo = p.alias_base; hi = p.alias_base + p.alias_size; }
    else if (!where.empty() && where != "all") { err = "where is heap, main, alias or all"; return false; }
    for (const auto& r : all) {
        if ((r.perm & 3) != 3) continue;  // readable and writable only
        uint64_t b = r.base > lo ? r.base : lo, e = r.base + r.size < hi ? r.base + r.size : hi;
        if (b < e) out.push_back({b, e - b, r.type, r.perm});
    }
    if (out.empty()) { err = "no writable memory there"; return false; }
    pid_ = p.pid;
    return true;
}

void Search::clear() {
    std::lock_guard<std::mutex> g(mu_);
    active_ = snapshot_ = false;
    count_ = 0;
    remove((dir_ + "/search.bin").c_str());
    remove((dir_ + "/snap.bin").c_str());
}

Json Search::state() {
    std::lock_guard<std::mutex> g(mu_);
    Json j = Json::object();
    j["active"] = active_;
    if (active_) {
        j["type"] = vtype_name(type_);
        j["count"] = (double)count_;
        j["unknown"] = snapshot_;
    }
    return j;
}

bool Search::start(VType t, const std::string& cmp_s, const Json& value, const std::string& where, Json& out, std::string& err) {
    Cmp c = cmp_parse(cmp_s);
    if (c == Cmp::BAD || (!needs_value(c) && c != Cmp::UNKNOWN)) {
        err = "a new search compares with eq, ne, gt, lt, ge, le (and a value) or is unknown";
        return false;
    }
    uint64_t want = 0;
    if (needs_value(c) && !value_encode(t, value, want, err)) return false;
    std::vector<MemRegion> ranges;
    if (!scan_ranges(where, ranges, err)) return false;
    std::lock_guard<std::mutex> g(mu_);
    remove((dir_ + "/search.bin").c_str());
    remove((dir_ + "/snap.bin").c_str());
    active_ = snapshot_ = false;
    count_ = 0;
    type_ = t;
    int size = vtype_size(t);
    std::vector<uint8_t> buf(kChunk);
    if (c == Cmp::UNKNOWN) {
        uint64_t total = 0;
        for (auto& r : ranges) total += r.size;
        if (total > kMaxSnapshot) {
            err = "that's " + std::to_string(total >> 20) + " MB of memory; an unknown-value search keeps 256 MB at most (use where: \"main\" or a known value)";
            return false;
        }
        FILE* f = fopen((dir_ + "/snap.bin").c_str(), "wb");
        if (!f) { err = "can't write " + dir_ + "/snap.bin"; return false; }
        for (auto& r : ranges) {
            for (uint64_t off = 0; off < r.size; off += kChunk) {
                size_t n = (size_t)(r.size - off < kChunk ? r.size - off : kChunk);
                if (!be_.read(r.base + off, buf.data(), n, err)) memset(buf.data(), 0, n);
                if (fwrite(buf.data(), 1, n, f) != n) { fclose(f); err = "the SD card is full"; return false; }
            }
        }
        fclose(f);
        snap_ranges_ = ranges;
        snapshot_ = active_ = true;
        count_ = total / size;
        out = Json::object();
        out["count"] = (double)count_;
        out["note"] = "kept every value; search again with changed, unchanged, increased or decreased";
        return true;
    }
    FILE* f = fopen((dir_ + "/search.bin").c_str(), "wb");
    if (!f) { err = "can't write " + dir_ + "/search.bin"; return false; }
    for (auto& r : ranges) {
        uint64_t start = (r.base + size - 1) / size * size;
        for (uint64_t a = start; a < r.base + r.size; a += kChunk) {
            size_t n = (size_t)(r.base + r.size - a < kChunk ? r.base + r.size - a : kChunk);
            std::string e;
            if (!be_.read(a, buf.data(), n, e)) continue;
            for (size_t k = 0; k + size <= n; k += size) {
                uint64_t v = load(t, buf.data() + k);
                if (!match(t, c, v, 0, want)) continue;
                Rec rec{a + k, v};
                fwrite(&rec, sizeof rec, 1, f);
                if (++count_ >= kMaxResults) {
                    fclose(f);
                    remove((dir_ + "/search.bin").c_str());
                    count_ = 0;
                    err = "more than 4 million matches; narrow it with where (heap, main) or a rarer value";
                    return false;
                }
            }
        }
    }
    fclose(f);
    active_ = true;
    out = Json::object();
    out["count"] = (double)count_;
    return true;
}

bool Search::next(const std::string& cmp_s, const Json& value, Json& out, std::string& err) {
    Cmp c = cmp_parse(cmp_s);
    if (c == Cmp::BAD || c == Cmp::UNKNOWN) { err = "search again with eq, ne, gt, lt, ge, le, changed, unchanged, increased or decreased"; return false; }
    std::lock_guard<std::mutex> g(mu_);
    if (!active_) { err = "no search yet; start one with new: true"; return false; }
    ProcInfo p;
    if (!be_.process(p, err)) return false;
    if (p.pid != pid_) { err = "the game has changed since that search; start a new one"; return false; }
    uint64_t want = 0;
    if (needs_value(c) && !value_encode(type_, value, want, err)) return false;
    int size = vtype_size(type_);
    std::string tmp = dir_ + "/search.tmp", res = dir_ + "/search.bin";
    FILE* o = fopen(tmp.c_str(), "wb");
    if (!o) { err = "can't write " + tmp; return false; }
    uint64_t n_out = 0;
    std::vector<uint8_t> now(kChunk), prev(kChunk);
    if (snapshot_) {
        FILE* s = fopen((dir_ + "/snap.bin").c_str(), "rb");
        if (!s) { fclose(o); err = "the snapshot is gone; start a new search"; return false; }
        for (auto& r : snap_ranges_) {
            for (uint64_t off = 0; off < r.size; off += kChunk) {
                size_t n = (size_t)(r.size - off < kChunk ? r.size - off : kChunk);
                if (fread(prev.data(), 1, n, s) != n) break;
                std::string e;
                if (!be_.read(r.base + off, now.data(), n, e)) continue;
                uint64_t a0 = r.base + off;
                size_t k0 = (size_t)((size - (a0 % size)) % size);
                for (size_t k = k0; k + size <= n; k += size) {
                    uint64_t v = load(type_, now.data() + k), pv = load(type_, prev.data() + k);
                    if (!match(type_, c, v, pv, want)) continue;
                    Rec rec{a0 + k, v};
                    fwrite(&rec, sizeof rec, 1, o);
                    if (++n_out >= kMaxResults) break;
                }
                if (n_out >= kMaxResults) break;
            }
        }
        fclose(s);
        if (n_out >= kMaxResults) {
            fclose(o);
            remove(tmp.c_str());
            err = "more than 4 million still match; change the value in the game and search again";
            return false;
        }
        remove((dir_ + "/snap.bin").c_str());
        snapshot_ = false;
    } else {
        FILE* in = fopen(res.c_str(), "rb");
        if (!in) { fclose(o); err = "the results are gone; start a new search"; return false; }
        std::vector<Rec> batch(4096);
        size_t got;
        while ((got = fread(batch.data(), sizeof(Rec), batch.size(), in)) > 0) {
            size_t i = 0;
            while (i < got) {
                // One read covers every result within 64 KB.
                uint64_t base = batch[i].addr;
                size_t j = i;
                while (j < got && batch[j].addr + size - base <= kChunk) j++;
                size_t span = (size_t)(batch[j - 1].addr + size - base);
                std::string e;
                bool ok = be_.read(base, now.data(), span, e);
                for (size_t k = i; k < j && ok; k++) {
                    uint64_t v = load(type_, now.data() + (batch[k].addr - base));
                    if (!match(type_, c, v, batch[k].raw, want)) continue;
                    Rec rec{batch[k].addr, v};
                    fwrite(&rec, sizeof rec, 1, o);
                    n_out++;
                }
                i = j;
            }
        }
        fclose(in);
    }
    fclose(o);
    remove(res.c_str());
    rename(tmp.c_str(), res.c_str());
    count_ = n_out;
    out = Json::object();
    out["count"] = (double)count_;
    return true;
}

bool Search::results(size_t offset, size_t limit, Json& out, std::string& err) {
    std::lock_guard<std::mutex> g(mu_);
    out = Json::array();
    if (!active_) { err = "no search yet"; return false; }
    if (snapshot_) return true;  // nothing to list until the first comparison
    FILE* f = fopen((dir_ + "/search.bin").c_str(), "rb");
    if (!f) { err = "the results are gone; start a new search"; return false; }
    if (fseek(f, (long)(offset * sizeof(Rec)), SEEK_SET) != 0) { fclose(f); return true; }
    if (limit > 1000) limit = 1000;
    int size = vtype_size(type_);
    Rec r;
    for (size_t i = 0; i < limit && fread(&r, sizeof r, 1, f) == 1; i++) {
        Json j = Json::object();
        j["address"] = hex(r.addr);
        uint64_t v = 0;
        std::string e;
        if (be_.read(r.addr, &v, size, e)) j["value"] = value_decode(type_, v);
        j["previous"] = value_decode(type_, r.raw);
        out.push_back(j);
    }
    fclose(f);
    return true;
}

// ---- cheats ----

bool cheats_parse(const std::string& text, std::vector<Cheat>& out, std::vector<bool>& master, std::string& err) {
    size_t i = 0, line = 1;
    if (text.compare(0, 3, "\xEF\xBB\xBF") == 0) i = 3;
    Cheat* cur = nullptr;
    while (i < text.size()) {
        char ch = text[i];
        if (ch == '\n') { line++; i++; continue; }
        if (ch == ' ' || ch == '\t' || ch == '\r') { i++; continue; }
        if (ch == '[' || ch == '{') {
            char close = ch == '[' ? ']' : '}';
            size_t e = text.find(close, i + 1);
            size_t nl = text.find('\n', i + 1);
            if (e == std::string::npos || (nl != std::string::npos && nl < e)) {
                err = "line " + std::to_string(line) + ": a name has no " + std::string(1, close);
                return false;
            }
            Cheat c;
            c.name = text.substr(i + 1, e - i - 1);
            if (c.name.size() > 0x3F) c.name.resize(0x3F);
            out.push_back(c);
            master.push_back(ch == '{');
            cur = &out.back();
            i = e + 1;
            continue;
        }
        size_t j = i;
        while (j < text.size() && isxdigit((unsigned char)text[j])) j++;
        if (j - i != 8 || (j < text.size() && !isspace((unsigned char)text[j]))) {
            err = "line " + std::to_string(line) + ": cheat codes are 8-digit hex words (\"" +
                  text.substr(i, std::min<size_t>(12, text.find('\n', i) - i)) + "\")";
            return false;
        }
        if (!cur) { err = "line " + std::to_string(line) + ": a code comes before any [name]"; return false; }
        if (cur->opcodes.size() >= 0x100) { err = "\"" + cur->name + "\" has more than 256 words"; return false; }
        cur->opcodes.push_back((uint32_t)strtoul(text.substr(i, 8).c_str(), nullptr, 16));
        i = j;
    }
    return true;
}

std::string cheats_format(const std::vector<Cheat>& cs) {
    std::string s;
    char w[12];
    for (const auto& c : cs) {
        s += "[" + c.name + "]\n";
        for (size_t i = 0; i < c.opcodes.size(); i++) {
            snprintf(w, sizeof w, "%08X", c.opcodes[i]);
            s += w;
            s += (i % 4 == 3 || i + 1 == c.opcodes.size()) ? "\n" : " ";
        }
        s += "\n";
    }
    return s;
}

std::string build_id_hex(const ProcInfo& p) {
    std::string s;
    char b[4];
    for (int i = 0; i < 8; i++) { snprintf(b, sizeof b, "%02X", p.build_id[i]); s += b; }
    return s;
}

}  // namespace ocnxd
