// nxsh_zip.cpp — zip and unzip with Info-ZIP's options and output: zip adds,
// updates, freshens, deletes and moves entries (deflate, or stored when that
// is smaller, ZIP64 past 4 GiB); unzip extracts, lists (-l, -v, -Z1), tests,
// pipes (-p, -c) and asks before replacing a file, as Info-ZIP does.
#include <fnmatch.h>
#include <zlib.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <set>

#include "codec.hpp"
#include "nxsh_cmd.hpp"
#include "util.hpp"
#include "vfs.hpp"
#include "zip.hpp"

namespace oc::nxsh {

int c_tar(Cmd& c);   // nxsh_tar.cpp

namespace {

void put16(std::string& s, uint16_t v) { s.push_back((char)(v & 0xff)); s.push_back((char)(v >> 8)); }
void put32(std::string& s, uint32_t v) { for (int i = 0; i < 4; i++) s.push_back((char)((v >> (8 * i)) & 0xff)); }
void put64(std::string& s, uint64_t v) { for (int i = 0; i < 8; i++) s.push_back((char)((v >> (8 * i)) & 0xff)); }
void set16(char* p, uint16_t v) { p[0] = (char)(v & 0xff); p[1] = (char)(v >> 8); }
void set32(char* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (char)((v >> (8 * i)) & 0xff); }

void dos_time(int64_t t, uint16_t& tm16, uint16_t& dt16) {
    struct tm tm;
    int off;
    broken_down(t, false, tm, off);
    if (tm.tm_year < 80) { tm16 = 0; dt16 = (1 << 5) | 1; return; }
    tm16 = (uint16_t)(tm.tm_hour << 11 | tm.tm_min << 5 | tm.tm_sec / 2);
    dt16 = (uint16_t)((tm.tm_year - 80) << 9 | (tm.tm_mon + 1) << 5 | tm.tm_mday);
}

std::string dos_str(uint16_t tm16, uint16_t dt16, bool with_year4 = true) {
    char b[32];
    if (with_year4)
        snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", (dt16 >> 9) + 1980, (dt16 >> 5) & 15, dt16 & 31, tm16 >> 11, (tm16 >> 5) & 63);
    else {
        static const char* mon[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        int m = ((dt16 >> 5) & 15) - 1;
        snprintf(b, sizeof b, "%02d-%s-%02d %02d:%02d", ((dt16 >> 9) + 80) % 100, mon[m < 0 || m > 11 ? 0 : m], dt16 & 31, tm16 >> 11,
                 (tm16 >> 5) & 63);
    }
    return b;
}

int64_t dos_to_time(uint16_t tm16, uint16_t dt16) {
    // As local time: find the offset at that moment.
    int64_t guess = utc_seconds((dt16 >> 9) + 1980, (dt16 >> 5) & 15, dt16 & 31, tm16 >> 11, (tm16 >> 5) & 63, (tm16 & 31) * 2);
    struct tm t2;
    int off = 0;
    broken_down(guess, false, t2, off);
    return guess - off;
}

// Info-ZIP's percentage: rounded, never below 0.
int zip_percent(uint64_t n, uint64_t m) {
    if (n > 0xffffff) { n = (n + 0x80) >> 8; m = (m + 0x80) >> 8; }
    return n > m ? (int)((1 + (200 * (n - m) / n)) / 2) : 0;
}

// Info-ZIP's wildcards: '*' and '?' match '/' too.
bool zip_match(const std::string& pat, const std::string& name, bool icase) {
    return fnmatch_case(pat, name, icase);
}

// ── zip ──

struct NewEntry {
    std::string name, vpath;
    bool is_dir = false;
    uint64_t size = 0;
    int64_t mtime = 0;
};

struct Central {
    std::string name;
    uint16_t made_by = 3 << 8 | 30, need = 20, flags = 0, method = 8, dtime = 0, ddate = 0, internal = 0;
    uint32_t crc = 0, attrs = 0;
    uint64_t csize = 0, usize = 0, offset = 0;
    int64_t mtime = 0;
};

std::string central_record(const Central& e) {
    std::string extra, z64;
    if (e.usize >= 0xFFFFFFFFull) put64(z64, e.usize);
    if (e.csize >= 0xFFFFFFFFull) put64(z64, e.csize);
    if (e.offset >= 0xFFFFFFFFull) put64(z64, e.offset);
    if (!z64.empty()) { put16(extra, 1); put16(extra, (uint16_t)z64.size()); extra += z64; }
    if (e.mtime) { put16(extra, 0x5455); put16(extra, 5); extra.push_back(1); put32(extra, (uint32_t)e.mtime); }
    std::string r;
    put32(r, 0x02014b50);
    put16(r, e.made_by);
    put16(r, z64.empty() ? e.need : 45);
    put16(r, e.flags);
    put16(r, e.method);
    put16(r, e.dtime);
    put16(r, e.ddate);
    put32(r, e.crc);
    put32(r, e.csize >= 0xFFFFFFFFull ? 0xFFFFFFFF : (uint32_t)e.csize);
    put32(r, e.usize >= 0xFFFFFFFFull ? 0xFFFFFFFF : (uint32_t)e.usize);
    put16(r, (uint16_t)e.name.size());
    put16(r, (uint16_t)extra.size());
    put16(r, 0);
    put16(r, 0);
    put16(r, e.internal);
    put32(r, e.attrs);
    put32(r, e.offset >= 0xFFFFFFFFull ? 0xFFFFFFFF : (uint32_t)e.offset);
    return r + e.name + extra;
}

struct ZipJob {
    Cmd* c = nullptr;
    bool recurse = false, quiet = false, junk = false, update = false, freshen = false, del = false, move = false;
    bool no_dirs = false, test = false, from_stdin = false, icase = false, filesync = false, show = false;
    int level = 6;
    std::vector<std::string> excl, incl, ops, nostore_suffixes;
    std::string zip_name, zip_vpath;
    int status = 0;
};

bool wanted(const ZipJob& j, const std::string& name) {
    for (auto& p : j.excl)
        if (zip_match(p, name, j.icase)) return false;
    if (j.incl.empty()) return true;
    for (auto& p : j.incl)
        if (zip_match(p, name, j.icase)) return true;
    return false;
}

void collect(ZipJob& j, const std::string& arg, std::vector<NewEntry>& out, std::set<std::string>& seen) {
    Cmd& c = *j.c;
    std::string vp = c.path(arg);
    vfs::Stat st = vfs::stat(vp);
    if (!st.exists) {
        if (!j.quiet) live_err(c, "\tzip warning: name not matched: " + arg + "\n");
        return;
    }
    if (vp == j.zip_vpath) return;
    std::string name = arg;
    while (name.rfind("./", 0) == 0) name = name.substr(2);
    while (!name.empty() && name[0] == '/') name = name.substr(1);
    while (name.rfind("../", 0) == 0) name = name.substr(3);
    while (name.size() > 1 && name.back() == '/') name.pop_back();
    if (j.junk) name = vfs::basename(name);
    if (st.is_dir) {
        if (!j.junk && !j.no_dirs && name != "." && !name.empty()) {
            std::string dn = name + "/";
            if (wanted(j, dn) && seen.insert(dn).second) out.push_back({dn, vp, true, 0, st.mtime});
        }
        if (!j.recurse) return;
        std::vector<vfs::Entry> es;
        vfs::list_dir(vp, es);
        std::sort(es.begin(), es.end(), [](const vfs::Entry& a, const vfs::Entry& b) { return a.name < b.name; });
        std::string prefix = arg == "." ? "" : (arg.back() == '/' ? arg : arg + "/");
        for (auto& e : es) collect(j, prefix + e.name, out, seen);
        return;
    }
    if (name.empty() || !wanted(j, name) || !seen.insert(name).second) return;
    out.push_back({name, vp, false, st.size, st.mtime});
}

// Writes a new entry at the file's current end; returns its central record.
// Text when the data has none of the control bytes 0-6, 14-25, 28-31 and at
// least one of tab, newline, CR or a byte from 32 up (what deflate's file
// type check decides from its first block).
bool looks_like_text(const char* p, size_t n) {
    bool white = false;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)p[i];
        if (ch < 32 && ((0xf3ffc07fUL >> ch) & 1)) return false;
        if (ch >= 32 || ch == 9 || ch == 10 || ch == 13) white = true;
    }
    return white;
}

bool write_entry(ZipJob& j, FILE* out, const NewEntry& e, Central& cen, std::string& err) {
    Cmd& c = *j.c;
    uint64_t start = (uint64_t)ftello(out);
    cen = Central{};
    cen.name = e.name;
    cen.offset = start;
    cen.mtime = e.mtime;
    dos_time(e.mtime, cen.dtime, cen.ddate);
    cen.attrs = e.is_dir ? (040755u << 16) | 0x10 : (0100644u << 16);
    int level = j.level;
    for (auto& s : j.nostore_suffixes)
        if (ends_with(to_lower(e.name), to_lower(s))) level = 0;
    bool z64 = e.size >= 0xFFFFFFFFull;
    std::string lh;
    put32(lh, 0x04034b50);
    put16(lh, z64 ? 45 : (e.is_dir || level == 0 ? 10 : 20));
    put16(lh, 0);
    put16(lh, 0);
    put16(lh, cen.dtime);
    put16(lh, cen.ddate);
    put32(lh, 0);
    put32(lh, z64 ? 0xFFFFFFFF : 0);
    put32(lh, z64 ? 0xFFFFFFFF : 0);
    put16(lh, (uint16_t)e.name.size());
    std::string extra;
    if (z64) { put16(extra, 1); put16(extra, 16); put64(extra, 0); put64(extra, 0); }
    put16(extra, 0x5455); put16(extra, 5); extra.push_back(1); put32(extra, (uint32_t)e.mtime);
    put16(lh, (uint16_t)extra.size());
    lh += e.name + extra;
    if (fwrite(lh.data(), 1, lh.size(), out) != lh.size()) { err = "write error"; return false; }
    uint64_t data_start = start + lh.size();
    uint32_t crc = 0;
    uint64_t usize = 0, csize = 0;
    uint16_t method = 0, flags = 0;
    bool text = false;   // zip marks deflated text files (Info-ZIP's set_file_type)
    if (!e.is_dir) {
        FILE* in = fopen(vfs::real(e.vpath).c_str(), "rb");
        if (!in) { err = "could not open " + e.name + ": " + vfs::errno_string(); return false; }
        std::vector<char> buf(128 * 1024), obuf(128 * 1024);
        if (level > 0) {
            z_stream zs;
            memset(&zs, 0, sizeof zs);
            if (deflateInit2(&zs, level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) != Z_OK) { fclose(in); err = "out of memory"; return false; }
            bool ok = true;
            for (;;) {
                if (!c.alive()) { ok = false; err = "interrupted"; break; }
                size_t n = fread(buf.data(), 1, buf.size(), in);
                if (usize == 0) text = looks_like_text(buf.data(), n);
                crc = crc32_update(crc, buf.data(), n);
                usize += n;
                zs.next_in = (Bytef*)buf.data();
                zs.avail_in = (uInt)n;
                int flush = n == 0 ? Z_FINISH : Z_NO_FLUSH;
                int r;
                do {
                    zs.next_out = (Bytef*)obuf.data();
                    zs.avail_out = (uInt)obuf.size();
                    r = deflate(&zs, flush);
                    size_t got = obuf.size() - zs.avail_out;
                    if (got && fwrite(obuf.data(), 1, got, out) != got) { ok = false; err = "write error"; break; }
                    csize += got;
                } while (ok && (zs.avail_out == 0 || (flush == Z_FINISH && r != Z_STREAM_END)));
                if (!ok || n == 0) break;
            }
            deflateEnd(&zs);
            if (!ok) { fclose(in); return false; }
            method = 8;
            flags = level >= 8 ? 2 : level == 2 ? 4 : level == 1 ? 6 : 0;
        }
        if (level == 0 || csize >= usize) {
            // Stored: smaller than what deflate made (or -0).
            fseeko(in, 0, SEEK_SET);
            fseeko(out, (off_t)data_start, SEEK_SET);
            crc = 0;
            usize = csize = 0;
            for (;;) {
                size_t n = fread(buf.data(), 1, buf.size(), in);
                if (!n) break;
                crc = crc32_update(crc, buf.data(), n);
                if (fwrite(buf.data(), 1, n, out) != n) { fclose(in); err = "write error"; return false; }
                usize += n;
            }
            csize = usize;
            method = 0;
            flags = 0;
        }
        fclose(in);
    }
    uint64_t end = data_start + csize;
    // Fill in what the local header couldn't know.
    char fix[16];
    set16(fix, flags);
    set16(fix + 2, method);
    fseeko(out, (off_t)(start + 6), SEEK_SET);
    fwrite(fix, 1, 4, out);
    set32(fix, crc);
    set32(fix + 4, z64 ? 0xFFFFFFFF : (uint32_t)csize);
    set32(fix + 8, z64 ? 0xFFFFFFFF : (uint32_t)usize);
    fseeko(out, (off_t)(start + 14), SEEK_SET);
    fwrite(fix, 1, 12, out);
    if (z64) {
        char z[16];
        for (int i = 0; i < 8; i++) { z[i] = (char)((usize >> (8 * i)) & 0xff); z[8 + i] = (char)((csize >> (8 * i)) & 0xff); }
        fseeko(out, (off_t)(start + 30 + e.name.size() + 4), SEEK_SET);
        fwrite(z, 1, 16, out);
    }
    fseeko(out, (off_t)end, SEEK_SET);
    cen.method = method;
    cen.flags = flags;
    cen.internal = text ? 1 : 0;
    cen.crc = crc;
    cen.csize = csize;
    cen.usize = usize;
    cen.need = e.is_dir || method == 0 ? 10 : 20;
    return true;
}

int c_zip(Cmd& c) {
    ZipJob j;
    j.c = &c;
    bool end = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (end || a.size() < 2 || a[0] != '-') { j.ops.push_back(a); continue; }
        if (a == "--") { end = true; continue; }
        if (a[1] == '-') {
            std::string k = a.substr(2);
            if (k == "recurse-paths") j.recurse = true;
            else if (k == "quiet") j.quiet = true;
            else if (k == "junk-paths") j.junk = true;
            else if (k == "update") j.update = true;
            else if (k == "freshen") j.freshen = true;
            else if (k == "delete") j.del = true;
            else if (k == "move") j.move = true;
            else if (k == "no-dir-entries") j.no_dirs = true;
            else if (k == "test") j.test = true;
            else if (k == "filesync") j.filesync = true;
            else if (k == "show-files") j.show = true;
            else if (k == "exclude" || k == "include") {
                auto& v = k == "exclude" ? j.excl : j.incl;
                while (i + 1 < c.args.size() && c.args[i + 1][0] != '-') v.push_back(c.args[++i]);
            } else if (k == "help") {
                c.out += "usage: zip [-rqjudmDT019] [-x PAT...] [-i PAT...] ZIPFILE [FILE...]   (see `help zip`)\n";
                return 0;
            } else return c.fail(std::string("error: invalid command arguments (no such option: ") + k + ")", 16);
            continue;
        }
        if (a == "-FS") { j.filesync = true; continue; }
        if (a == "-sf") { j.show = true; continue; }
        if (a == "-nw" || a == "-ws" || a == "-X" || a == "-y" || a == "-o" || a == "-l" || a == "-ll" || a == "-v" || a == "-z") continue;
        for (size_t k = 1; k < a.size(); k++) {
            char ch = a[k];
            switch (ch) {
                case 'r': case 'R': j.recurse = true; break;
                case 'q': j.quiet = true; break;
                case 'j': j.junk = true; break;
                case 'u': j.update = true; break;
                case 'f': j.freshen = true; break;
                case 'd': j.del = true; break;
                case 'm': j.move = true; break;
                case 'D': j.no_dirs = true; break;
                case 'T': j.test = true; break;
                case '@': j.from_stdin = true; break;
                case 'X': case 'y': case 'o': case 'l': case 'v': case 'z': case 'A': case 'k': case 'L': break;
                case 'e': case 'P': return c.fail("error: encryption is not supported", 16);
                case 'x': case 'i': {
                    auto& v = ch == 'x' ? j.excl : j.incl;
                    std::string rest = a.substr(k + 1);
                    if (!rest.empty()) v.push_back(rest);
                    while (i + 1 < c.args.size() && (c.args[i + 1].empty() || c.args[i + 1][0] != '-')) v.push_back(c.args[++i]);
                    k = a.size();
                    break;
                }
                case 'n': {
                    std::string v = a.substr(k + 1);
                    if (v.empty() && i + 1 < c.args.size()) v = c.args[++i];
                    for (auto& s : split(v, ':', false)) j.nostore_suffixes.push_back(s);
                    k = a.size();
                    break;
                }
                case 'b': case 't': case 'Z': {
                    if (k + 1 == a.size() && i + 1 < c.args.size()) i++;
                    k = a.size();
                    break;
                }
                default:
                    if (isdigit((unsigned char)ch)) { j.level = ch - '0'; break; }
                    return c.fail(std::string("error: invalid command arguments (short option '") + ch + "' not supported)", 16);
            }
        }
    }
    if (j.ops.empty()) {
        c.err += "zip error: Nothing to do! (no zip file name)\n";
        return 12;
    }
    j.zip_name = j.ops[0];
    if (vfs::basename(j.zip_name).find('.') == std::string::npos) j.zip_name += ".zip";
    j.zip_vpath = c.path(j.zip_name);
    std::vector<std::string> names(j.ops.begin() + 1, j.ops.end());
    if (j.from_stdin) {
        std::vector<std::string> lines;
        split_records(*c.in, '\n', lines);
        for (auto& l : lines)
            if (!l.empty()) names.push_back(l);
    }
    // What the archive holds now.
    zip::Reader old;
    bool have_old = vfs::is_file(j.zip_vpath);
    std::string e;
    if (have_old && !old.open(j.zip_vpath, &e)) {
        c.err += "\nzip error: Zip file structure invalid (" + j.zip_name + ")\n";
        return 3;
    }
    const std::vector<zip::Entry> none;
    const std::vector<zip::Entry>& olds = have_old ? old.entries() : none;
    if (j.show) {
        c.out += "Archive contains:\n";
        for (auto& en : olds) c.out += "  " + en.name + "\n";
        c.out += "Total " + std::to_string(olds.size()) + " entries\n";
        return 0;
    }
    std::vector<bool> drop(olds.size(), false);
    std::vector<int> replace(olds.size(), -1);
    std::vector<NewEntry> adds;
    // zip -T: read every entry back.
    auto run_test = [&]() -> int {
        zip::Reader r;
        bool good = r.open(j.zip_vpath, &e);
        for (auto& en : r.entries()) {
            if (!good) break;
            if (!en.is_dir && !r.stream(en, [](const char*, size_t) { return true; }, &e)) good = false;
        }
        if (good) live_out(c) += "test of " + j.zip_name + " OK\n";
        else {
            c.err += "test of " + j.zip_name + " FAILED\n\nzip error: Zip file invalid, could not spawn unzip, or wrong unzip (original files unmodified)\n";
            return 8;
        }
        return j.status;
    };
    if (j.del) {
        bool any = false;
        for (auto& pat : names) {
            bool hit = false;
            for (size_t i = 0; i < olds.size(); i++)
                if (zip_match(pat, olds[i].name, j.icase)) { drop[i] = true; hit = any = true; }
            if (!hit && !j.quiet) live_err(c, "\tzip warning: name not matched: " + pat + "\n");
        }
        if (!any) {
            c.err += "\nzip error: Nothing to do! (" + j.zip_name + ")\n";
            return 12;
        }
    } else {
        std::set<std::string> seen;
        for (auto& n : names) collect(j, n, adds, seen);
        std::map<std::string, size_t> index;
        for (size_t i = 0; i < olds.size(); i++) index[olds[i].name] = i;
        std::vector<NewEntry> kept;
        for (auto& a : adds) {
            auto it = index.find(a.name);
            if (it == index.end()) {
                if (!j.freshen) kept.push_back(a);
                continue;
            }
            const zip::Entry& en = olds[it->second];
            if (j.update || j.freshen) {
                uint16_t t16, d16;
                dos_time(a.mtime, t16, d16);
                int64_t then = en.mtime ? en.mtime : dos_to_time(en.dos_time, en.dos_date);
                if (a.mtime <= then + 1 && !(a.mtime > then && en.mtime)) continue;
            }
            replace[it->second] = (int)kept.size();
            kept.push_back(a);
        }
        if (j.filesync) {
            for (size_t i = 0; i < olds.size(); i++)
                if (!seen.count(olds[i].name) && replace[i] < 0) drop[i] = true;
        }
        adds = kept;
        bool changes = !adds.empty() || std::find(drop.begin(), drop.end(), true) != drop.end();
        if (!changes) {
            if (j.test && have_old) return run_test();
            if ((j.update || j.freshen) && have_old) return 12;
            c.err += "\nzip error: Nothing to do! (" + j.zip_name + ")\n";
            return 12;
        }
    }
    std::string why;
    if (!vfs::writable(j.zip_vpath, &why)) return c.fail("error: " + j.zip_name + ": " + why, 15);
    c.before_write(j.zip_vpath);
    std::string tmp = j.zip_vpath + ".nxzip";
    FILE* out = fopen(vfs::real(tmp).c_str(), "w+b");
    if (!out) return c.fail("error: could not create " + j.zip_name + ": " + vfs::errno_string(), 15);
    std::vector<Central> cens;
    std::vector<bool> written_new(adds.size(), false);
    bool ok = true;
    auto say = [&](const std::string& verb, const NewEntry& a, const Central& cen) {
        if (j.quiet) return;
        std::string how = cen.method == 0 ? "stored 0%" : "deflated " + std::to_string(zip_percent(cen.usize, cen.csize)) + "%";
        live_out(c) += verb + a.name + " (" + how + ")\n";
    };
    for (size_t i = 0; i < olds.size() && ok; i++) {
        const zip::Entry& en = olds[i];
        if (drop[i]) {
            if (!j.quiet) live_out(c) += "deleting: " + en.name + "\n";
            continue;
        }
        if (replace[i] >= 0) {
            Central cen;
            const NewEntry& a = adds[(size_t)replace[i]];
            if (!write_entry(j, out, a, cen, e)) { ok = false; break; }
            cens.push_back(cen);
            written_new[(size_t)replace[i]] = true;
            say("updating: ", a, cen);
            continue;
        }
        Central cen;
        cen.name = en.name;
        cen.made_by = en.made_by;
        cen.flags = en.flags;
        cen.method = en.method;
        cen.dtime = en.dos_time;
        cen.ddate = en.dos_date;
        cen.crc = en.crc;
        cen.csize = en.compressed;
        cen.usize = en.size;
        cen.attrs = en.attrs;
        cen.internal = en.internal;
        cen.mtime = en.mtime;
        cen.need = en.method == 0 ? 10 : 20;
        cen.offset = (uint64_t)ftello(out);
        if (!old.copy_raw(en, [&](const char* p, size_t n) { return fwrite(p, 1, n, out) == n; }, &e)) { ok = false; break; }
        cens.push_back(cen);
    }
    for (size_t i = 0; i < adds.size() && ok; i++) {
        if (written_new[i]) continue;
        Central cen;
        if (!write_entry(j, out, adds[i], cen, e)) { ok = false; break; }
        cens.push_back(cen);
        say("  adding: ", adds[i], cen);
    }
    if (ok) {
        // Central directory, then ZIP64's end records if needed, then the end.
        uint64_t cd_start = (uint64_t)ftello(out);
        std::string cd;
        for (auto& cen : cens) cd += central_record(cen);
        uint64_t cd_size = cd.size();
        bool z64 = cens.size() >= 0xFFFF || cd_start >= 0xFFFFFFFFull || cd_size >= 0xFFFFFFFFull;
        if (z64) {
            uint64_t z64_at = cd_start + cd_size;
            put32(cd, 0x06064b50);
            put64(cd, 44);
            put16(cd, 3 << 8 | 45);
            put16(cd, 45);
            put32(cd, 0);
            put32(cd, 0);
            put64(cd, cens.size());
            put64(cd, cens.size());
            put64(cd, cd_size);
            put64(cd, cd_start);
            put32(cd, 0x07064b50);
            put32(cd, 0);
            put64(cd, z64_at);
            put32(cd, 1);
        }
        std::string comment = have_old ? old.comment() : "";
        put32(cd, 0x06054b50);
        put16(cd, 0);
        put16(cd, 0);
        put16(cd, cens.size() >= 0xFFFF ? 0xFFFF : (uint16_t)cens.size());
        put16(cd, cens.size() >= 0xFFFF ? 0xFFFF : (uint16_t)cens.size());
        put32(cd, cd_size >= 0xFFFFFFFFull ? 0xFFFFFFFF : (uint32_t)cd_size);
        put32(cd, cd_start >= 0xFFFFFFFFull ? 0xFFFFFFFF : (uint32_t)cd_start);
        put16(cd, (uint16_t)comment.size());
        cd += comment;
        if (fwrite(cd.data(), 1, cd.size(), out) != cd.size()) { ok = false; e = "write error"; }
        fflush(out);
        if (ftruncate(fileno(out), ftello(out)) != 0) {}
    }
    if (fclose(out) != 0 && ok) { ok = false; e = "write error"; }
    old.close();
    if (!ok || !vfs::rename(tmp, j.zip_vpath, &e)) {
        vfs::remove_file(tmp);
        c.err += "\nzip error: " + e + " (" + j.zip_name + ")\n";
        return 15;
    }
    vfs::written(j.zip_vpath);
    if (j.move) {
        std::vector<std::string> dirs;
        for (auto& a : adds) {
            if (a.is_dir) { dirs.push_back(a.vpath); continue; }
            c.before_write(a.vpath);
            vfs::remove_file(a.vpath);
        }
        for (auto it = dirs.rbegin(); it != dirs.rend(); ++it) {
            std::vector<vfs::Entry> left;
            vfs::list_dir(*it, left);
            if (left.empty()) { c.before_write(*it); vfs::remove_tree(*it); }
        }
    }
    if (j.test) return run_test();
    return j.status;
}

// ── unzip ──

int c_unzip(Cmd& c) {
    bool list = false, verbose_list = false, test = false, pipe = false, show = false, overwrite = false, never = false;
    bool junk = false, icase = false, zinfo1 = false, zinfo = false, update = false, freshen = false;
    int quiet = 0;
    std::string dest_arg;
    std::string zipname;
    std::vector<std::string> pats, excl;
    bool in_excl = false;
    for (size_t i = 1; i < c.args.size(); i++) {
        const std::string& a = c.args[i];
        if (in_excl && (a.size() < 2 || a[0] != '-')) { excl.push_back(a); continue; }
        if (a.size() >= 2 && a[0] == '-') {
            in_excl = false;
            if (a == "-Z1" || (a == "-1" && zinfo)) { zinfo1 = true; continue; }
            for (size_t k = 1; k < a.size(); k++) {
                char ch = a[k];
                switch (ch) {
                    case 'l': list = true; break;
                    case 'v': verbose_list = true; break;
                    case 't': test = true; break;
                    case 'p': pipe = true; break;
                    case 'c': show = true; break;
                    case 'o': overwrite = true; break;
                    case 'n': never = true; break;
                    case 'q': quiet++; break;
                    case 'j': junk = true; break;
                    case 'C': icase = true; break;
                    case 'u': update = true; break;
                    case 'f': freshen = true; break;
                    case 'Z': zinfo = true; if (k + 1 < a.size() && a[k + 1] == '1') { zinfo1 = true; k++; } break;
                    case '1': if (zinfo) zinfo1 = true; break;
                    case 'a': case 'b': case 'L': case 'U': case 'X': case 'K': case 'M': case 'D': case 'V': case 'W': case 's': break;
                    case 'P': return c.fail("encrypted archives are not supported", 10);
                    case 'x': in_excl = true; break;
                    case 'd': {
                        std::string v = a.substr(k + 1);
                        if (v.empty() && i + 1 < c.args.size()) v = c.args[++i];
                        dest_arg = v;
                        k = a.size();
                        break;
                    }
                    default:
                        c.err += "error:  must give decryption password, or unknown option -- " + std::string(1, ch) + "\n";
                        return 10;
                }
            }
            continue;
        }
        if (zipname.empty()) zipname = a;
        else pats.push_back(a);
    }
    if (zipname.empty()) {
        c.out += "UnZip (nxsh, works like Info-ZIP's UnZip 6.0).\n\nUsage: unzip [-Z] [-opts[modifiers]] file[.zip] [list] [-x xlist] [-d exdir]\n"
                 "  -p  extract files to pipe, no messages     -l  list files (short format)\n"
                 "  -f  freshen existing files, create none     -t  test compressed archive data\n"
                 "  -u  update files, create if necessary       -v  list verbosely\n"
                 "  -x  exclude files that follow (in xlist)    -d  extract files into exdir\n"
                 "  -o  overwrite files WITHOUT prompting       -n  never overwrite existing files\n"
                 "  -j  junk paths (do not make directories)    -q  quiet mode (-qq => quieter)\n";
        return 0;
    }
    std::string zpath = c.path(zipname);
    if (!vfs::is_file(zpath)) {
        if (vfs::is_file(c.path(zipname + ".zip"))) { zipname += ".zip"; zpath = c.path(zipname); }
        else if (vfs::is_file(c.path(zipname + ".ZIP"))) { zipname += ".ZIP"; zpath = c.path(zipname); }
        else {
            c.err += "unzip:  cannot find or open " + zipname + ", " + zipname + ".zip or " + zipname + ".ZIP.\n";
            return 9;
        }
    }
    zip::Reader r;
    std::string e;
    if (!r.open(zpath, &e)) {
        c.out += "Archive:  " + zipname + "\n";
        c.err += "  End-of-central-directory signature not found.  Either this file is not\n"
                 "  a zipfile, or it constitutes one disk of a multi-part archive.  In the\n"
                 "  latter case the central directory and zipfile comment will be found on\n"
                 "  the last disk(s) of this archive.\n"
                 "unzip:  cannot find zipfile directory in one of " + zipname + " or\n"
                 "        " + zipname + ".zip, and cannot find " + zipname + ".ZIP, period.\n";
        return 9;
    }
    std::vector<bool> pat_hit(pats.size(), false);
    auto selected = [&](const zip::Entry& en) {
        for (auto& x : excl)
            if (zip_match(x, en.name, icase)) return false;
        if (pats.empty()) return true;
        bool any = false;
        for (size_t i = 0; i < pats.size(); i++)
            if (zip_match(pats[i], en.name, icase)) { pat_hit[i] = true; any = true; }
        return any;
    };
    int status = 0;
    auto unmatched = [&]() {
        for (size_t i = 0; i < pats.size(); i++)
            if (!pat_hit[i]) { c.err += "caution: filename not matched:  " + pats[i] + "\n"; status = 11; }
    };
    char b[512];
    if (zinfo1) {
        for (auto& en : r.entries())
            if (selected(en)) c.out += en.name + "\n";
        unmatched();
        return status;
    }
    if (zinfo) {
        vfs::Stat st = vfs::stat(zpath);
        c.out += "Archive:  " + zipname + "\nZip file size: " + std::to_string(st.size) + " bytes, number of entries: " +
                 std::to_string(r.entries().size()) + "\n";
        uint64_t tu = 0, tc = 0;
        int n = 0;
        for (auto& en : r.entries()) {
            if (!selected(en)) continue;
            unsigned mode = en.attrs >> 16;
            unsigned host = en.made_by >> 8;
            std::string perms = host == 3 && mode ? "" : (en.is_dir ? "drwxr-xr-x" : "-rw-r--r--");
            unsigned dos = en.attrs & 0xff;
            if (host != 3 && (host != 0 || (mode & 0700) != (0400u | (!(dos & 1) << 7) | ((dos & 0x10) << 2)))) {
                // zipinfo shows MS-DOS attributes: read-only, archive, hidden, system.
                perms = ".r.-...     ";
                perms[2] = dos & 0x01 ? '-' : 'w';
                perms[5] = dos & 0x02 ? 'h' : '-';
                perms[6] = dos & 0x04 ? 's' : '-';
                perms[4] = dos & 0x20 ? 'a' : '-';
                perms[0] = dos & 0x10 ? 'd' : '-';
                if (dos & 0x10) perms[3] = 'x';
                if (dos & 0x08) perms[0] = 'V';
                else if (size_t dot = en.name.rfind('.'); dot != std::string::npos) {
                    std::string ext = to_lower(en.name.substr(dot + 1, 3));
                    if (ext == "com" || ext == "exe" || ext == "btm" || ext == "cmd" || ext == "bat") perms[3] = 'x';
                }
                perms.resize(10);
            } else if (perms.empty()) {
                perms = (mode & 0170000) == 0040000 ? "d" : (mode & 0170000) == 0120000 ? "l" : "-";
                const char* rwx = "rwxrwxrwx";
                for (int i = 0; i < 9; i++) perms.push_back(mode & (0400u >> i) ? rwx[i] : '-');
            }
            char xatt0 = en.internal & 1 ? 't' : 'b';
            if (en.flags & 1) xatt0 = (char)toupper((unsigned char)xatt0);
            char xatt1 = en.flags & 8 ? (en.extra_len ? 'X' : 'l') : (en.extra_len ? 'x' : '-');
            const char* meth = en.method == 0 ? "stor" : en.method == 8 ? ((en.flags & 6) == 2 ? "defX" : (en.flags & 6) == 4 ? "defF" : (en.flags & 6) == 6 ? "defS" : "defN")
                               : en.method == 12 ? "bzp2" : en.method == 14 ? "lzma" : en.method == 93 ? "zstd" : en.method == 95 ? "xz  " : "u###";
            snprintf(b, sizeof b, "%s  %d.%d %s %8llu %c%c %s %s %s\n", perms.c_str(), (en.made_by & 0xff) / 10, (en.made_by & 0xff) % 10,
                     (en.made_by >> 8) == 3 ? "unx" : (en.made_by >> 8) == 0 ? "fat" : "ntf", (unsigned long long)en.size, xatt0, xatt1, meth,
                     dos_str(en.dos_time, en.dos_date, false).c_str(), en.name.c_str());
            c.out += b;
            tu += en.size;
            tc += en.compressed;
            n++;
        }
        double ratio = tu ? 100.0 * ((double)tu - (double)tc) / (double)tu : 0.0;
        snprintf(b, sizeof b, "%d file%s, %llu bytes uncompressed, %llu bytes compressed:  %.1f%%\n", n, n == 1 ? "" : "s", (unsigned long long)tu,
                 (unsigned long long)tc, ratio);
        c.out += b;
        unmatched();
        return status;
    }
    if (list || verbose_list) {
        c.out += "Archive:  " + zipname + "\n";
        if (verbose_list) c.out += " Length   Method    Size  Cmpr    Date    Time   CRC-32   Name\n--------  ------  ------- ---- ---------- ----- --------  ----\n";
        else c.out += "  Length      Date    Time    Name\n---------  ---------- -----   ----\n";
        uint64_t tu = 0, tc = 0;
        int n = 0;
        for (auto& en : r.entries()) {
            if (!selected(en)) continue;
            if (verbose_list) {
                std::string meth = en.method == 0 ? "Stored" : en.method == 8 ? std::string("Defl:") + ((en.flags & 6) == 2 ? "X" : (en.flags & 6) == 4 ? "F" : (en.flags & 6) == 6 ? "S" : "N")
                                   : en.method == 12 ? "BZip2" : en.method == 14 ? "LZMA" : en.method == 93 ? "Zstd" : en.method == 95 ? "XZ" : "Unk:" + std::to_string(en.method);
                snprintf(b, sizeof b, "%8llu  %-6s %8llu %3d%% %s %08x  %s\n", (unsigned long long)en.size, meth.c_str(), (unsigned long long)en.compressed,
                         zip_percent(en.size, en.compressed), dos_str(en.dos_time, en.dos_date).c_str(), en.crc, en.name.c_str());
            } else {
                snprintf(b, sizeof b, "%9llu  %s   %s\n", (unsigned long long)en.size, dos_str(en.dos_time, en.dos_date).c_str(), en.name.c_str());
            }
            c.out += b;
            tu += en.size;
            tc += en.compressed;
            n++;
        }
        if (verbose_list) {
            c.out += "--------          -------  ---                            -------\n";
            snprintf(b, sizeof b, "%8llu         %8llu %3d%%                            %d file%s\n", (unsigned long long)tu, (unsigned long long)tc,
                     zip_percent(tu, tc), n, n == 1 ? "" : "s");
        } else {
            c.out += "---------                     -------\n";
            snprintf(b, sizeof b, "%9llu                     %d file%s\n", (unsigned long long)tu, n, n == 1 ? "" : "s");
        }
        c.out += b;
        unmatched();
        return status;
    }
    if (test) {
        if (!quiet) c.out += "Archive:  " + zipname + "\n";
        int bad = 0, tested = 0;
        for (auto& en : r.entries()) {
            if (!selected(en)) continue;
            tested++;
            bool good = en.is_dir || r.stream(en, [](const char*, size_t) { return true; }, &e);
            if (!quiet) {
                snprintf(b, sizeof b, "    testing: %-22s   %s\n", en.name.c_str(), good ? "OK" : "bad");
                c.out += b;
            }
            if (!good) bad++;
        }
        unmatched();
        if (bad) {
            c.out += "At least one error was detected in " + zipname + ".\n";
            return 2;
        }
        if (quiet < 2) {
            if (pats.empty() && excl.empty()) c.out += "No errors detected in compressed data of " + zipname + ".\n";
            else c.out += "No errors detected in " + zipname + " for the " + std::to_string(tested) + " file" + (tested == 1 ? "" : "s") + " tested.\n";
        }
        return status;
    }
    if (pipe || show) {
        if (show && !quiet) c.out += "Archive:  " + zipname + "\n";
        for (auto& en : r.entries()) {
            if (!selected(en) || en.is_dir) continue;
            if (show && !quiet) {
                snprintf(b, sizeof b, "%11s: %-22s  \n", en.method == 0 ? "extracting" : "inflating", en.name.c_str());
                c.out += b;
            }
            if (!r.stream(en, [&](const char* p, size_t n) {
                    if (c.out.size() + n > (512u << 20)) return false;
                    c.out.append(p, n);
                    return true;
                }, &e)) {
                c.err += "error:  " + e + "\n";
                status = 2;
            }
            if (show) c.out += "\n";
        }
        unmatched();
        return status;
    }
    // Extract.
    std::string dest = dest_arg.empty() ? c.sh->cwd : c.path(dest_arg);
    std::string shown_dest = dest_arg;
    while (shown_dest.size() > 1 && shown_dest.back() == '/') shown_dest.pop_back();
    if (!quiet) live_out(c) += "Archive:  " + zipname + "\n";
    if (!vfs::is_dir(dest)) {
        std::string why;
        if (!vfs::writable(dest, &why) || !vfs::mkdirs(dest, &why)) {
            c.err += "checkdir:  cannot create extraction directory: " + dest_arg + "\n           " + why + "\n";
            return 2;
        }
    }
    // Answers to "replace X?" come from stdin, as Info-ZIP reads them.
    std::vector<std::string> answers;
    if (c.has_in) split_records(*c.in, '\n', answers);
    size_t next_answer = 0;
    bool all = overwrite, none_more = never;
    std::vector<std::pair<std::string, int64_t>> dir_times;
    bool warned_abs = false;
    for (auto& en : r.entries()) {
        if (!c.alive()) break;
        if (!selected(en)) continue;
        std::string name = en.name;
        if (!name.empty() && name[0] == '/') {
            if (!warned_abs) { live_err(c, "warning:  stripped absolute path spec from " + name + "\n"); warned_abs = true; }
            status = std::max(status, 1);
        }
        std::string rel = zip::sanitize_entry_path(name);
        if (rel != zip::sanitize_entry_path(replace_all(name, "../", "")) || name.find("../") != std::string::npos) {
            live_err(c, "warning:  skipped \"../\" path component(s) in " + name + "\n");
            status = std::max(status, 1);
        }
        if (rel.empty()) continue;
        if (junk) {
            if (en.is_dir) continue;
            rel = vfs::basename(rel);
        }
        std::string target = vfs::join(dest, rel);
        std::string shown = shown_dest.empty() ? rel : shown_dest + "/" + rel;
        if (en.flags & 1) {
            snprintf(b, sizeof b, "   skipping: %-22s  encrypted (not supported)\n", shown.c_str());
            live_err(c, b);
            status = std::max(status, 1);
            continue;
        }
        if (en.is_dir) {
            if (!vfs::is_dir(target)) {
                std::string why;
                if (!vfs::writable(target, &why)) { live_err(c, "checkdir error:  cannot create " + shown + "\n           " + why + "\n"); status = 2; continue; }
                c.before_write(target);
                vfs::mkdirs(target);
                if (!quiet) live_out(c) += "   creating: " + shown + "/\n";
            }
            dir_times.push_back({target, en.mtime ? en.mtime : dos_to_time(en.dos_time, en.dos_date)});
            continue;
        }
        int64_t mtime = en.mtime ? en.mtime : dos_to_time(en.dos_time, en.dos_date);
        vfs::Stat st = vfs::stat(target);
        std::string prompt_prefix;
        if (st.exists) {
            if (freshen || update) {
                if (st.mtime >= mtime) continue;
            } else if (none_more) continue;
            else if (!all) {
                std::string q = "replace " + shown + "? [y]es, [n]o, [A]ll, [N]one, [r]ename: ";
                if (next_answer >= answers.size()) {
                    live_out(c) += q + " NULL\n(EOF or read error, treating as \"[N]one\" ...)\n";
                    none_more = true;
                    status = std::max(status, 1);
                    continue;
                }
                std::string ans = trim(answers[next_answer++]);
                char a0 = ans.empty() ? 'y' : ans[0];
                if (a0 == 'N') { live_out(c) += q; none_more = true; continue; }
                if (a0 == 'n' || a0 == 'r') { live_out(c) += q; continue; }
                if (a0 == 'A') all = true;
                prompt_prefix = q;
            }
        } else if (freshen) continue;
        std::string why;
        if (!vfs::writable(target, &why)) { live_err(c, "error:  cannot create " + shown + "\n        " + why + "\n"); status = 2; continue; }
        c.before_write(target);
        if (!quiet) {
            snprintf(b, sizeof b, "%11s: %-22s  \n", en.method == 0 ? "extracting" : "inflating", shown.c_str());
            live_out(c) += prompt_prefix + b;
        } else if (!prompt_prefix.empty()) live_out(c) += prompt_prefix;
        if (!r.extract_to(en, target, &e)) {
            live_err(c, "error:  " + e + "\n");
            status = 2;
            continue;
        }
        vfs::set_mtime(target, mtime);
        vfs::written(target);
    }
    for (auto it = dir_times.rbegin(); it != dir_times.rend(); ++it) vfs::set_mtime(it->first, it->second);
    unmatched();
    return status;
}

}  // namespace

void archive_builtins(std::map<std::string, Builtin>& m) {
    m["tar"] = c_tar;
    m["gtar"] = c_tar;
    m["zip"] = c_zip;
    m["unzip"] = c_unzip;
}

void archive_help(std::map<std::string, std::string>& h) {
    h["tar"] = "tar -c|-x|-t|-r|-u|-d|--delete [-zjJ|--zstd|-a] [-v] [-f FILE] [-C DIR] [--strip-components=N] [--exclude=PAT] [FILE...]   archives (reading detects the compression)";
    h["gtar"] = "gtar ...   tar";
    h["zip"] = "zip [-rqjudmDT0-9] [-x PAT...] [-i PAT...] ZIPFILE [FILE...]   create or change a .zip";
    h["unzip"] = "unzip [-l|-v|-t|-p|-c|-Z1] [-o|-n] [-q] [-j] [-d DIR] FILE.zip [PATTERN...] [-x PAT...]   extract a .zip";
}

}  // namespace oc::nxsh
