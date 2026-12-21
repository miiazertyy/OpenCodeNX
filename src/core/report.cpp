// report.cpp — see report.hpp. A small ZIP writer (stored, or raw deflate
// through zlib) that streams each file in 16 KB pieces and patches its local
// header afterwards, so the sysmodule's 1.8 MB heap is enough, and a
// report.txt put first in the zip's directory. Written small: no std::sort
// copies, no newlib time zone code (the sysmodule's code is System memory).
#include "report.hpp"

#include <dirent.h>
#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>
#ifndef OC_REPORT_STORED
#include <zlib.h>
#endif

namespace oc::report {

namespace {

constexpr size_t kPiece = 16 * 1024;
constexpr uint64_t kFileCap = 2u << 20;       // one crash report or log at most
constexpr uint64_t kAtmosphereCap = 8u << 20;  // all the Atmosphère files together
constexpr int kNewest = 5;                     // newest files from each Atmosphère folder

uint32_t g_crc[256];

void crc_init() {
    if (g_crc[1]) return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc[i] = c;
    }
}

uint32_t crc_update(uint32_t crc, const void* data, size_t n) {
    const unsigned char* p = (const unsigned char*)data;
    crc = ~crc;
    while (n--) crc = g_crc[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

void put16(std::string& s, uint32_t v) {
    s += (char)(v & 0xFF);
    s += (char)((v >> 8) & 0xFF);
}
void put32(std::string& s, uint32_t v) {
    put16(s, v & 0xFFFF);
    put16(s, v >> 16);
}

// A Unix time as a date and a time of day, without newlib's time zone code
// (the sysmodule has none): the console's clock as it is.
struct Civil {
    int y, mo, d, h, mi, s;
};

Civil civil(int64_t t) {
    int64_t days = t / 86400, rem = t % 86400;
    if (rem < 0) rem += 86400, days--;
    days += 719468;   // days_from_civil's inverse (H. Hinnant)
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    Civil c;
    c.d = (int)(doy - (153 * mp + 2) / 5 + 1);
    c.mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    c.y = (int)(yoe + era * 400 + (c.mo <= 2));
    c.h = (int)(rem / 3600);
    c.mi = (int)(rem / 60 % 60);
    c.s = (int)(rem % 60);
    return c;
}

// MS-DOS time and date, 1980-01-01 when the clock isn't known.
void dos_time(int64_t t, uint16_t& tm_out, uint16_t& date_out) {
    tm_out = 0;
    date_out = (1 << 5) | 1;
    if (t < 315532800 + 86400) return;
    Civil c = civil(t);
    tm_out = (uint16_t)((c.h << 11) | (c.mi << 5) | (c.s / 2));
    date_out = (uint16_t)(((c.y - 1980) << 9) | (c.mo << 5) | c.d);
}

std::string when(int64_t t) {
    if (t < 946684800) return "";
    Civil c = civil(t);
    char b[32];
    snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", c.y, c.mo, c.d, c.h, c.mi);
    return b;
}

std::string kb(uint64_t n) {
    char b[32];
    if (n < 1024) snprintf(b, sizeof b, "%u B", (unsigned)n);
    else if (n < (1u << 20)) snprintf(b, sizeof b, "%u KB", (unsigned)((n + 512) / 1024));
    else snprintf(b, sizeof b, "%.1f MB", (double)n / (1 << 20));
    return b;
}

bool ends_with(const std::string& s, const char* tail) {
    size_t n = strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

struct FileInfo {
    std::string name;
    int64_t mtime = 0;
    uint64_t size = 0;
    bool dir = false;
};

std::vector<FileInfo> list(const std::string& dir) {
    std::vector<FileInfo> out;
    DIR* d = opendir(dir.c_str());
    if (!d) return out;
    while (struct dirent* e = readdir(d)) {
        if (e->d_name[0] == '.' && (!e->d_name[1] || (e->d_name[1] == '.' && !e->d_name[2]))) continue;
        FileInfo fi;
        fi.name = e->d_name;
        struct stat st;
        if (stat((dir + "/" + fi.name).c_str(), &st) != 0) continue;
        fi.dir = S_ISDIR(st.st_mode);
        fi.size = (uint64_t)st.st_size;
        fi.mtime = (int64_t)st.st_mtime;
        out.push_back(fi);
        if (out.size() >= 4096) break;
    }
    closedir(d);
    return out;
}

bool exists(const std::string& path, bool* dir = nullptr) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) return false;
    if (dir) *dir = S_ISDIR(st.st_mode);
    return true;
}

bool hex16(const std::string& s) {
    if (s.size() != 16) return false;
    for (char c : s)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
    return true;
}

std::string upper(std::string s) {
    for (auto& c : s) c = (char)(c >= 'a' && c <= 'z' ? c - 32 : c);
    return s;
}

// The "name" in a sysmodule's toolbox.json (the convention Kosmos Toolbox
// and the Sysmodules overlay read), without a JSON parser.
std::string toolbox_name(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return "";
    char buf[2048];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    std::string s(buf, n);
    size_t k = s.find("\"name\"");
    if (k == std::string::npos) return "";
    size_t q = s.find('"', s.find(':', k + 6) + 1);
    if (q == std::string::npos) return "";
    size_t e = s.find('"', q + 1);
    if (e == std::string::npos || e - q > 64) return "";
    return s.substr(q + 1, e - q - 1);
}

struct Entry {
    std::string name;
    uint32_t crc = 0, csize = 0, usize = 0, offset = 0;
    uint16_t method = 0, time = 0, date = 0;
};

class Zip {
public:
    explicit Zip(FILE* f) : f_(f) { crc_init(); }

    // Streams a file in; at most cap bytes. false: the file couldn't be
    // read (nothing added) or the zip couldn't be written (err set).
    bool add_file(const std::string& name, const std::string& path, int64_t mtime, uint64_t cap, bool* cut) {
        FILE* in = fopen(path.c_str(), "rb");
        if (!in) return false;
        bool packed = ends_with(name, ".jpg") || ends_with(name, ".png") || ends_with(name, ".zip");
        Entry e = begin(name, mtime, packed ? 0 : 8);
        std::vector<char> buf(kPiece);
        uint64_t left = cap;
        size_t n;
        bool good = true;
        while (good && left && (n = fread(buf.data(), 1, (size_t)std::min<uint64_t>(left, kPiece), in)) > 0) {
            left -= n;
            good = piece(e, buf.data(), n);
        }
        if (cut) *cut = left == 0 && fgetc(in) != EOF;
        fclose(in);
        bool closed = end(e);   // always: it frees the deflate state
        return good && closed;
    }

    bool add_data(const std::string& name, const std::string& data, int64_t mtime) {
        Entry e = begin(name, mtime, 8);
        bool good = piece(e, data.data(), data.size());
        bool closed = end(e);
        return good && closed;
    }

    // The directory, with the entry named `first` at its top (report.txt,
    // written last).
    bool finish(const std::string& first) {
        if (!ok_) return false;
        uint32_t start = pos_;
        std::string cd;
        std::vector<const Entry*> order;
        for (const auto& e : entries_)
            if (e.name == first) order.insert(order.begin(), &e);
            else order.push_back(&e);
        for (const Entry* ep : order) {
            const Entry& e = *ep;
            put32(cd, 0x02014b50);
            put16(cd, 20);        // made by: MS-DOS, version 2.0
            put16(cd, 20);        // needed: 2.0
            put16(cd, 0x0800);    // UTF-8 names
            put16(cd, e.method);
            put16(cd, e.time);
            put16(cd, e.date);
            put32(cd, e.crc);
            put32(cd, e.csize);
            put32(cd, e.usize);
            put16(cd, (uint32_t)e.name.size());
            put16(cd, 0);
            put16(cd, 0);
            put16(cd, 0);
            put16(cd, 0);
            put32(cd, 0);
            put32(cd, e.offset);
            cd += e.name;
        }
        std::string end;
        put32(end, 0x06054b50);
        put16(end, 0);
        put16(end, 0);
        put16(end, (uint32_t)entries_.size());
        put16(end, (uint32_t)entries_.size());
        put32(end, (uint32_t)cd.size());
        put32(end, start);
        put16(end, 0);
        return write(cd.data(), cd.size()) && write(end.data(), end.size());
    }

    uint64_t size() const { return pos_; }
    const std::string& error() const { return err_; }
    const std::vector<Entry>& entries() const { return entries_; }

private:
    bool write(const void* p, size_t n) {
        if (!ok_) return false;
        if (n && fwrite(p, 1, n, f_) != n) {
            ok_ = false;
            err_ = "the SD card couldn't be written (full?)";
            return false;
        }
        pos_ += (uint32_t)n;
        return true;
    }

    Entry begin(const std::string& name, int64_t mtime, uint16_t method) {
        Entry e;
        e.name = name;
        e.offset = pos_;
#ifdef OC_REPORT_STORED
        method = 0;
#endif
        e.method = method;
        dos_time(mtime, e.time, e.date);
        std::string h;
        put32(h, 0x04034b50);
        put16(h, 20);
        put16(h, 0x0800);
        put16(h, e.method);
        put16(h, e.time);
        put16(h, e.date);
        put32(h, 0);   // CRC and sizes: patched by end()
        put32(h, 0);
        put32(h, 0);
        put16(h, (uint32_t)name.size());
        put16(h, 0);
        h += name;
        write(h.data(), h.size());
#ifndef OC_REPORT_STORED
        if (e.method == 8) {
            memset(&z_, 0, sizeof z_);
            if (deflateInit2(&z_, 6, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) {
                ok_ = false;
                err_ = "out of memory";
            }
        }
#endif
        return e;
    }

    bool piece(Entry& e, const char* p, size_t n) {
        e.crc = crc_update(e.crc, p, n);
        e.usize += (uint32_t)n;
        if (e.method == 0) {
            e.csize += (uint32_t)n;
            return write(p, n);
        }
#ifndef OC_REPORT_STORED
        z_.next_in = (Bytef*)p;
        z_.avail_in = (uInt)n;
        return pump(e, Z_NO_FLUSH);
#else
        return false;
#endif
    }

    bool end(Entry& e) {
#ifndef OC_REPORT_STORED
        if (e.method == 8) {
            z_.next_in = nullptr;
            z_.avail_in = 0;
            bool good = ok_ && pump(e, Z_FINISH);
            deflateEnd(&z_);
            if (!good) return false;
        }
#endif
        if (!ok_) return false;
        std::string fix;
        put32(fix, e.crc);
        put32(fix, e.csize);
        put32(fix, e.usize);
        if (fseek(f_, (long)e.offset + 14, SEEK_SET) != 0 || fwrite(fix.data(), 1, fix.size(), f_) != fix.size() ||
            fseek(f_, 0, SEEK_END) != 0) {
            ok_ = false;
            err_ = "the SD card couldn't be written";
            return false;
        }
        entries_.push_back(e);
        return true;
    }

#ifndef OC_REPORT_STORED
    // Deflates what's in z_ (Z_NO_FLUSH: until it's all taken; Z_FINISH:
    // until the stream ends) and writes what comes out.
    bool pump(Entry& e, int flush) {
        char out[kPiece];
        for (;;) {
            z_.next_out = (Bytef*)out;
            z_.avail_out = sizeof out;
            int rc = deflate(&z_, flush);
            if (rc == Z_STREAM_ERROR) {
                ok_ = false;
                err_ = "deflate failed";
                return false;
            }
            size_t have = sizeof out - z_.avail_out;
            e.csize += (uint32_t)have;
            if (!write(out, have)) return false;
            if (flush == Z_FINISH ? rc == Z_STREAM_END : z_.avail_out != 0) return true;
        }
    }
    z_stream z_;
#endif

    FILE* f_;
    uint32_t pos_ = 0;
    bool ok_ = true;
    std::string err_;
    std::vector<Entry> entries_;
};

// Insertion sort (the lists are short): one copy of the code for every order.
void sort_files(std::vector<FileInfo>& v, bool (*before)(const FileInfo&, const FileInfo&)) {
    for (size_t i = 1; i < v.size(); i++)
        for (size_t j = i; j > 0 && before(v[j], v[j - 1]); j--) std::swap(v[j], v[j - 1]);
}
bool by_name(const FileInfo& a, const FileInfo& b) { return a.name < b.name; }
bool by_name_nocase(const FileInfo& a, const FileInfo& b) { return upper(a.name) < upper(b.name); }
bool newest_first(const FileInfo& a, const FileInfo& b) { return a.mtime != b.mtime ? a.mtime > b.mtime : a.name > b.name; }

std::vector<FileInfo> newest(std::vector<FileInfo> files, size_t n) {
    std::vector<FileInfo> out;
    for (auto& f : files)
        if (!f.dir) out.push_back(std::move(f));
    sort_files(out, newest_first);
    if (out.size() > n) out.resize(n);
    return out;
}

}  // namespace

const char* known_name(const std::string& id) {
    static const char* const kNames[][2] = {
        {"420000000000C0DE", "OpenCodeNX's sysmodule"},
        {"420000000000C0DF", "OpenCodeNX's chat agent"},
        {"420000000007E51A", "nx-ovlloader (overlays)"},
        {"00FF0000636C6BFF", "sys-clk"},
        {"690000000000000D", "sys-con"},
        {"010000000000BD00", "MissionControl"},
        {"4200000000000010", "ldn_mitm"},
        {"0100000000000352", "emuiibo"},
        {"0100000000000F12", "Fizeau"},
        {"00FF0000A53BB665", "SysDVR"},
        {"0100000000000C20", "Switch Frame Tap"},
    };
    std::string u = upper(id);
    for (const auto& k : kNames)
        if (u == k[0]) return k[1];
    return "";
}

std::string download_name(int64_t now) {
    if (now < 946684800) return "opencodenx-report.zip";
    Civil c = civil(now);
    char b[64];
    snprintf(b, sizeof b, "opencodenx-report-%04d%02d%02d-%02d%02d.zip", c.y, c.mo, c.d, c.h, c.mi);
    return b;
}

Result write(const Options& o) {
    Result r;
    std::string logs = o.data_dir + "/logs";
    mkdir(o.data_dir.c_str(), 0777);
    mkdir(logs.c_str(), 0777);
    std::string part = o.out + ".part";
    FILE* f = fopen(part.c_str(), "wb");
    if (!f) {
        r.error = "couldn't write " + part;
        return r;
    }
    Zip z(f);
    std::string listing;
    auto line = [&](const std::string& name, uint64_t size, int64_t mtime, const std::string& extra) {
        char b[160];
        snprintf(b, sizeof b, "  %-46s %9s  %s", name.c_str(), kb(size).c_str(), when(mtime).c_str());
        listing += b;
        listing += extra;
        listing += "\n";
    };
    auto add = [&](const std::string& name, const std::string& path, const FileInfo& fi, uint64_t cap) {
        bool cut = false;
        if (!z.add_file(name, path, fi.mtime, cap, &cut)) return false;
        line(name, fi.size, fi.mtime, cut ? "  (its first " + kb(cap) + ")" : "");
        return true;
    };

    // OpenCodeNX's logs (the zip itself left out).
    std::vector<FileInfo> lf = list(logs);
    sort_files(lf, by_name);
    for (const auto& fi : lf)
        if (!fi.dir && !ends_with(fi.name, ".zip") && !ends_with(fi.name, ".part")) add("logs/" + fi.name, logs + "/" + fi.name, fi, kFileCap);
    // What the sysmodule and the chat agent leave when they stop.
    for (const char* rel : {"sysmodule/stopped.txt", "sysmodule/disabled.txt", "agentd/error.txt"}) {
        std::string p = o.data_dir + "/" + rel;
        struct stat st;
        if (stat(p.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) continue;
        FileInfo fi;
        fi.size = (uint64_t)st.st_size;
        fi.mtime = (int64_t)st.st_mtime;
        add(rel, p, fi, 64 * 1024);
    }
    // The console's newest crash reports (Atmosphère).
    std::string atmo = o.sd_root + "/atmosphere";
    std::string counts;
    uint64_t atmo_total = 0;
    for (const char* sub : {"fatal_errors", "fatal_reports", "crash_reports"}) {
        std::vector<FileInfo> all = list(atmo + "/" + sub);
        size_t total = 0;
        for (const auto& fi : all) total += !fi.dir;
        std::vector<FileInfo> pick = newest(all, kNewest);
        for (const auto& fi : pick) {
            if (atmo_total >= kAtmosphereCap) break;
            uint64_t cap = std::min<uint64_t>(kFileCap, kAtmosphereCap - atmo_total);
            if (add(std::string("atmosphere/") + sub + "/" + fi.name, atmo + "/" + sub + "/" + fi.name, fi, cap))
                atmo_total += std::min<uint64_t>(fi.size, cap);
        }
        counts += std::string("  ") + sub + ": " + std::to_string(total) + (total == 1 ? " file" : " files") +
                  (total > pick.size() ? " (the newest " + std::to_string(pick.size()) + " are in the zip)" : "") + "\n";
    }

    // report.txt
    std::string t = "OpenCodeNX report\n\n";
    t += "Made by: " + o.made_by + "\n";
    std::string w = when(o.now);
    if (!w.empty()) t += "Made at: " + w + " (the console's clock)\n";
    if (!o.info.empty()) t += "\n" + o.info + (o.info.back() == '\n' ? "" : "\n");

    t += "\nSysmodules and mods (/atmosphere/contents):\n";
    std::vector<FileInfo> contents = list(atmo + "/contents");
    sort_files(contents, by_name_nocase);
    int shown = 0;
    for (const auto& fi : contents) {
        if (!fi.dir || !hex16(fi.name)) continue;
        std::string base = atmo + "/contents/" + fi.name, id = upper(fi.name), kinds;
        bool d = false;
        auto kind = [&](const char* rel, const char* label, bool want_dir) {
            if (exists(base + "/" + rel, &d) && d == want_dir) kinds += (kinds.empty() ? "" : ", ") + std::string(label);
        };
        kind("exefs.nsp", "sysmodule", false);
        kind("flags/boot2.flag", "starts at boot", false);
        kind("romfs", "romfs mod", true);
        kind("exefs", "exefs mod", true);
        kind("cheats", "cheats", true);
        std::string name = toolbox_name(base + "/toolbox.json");
        if (name.empty()) name = known_name(id);
        if (name.empty() && o.name_of) name = o.name_of(id);
        char b[200];
        snprintf(b, sizeof b, "  %s  %-28s %s\n", id.c_str(), name.empty() ? "?" : name.c_str(), kinds.empty() ? "(empty)" : kinds.c_str());
        t += b;
        if (++shown >= 200) break;
    }
    if (!shown) t += "  (none)\n";
    t += "\nOverlays (/switch/.overlays):";
    std::vector<FileInfo> ovl = list(o.sd_root + "/switch/.overlays");
    sort_files(ovl, by_name);
    int novl = 0;
    for (const auto& fi : ovl)
        if (!fi.dir && ends_with(fi.name, ".ovl")) t += std::string(novl++ ? ", " : " ") + fi.name;
    if (!novl) t += " (none)";
    t += "\n\nCrash reports on the SD card (/atmosphere):\n" + counts;
    t += "\nIn this zip:\n" + listing;
    t += "\nLeft out on purpose: config.json, auth.json, devices.json and the chats (API keys and\n"
         "conversations stay on the console).\n";
    z.add_data("report.txt", t, o.now);
    bool good = z.finish("report.txt");
    good = fclose(f) == 0 && good;
    if (!good) {
        remove(part.c_str());
        r.error = z.error().empty() ? "the SD card couldn't be written" : z.error();
        return r;
    }
    remove(o.out.c_str());   // the SD card won't rename onto a file
    if (rename(part.c_str(), o.out.c_str()) != 0) {
        remove(part.c_str());
        r.error = "couldn't write " + o.out;
        return r;
    }
    r.ok = true;
    r.size = z.size();
    r.files.push_back("report.txt");
    for (const auto& e : z.entries())
        if (e.name != "report.txt") r.files.push_back(e.name);
    return r;
}

}  // namespace oc::report
